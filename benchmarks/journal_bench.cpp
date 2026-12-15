// journal_bench: what journaling adds to an exchange, and how fast it recovers.
//
//   journal_bench --dir D [--workload w1-10k] [--seed 1001] [--replicates 5]
//                 [--commands N] [--max-syncs 2000] [--order-seed 20261215] [--out raw.csv]
//
// D must exist. Journals are written to a new subdirectory of D, one at a time,
// and deleted again. --commands uses only the first N measured commands.
//
// Measured, per configuration and replicate:
//   * Commands per second, from the first measured command to the return of the
//     commit that covers the last one. Includes matching, encoding, checksums,
//     writing, syncing and reading every released event once.
//   * Bytes appended to the journal, and calls to AppendFile::sync, in that time.
//   * fsync only: the duration of each commit() call. It includes the write and
//     the handing over of events, not only the sync. Reading the clock twice per
//     commit is part of the fsync throughput; other configurations do not do it.
//   * recovery: one JournaledExchange::open() of the journal that the fsync
//     configuration with the largest batch leaves behind. It includes allocating
//     the exchange, reading and checking the file, writing and syncing its last
//     batch again, and replaying and comparing every command (prefill included).
//     No snapshot is used.
//
// Not measured:
//   * Power loss safety. A sync that returns early would look fast here.
//   * Reading from the device: recovery reads a file that was just written, so it
//     most likely comes from the OS cache.
//   * Chunk rotation (the chunk size limit is out of reach), create() and close().
//   * The time one command waits for its batch to fill.
//   * Writing back of data the OS still holds: in buffered mode it may happen
//     later, or never, because the file is deleted first.
//
// The cost of a sync depends wholly on the device, its cache, the file system and
// the OS. Figures from one machine say nothing about another.
//
// Batches count commands; the byte limit is off, and commit() is called here.
// In memory mode the batch size changes only how many events are read at once:
// JournaledExchange releases them with every command in that mode.
// fsync configurations stop after --max-syncs batches, so with small batches
// they cover a shorter part of the workload; see the "commands" column.
//
// Replicates run in one process. Each runs every configuration once, in an order
// shuffled with --order-seed, so slow drift does not favor one of them. The event
// checksum of every run must equal that of a plain exchange, or nothing is reported.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/core/rng.hpp"
#include "agora/replay/journaled_exchange.hpp"
#include "workload.hpp"

#ifndef AGORA_BUILD_TYPE
#define AGORA_BUILD_TYPE "unknown"
#endif
#ifndef AGORA_CXX_FLAGS
#define AGORA_CXX_FLAGS "unknown"
#endif
#ifndef AGORA_COMPILER_ID
#define AGORA_COMPILER_ID "unknown compiler"
#endif
#ifndef AGORA_COMPILER_VERSION
#define AGORA_COMPILER_VERSION ""
#endif

using namespace agora;
using namespace agora::replay;
namespace fs = std::filesystem;
using Book = book::PoolDenseBook;
using Journaled = JournaledExchange<Book>;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::size_t kBatches[] = {1, 16, 256, 4096};
constexpr std::size_t kRecoverBatch = 4096;
constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max();

struct Args {
  std::string dir, workload = "w1-10k", out;
  std::uint64_t seed = 1001, order_seed = 20261215;
  std::size_t replicates = 5, commands = 0, max_syncs = 2000;  // commands 0: all
};

[[noreturn]] void usage(const std::string& msg) {
  std::fprintf(stderr,
               "journal_bench: %s\nusage: journal_bench --dir D [--workload W] [--seed N] [--replicates N] "
               "[--commands N] [--max-syncs N] [--order-seed N] [--out raw.csv]\n",
               msg.c_str());
  std::exit(2);
}

std::uint64_t number(const std::string& key, const std::string& v) {
  char* end = nullptr;
  const std::uint64_t n = std::strtoull(v.c_str(), &end, 10);
  if (v.empty() || v[0] < '0' || v[0] > '9' || *end != '\0') usage(key + " needs a number");
  return n;
}

Args parse(int argc, char** argv) {
  Args a;
  for (int i = 1; i < argc; i += 2) {
    const std::string k = argv[i];
    if (i + 1 == argc) usage(k + " needs a value");
    const std::string v = argv[i + 1];
    if (k == "--dir") a.dir = v;
    else if (k == "--workload") a.workload = v;
    else if (k == "--out") a.out = v;
    else if (k == "--seed") a.seed = number(k, v);
    else if (k == "--order-seed") a.order_seed = number(k, v);
    else if (k == "--replicates") a.replicates = static_cast<std::size_t>(number(k, v));
    else if (k == "--commands") a.commands = static_cast<std::size_t>(number(k, v));
    else if (k == "--max-syncs") a.max_syncs = static_cast<std::size_t>(number(k, v));
    else usage("unknown argument " + k);
  }
  if (a.dir.empty()) usage("--dir is required");
  if (!fs::is_directory(a.dir)) usage("--dir is not an existing directory");
  if (a.replicates == 0 || a.max_syncs == 0) usage("--replicates and --max-syncs must be at least 1");
  return a;
}

// Passes every call on, and counts what reaches the files.
struct Counts {
  std::uint64_t bytes = 0, syncs = 0;
};

class CountingFile final : public AppendFile {
 public:
  CountingFile(std::unique_ptr<AppendFile> file, Counts& counts) : file_(std::move(file)), counts_(counts) {}
  bool append(std::span<const std::uint8_t> bytes) override {
    counts_.bytes += bytes.size();
    return file_->append(bytes);
  }
  bool sync() override {
    ++counts_.syncs;
    return file_->sync();
  }

 private:
  std::unique_ptr<AppendFile> file_;
  Counts& counts_;
};

class CountingDirectory final : public Directory {
 public:
  explicit CountingDirectory(Directory& dir) : dir_(dir) {}
  bool list(std::vector<std::string>& names) override { return dir_.list(names); }
  bool read(const std::string& name, std::vector<std::uint8_t>& out) override { return dir_.read(name, out); }
  std::unique_ptr<AppendFile> create(const std::string& name) override { return wrap(dir_.create(name)); }
  std::unique_ptr<AppendFile> open_append(const std::string& name) override { return wrap(dir_.open_append(name)); }
  bool publish(const std::string& from, const std::string& to) override { return dir_.publish(from, to); }
  bool truncate(const std::string& name, std::uint64_t size) override { return dir_.truncate(name, size); }
  bool rewrite(const std::string& name, std::uint64_t offset) override { return dir_.rewrite(name, offset); }
  bool remove(const std::string& name) override { return dir_.remove(name); }
  const Counts& counts() const { return counts_; }

 private:
  std::unique_ptr<AppendFile> wrap(std::unique_ptr<AppendFile> file) {
    if (!file) return nullptr;
    return std::make_unique<CountingFile>(std::move(file), counts_);
  }
  Directory& dir_;
  Counts counts_;
};

// A directory made here and removed at the end.
class OwnDirectory {
 public:
  explicit OwnDirectory(fs::path path) : path_(std::move(path)) {
    if (!fs::create_directory(path_)) throw std::runtime_error("directory already exists: " + path_.string());
  }
  OwnDirectory(const OwnDirectory&) = delete;
  OwnDirectory& operator=(const OwnDirectory&) = delete;
  ~OwnDirectory() {
    std::error_code error;
    fs::remove_all(path_, error);
    if (error) std::fprintf(stderr, "could not delete %s: %s\n", path_.string().c_str(), error.message().c_str());
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

// Reads every event once, in order, so that no work can be skipped.
struct Sink {
  std::uint64_t checksum = 0x9E3779B97F4A7C15ull;
  void consume(std::vector<Event>& events) {
    for (const Event& e : events) {
      const std::uint64_t x = static_cast<std::uint64_t>(e.type) ^ (e.order_id << 8) ^ (e.other_order_id << 20) ^
                              static_cast<std::uint64_t>(e.price) * 0x100000001b3ull ^
                              static_cast<std::uint64_t>(e.qty) * 0x9E3779B97F4A7C15ull ^ e.event_seq;
      checksum = (checksum ^ x) * 0x100000001b3ull + 0x632BE59BD9B4E019ull;
    }
    events.clear();
  }
};

enum class Kind { Plain, Memory, Buffered, Fsync, Recovery };
const char* name_of(Kind k) {
  switch (k) {
    case Kind::Plain: return "plain exchange";
    case Kind::Memory: return "memory";
    case Kind::Buffered: return "buffered";
    case Kind::Fsync: return "fsync";
    case Kind::Recovery: return "recovery";
  }
  return "?";
}

struct Config {
  Kind kind;
  std::size_t batch;     // 0: does not apply
  std::size_t commands;  // measured
};

struct Sample {
  std::size_t replicate = 0, position = 0;
  std::uint64_t commands = 0;
  double secs = 0;
  std::uint64_t bytes = 0, syncs = 0;
  std::vector<std::int64_t> commit_ns{};  // sorted; fsync only

  double rate() const { return static_cast<double>(commands) / secs; }
  double bytes_per_command() const { return static_cast<double>(bytes) / static_cast<double>(commands); }
  // Nearest sample at or below the rank, as in agora_bench.
  double commit_us(double p) const {
    const auto at = static_cast<std::size_t>(p * static_cast<double>(commit_ns.size() - 1));
    return static_cast<double>(commit_ns[at]) / 1e3;
  }
};

double seconds(Clock::time_point from, Clock::time_point to) {
  return std::chrono::duration<double>(to - from).count();
}

void need(JournalError e, const char* what) {
  if (e != JournalError::None) throw std::runtime_error(std::string(what) + ": " + std::string(to_string(e)));
}
void need_same(std::uint64_t got, std::uint64_t expected) {
  if (got != expected) throw std::runtime_error("events differ from the plain exchange; nothing is reported");
}

std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

void add_instrument(Exchange<Book>& ex, const bench::Workload& w) {
  if (ex.add_instrument(w.spec) != SpecError::None) throw std::runtime_error("this book cannot hold the workload");
}

Sample run_plain(const bench::Workload& w, const Config& c, std::uint64_t expected) {
  Exchange<Book> ex(w.cfg);
  add_instrument(ex, w);
  std::vector<Event> out;
  out.reserve(4096);
  for (std::size_t i = 0; i < w.prefill; ++i) {
    ex.process(w.commands[i], out);
    out.clear();
  }
  Sink sink;
  const auto t0 = Clock::now();
  for (std::size_t i = w.prefill; i < w.prefill + c.commands; ++i) {
    ex.process(w.commands[i], out);
    sink.consume(out);
  }
  const auto t1 = Clock::now();
  need_same(sink.checksum, expected);
  Sample s;
  s.commands = c.commands;
  s.secs = seconds(t0, t1);
  return s;
}

// `recovery`, if given, receives the timing of reopening the journal.
Sample run_journaled(const bench::Workload& w, const Config& c, std::uint64_t expected, const fs::path& root,
                     Sample* recovery) {
  const OwnDirectory files(root / "journal");
  std::unique_ptr<Directory> dir;
  std::unique_ptr<CountingDirectory> counting;
  if (c.kind != Kind::Memory) {
    std::string error;
    dir = open_directory(utf8(files.path()), error);
    if (!dir) throw std::runtime_error(error);
    counting = std::make_unique<CountingDirectory>(*dir);
  }

  JournalMeta meta;
  meta.run_id[0] = 1;
  meta.venue_id = 1;
  meta.durability = c.kind == Kind::Memory     ? DurabilityMode::Memory
                    : c.kind == Kind::Buffered ? DurabilityMode::Buffered
                                               : DurabilityMode::BatchFsync;
  meta.config = w.cfg;
  meta.engine = "pool_dense";
  meta.instruments = {w.spec};
  const WriterOptions no_rotation{std::uint64_t{1} << 40};
  const BatchLimits manual{kNoLimit, kNoLimit};

  JournalError err{};
  auto x = Journaled::create(counting.get(), meta, err, no_rotation, manual);
  if (!x) throw std::runtime_error("create: " + std::string(to_string(err)));
  std::vector<Event> out;
  out.reserve(4096);
  for (std::size_t i = 0; i < w.prefill; ++i) need(x->submit(w.commands[i], out), "submit");
  need(x->commit(out), "commit");
  out.clear();

  Sample s;
  s.commands = c.commands;
  const bool timed = c.kind == Kind::Fsync;
  if (timed) s.commit_ns.reserve(c.commands / c.batch + 1);
  const Counts before = counting ? counting->counts() : Counts{};
  Sink sink;
  const auto t0 = Clock::now();
  for (std::size_t i = 0; i < c.commands;) {
    const std::size_t end = std::min(i + c.batch, c.commands);
    for (; i < end; ++i) need(x->submit(w.commands[w.prefill + i], out), "submit");
    if (timed) {
      const auto a = Clock::now();
      const JournalError e = x->commit(out);
      const auto b = Clock::now();
      need(e, "commit");
      s.commit_ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
    } else {
      need(x->commit(out), "commit");
    }
    sink.consume(out);
  }
  const auto t1 = Clock::now();
  s.secs = seconds(t0, t1);
  if (counting) {
    s.bytes = counting->counts().bytes - before.bytes;
    s.syncs = counting->counts().syncs - before.syncs;
  }
  need_same(sink.checksum, expected);
  std::sort(s.commit_ns.begin(), s.commit_ns.end());

  if (recovery != nullptr) {
    // Not closed, so open() starts no new chunk. In fsync mode the file proves
    // all but its last batch durable, so only that is written and synced again.
    x.reset();
    RecoverReport report;
    const auto a = Clock::now();
    x = Journaled::open(*dir, report, {}, no_rotation, manual);
    const auto b = Clock::now();
    if (!x) throw std::runtime_error("open: " + std::string(to_string(report.error)) + ": " + report.detail);
    if (report.last_ingress != w.prefill + c.commands) throw std::runtime_error("recovery found another command count");
    recovery->commands = report.last_ingress;
    recovery->secs = seconds(a, b);
    recovery->bytes = report.offset;  // the whole file: there is one chunk
  }
  return s;
}

// The plain exchange's checksum after each command count that is needed.
std::map<std::size_t, std::uint64_t> expected_checksums(const bench::Workload& w, const std::vector<Config>& configs) {
  std::map<std::size_t, std::uint64_t> sums;
  for (const Config& c : configs) sums[c.commands] = 0;
  const std::size_t most = sums.rbegin()->first;
  Exchange<Book> ex(w.cfg);
  add_instrument(ex, w);
  std::vector<Event> out;
  for (std::size_t i = 0; i < w.prefill; ++i) {
    ex.process(w.commands[i], out);
    out.clear();
  }
  Sink sink;
  for (std::size_t n = 1; n <= most; ++n) {
    ex.process(w.commands[w.prefill + n - 1], out);
    sink.consume(out);
    if (const auto it = sums.find(n); it != sums.end()) it->second = sink.checksum;
  }
  return sums;
}

// "median [min-max]", or one number if all are equal.
template <class Get>
std::string spread(const std::vector<Sample>& samples, int digits, Get get) {
  std::vector<double> v;
  for (const Sample& s : samples) v.push_back(get(s));
  std::sort(v.begin(), v.end());
  const std::size_t n = v.size();
  const double median = n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
  char text[128];
  if (v.front() < v.back())
    std::snprintf(text, sizeof text, "%.*f [%.*f-%.*f]", digits, median, digits, v.front(), digits, v.back());
  else
    std::snprintf(text, sizeof text, "%.*f", digits, median);
  return text;
}

void print_row(const Config& c, const std::vector<Sample>& samples) {
  std::string bytes = "-", syncs = "-", p50 = "-", p99 = "-", max = "-";
  if (c.kind != Kind::Plain && c.kind != Kind::Memory)
    bytes = spread(samples, 1, [](const Sample& s) { return s.bytes_per_command(); });
  if (c.kind == Kind::Fsync) {
    syncs = spread(samples, 0, [](const Sample& s) { return static_cast<double>(s.syncs); });
    p50 = spread(samples, 1, [](const Sample& s) { return s.commit_us(0.50); });
    p99 = spread(samples, 1, [](const Sample& s) { return s.commit_us(0.99); });
    max = spread(samples, 1, [](const Sample& s) { return s.commit_us(1.0); });
  }
  const std::string batch = c.batch == 0 ? "-" : std::to_string(c.batch);
  const std::string rate = spread(samples, 4, [](const Sample& s) { return s.rate() / 1e6; });
  std::printf("| %s | %s | %llu | %s | %s | %s | %s | %s | %s |\n", name_of(c.kind), batch.c_str(),
              static_cast<unsigned long long>(samples.front().commands), rate.c_str(), bytes.c_str(), syncs.c_str(),
              p50.c_str(), p99.c_str(), max.c_str());
}

void write_csv_row(std::ostream& out, const Config& c, const Sample& s) {
  char text[256];
  std::snprintf(text, sizeof text, "%zu,%zu,%s,%zu,%llu,%.9f,%.3f,%llu,%llu,", s.replicate, s.position, name_of(c.kind),
                c.batch, static_cast<unsigned long long>(s.commands), s.secs, s.rate(),
                static_cast<unsigned long long>(s.bytes), static_cast<unsigned long long>(s.syncs));
  out << text;
  if (s.commit_ns.empty()) {
    out << ",,\n";
  } else {
    std::snprintf(text, sizeof text, "%.3f,%.3f,%.3f\n", s.commit_us(0.50), s.commit_us(0.99), s.commit_us(1.0));
    out << text;
  }
  out.flush();
}

int run(const Args& a) {
  const auto defs = bench::all_workloads();
  const auto def =
      std::find_if(defs.begin(), defs.end(), [&](const bench::WorkloadDef& d) { return d.name == a.workload; });
  if (def == defs.end()) usage("unknown --workload");
  std::ofstream csv;
  if (!a.out.empty()) {
    if (fs::exists(a.out)) usage("--out exists already; raw results are not overwritten");
    csv.open(a.out);
    csv << "replicate,position,configuration,batch,commands,elapsed_s,commands_per_s,journal_bytes,syncs,"
           "commit_p50_us,commit_p99_us,commit_max_us\n";
    if (!csv) usage("cannot write --out");
  }
  const auto stamp = Clock::now().time_since_epoch().count();
  const OwnDirectory root(fs::path(a.dir) / ("agora-journal-bench-" + std::to_string(stamp)));

  std::fprintf(stderr, "generating %s\n", a.workload.c_str());
  const bench::Workload w = bench::Generator(*def, a.seed).build();
  std::size_t ops = w.commands.size() - w.prefill;
  if (a.commands > 0) ops = std::min(ops, a.commands);

  std::vector<Config> configs{{Kind::Plain, 0, ops}};
  for (const Kind k : {Kind::Memory, Kind::Buffered})
    for (const std::size_t b : kBatches) configs.push_back({k, b, ops});
  for (const std::size_t b : kBatches)
    configs.push_back({Kind::Fsync, b, ops / b < a.max_syncs ? ops : a.max_syncs * b});
  const auto expected = expected_checksums(w, configs);

  std::vector<std::vector<Sample>> results(configs.size());
  const Config recovery_config{Kind::Recovery, 0, 0};
  std::vector<Sample> recoveries;
  Rng rng(a.order_seed);
  std::vector<std::size_t> order(configs.size());
  for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
  for (std::size_t rep = 1; rep <= a.replicates; ++rep) {
    // Not std::shuffle: its result differs between standard libraries.
    for (std::size_t i = order.size(); i > 1; --i)
      std::swap(order[i - 1], order[static_cast<std::size_t>(rng.below(i))]);
    for (std::size_t at = 0; at < order.size(); ++at) {
      const Config& c = configs[order[at]];
      const bool reopen = c.kind == Kind::Fsync && c.batch == kRecoverBatch;
      Sample again;
      Sample s = c.kind == Kind::Plain
                     ? run_plain(w, c, expected.at(c.commands))
                     : run_journaled(w, c, expected.at(c.commands), root.path(), reopen ? &again : nullptr);
      s.replicate = again.replicate = rep;
      s.position = again.position = at + 1;
      std::fprintf(stderr, "replicate %zu: %s %zu done\n", rep, name_of(c.kind), c.batch);
      if (csv.is_open()) write_csv_row(csv, c, s);
      if (reopen && csv.is_open()) write_csv_row(csv, recovery_config, again);
      results[order[at]].push_back(std::move(s));
      if (reopen) recoveries.push_back(std::move(again));
    }
  }

  std::printf("Workload %s (version %d, seed %llu), %zu prefill commands, engine pool_dense.  \n", a.workload.c_str(),
              bench::kWorkloadVersion, static_cast<unsigned long long>(a.seed), w.prefill);
  std::printf("Build: %s, %s %s, flags `%s`.  \n", AGORA_BUILD_TYPE, AGORA_COMPILER_ID, AGORA_COMPILER_VERSION,
              AGORA_CXX_FLAGS);
  std::printf("%zu replicates in one process, interleaved (order seed %llu). Cells: median [min-max] over "
              "replicates.  \n",
              a.replicates, static_cast<unsigned long long>(a.order_seed));
  std::printf("The storage device is not identified here; sync cost depends on it.\n\n");
  std::printf("| configuration | batch | commands | M commands/s | journal bytes/command | syncs | commit p50 (us) | "
              "commit p99 (us) | commit max (us) |\n|---|---:|---:|---:|---:|---:|---:|---:|---:|\n");
  for (std::size_t i = 0; i < configs.size(); ++i) print_row(configs[i], results[i]);
  print_row(recovery_config, recoveries);
  if (csv.is_open() && !csv) throw std::runtime_error("writing --out failed");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(parse(argc, argv));
  } catch (const std::exception& e) {
    std::fprintf(stderr, "journal_bench: %s\n", e.what());
    return 1;
  }
}
