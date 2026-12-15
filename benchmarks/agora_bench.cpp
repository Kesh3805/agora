// agora_bench — one engine, one workload, one boundary, one mode; one JSON line.
//
//   agora_bench --workload w1-100k --engine pool_dense --boundary book --mode throughput [--seed 1001]
//
// Procedure (all outside the timed region unless stated):
//   1. Generate the workload with the reference exchange (workload.hpp).
//   2. Replay it through the REFERENCE engine at the same boundary to obtain
//      the expected output checksum and final snapshot hash; destroy it.
//   3. Construct the candidate engine; replay the prefill (untimed).
//   4. TIMED: replay the measured commands (throughput: one timer pair;
//      latency: one pair per op, closed loop), consuming every event into an
//      order-sensitive checksum.
//   5. Verify: checksum and final snapshot hash equal the reference's, book
//      invariants hold. `valid` is false otherwise — such a run must not be
//      reported as a result.
//
// Boundaries:
//   book     — book-level ops recorded from the reference venue (submit /
//              cancel / replace with venue ids) + event production + consumption.
//   exchange — Exchange::process (idempotency, validation, ids, book) + consumption.
// Neither includes I/O, persistence, network or strategy.

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/core/canonical.hpp"
#include "workload.hpp"

// ---- heap accounting -------------------------------------------------------
// Every allocation carries a 16-byte header with its size, so live bytes and
// the high-water mark can be tracked. Single-threaded program.
namespace {
std::size_t g_allocs = 0, g_live = 0, g_peak = 0;
}
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
// Once inlined, GCC sees `q - 16` against the caller's object and reports a
// false -Warray-bounds; keeping these out of line also keeps them honest.
#pragma GCC diagnostic ignored "-Warray-bounds"
#endif
[[gnu::noinline]] void* operator new(std::size_t n) {
  auto* p = static_cast<unsigned char*>(std::malloc(n + 16));
  if (!p) throw std::bad_alloc();
  std::memcpy(p, &n, sizeof n);
  ++g_allocs;
  g_live += n;
  g_peak = std::max(g_peak, g_live);
  return p + 16;
}
[[gnu::noinline]] void operator delete(void* q) noexcept {
  if (!q) return;
  auto* p = static_cast<unsigned char*>(q) - 16;
  std::size_t n;
  std::memcpy(&n, p, sizeof n);
  g_live -= n;
  std::free(p);
}
void operator delete(void* q, std::size_t) noexcept { operator delete(q); }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

using namespace agora;
using namespace agora::bench;
using Clock = std::chrono::steady_clock;

namespace {
std::string g_pinning = "none";
}

namespace {

struct Args {
  std::string workload = "w1-10k", engine = "pool_sparse", boundary = "book", mode = "throughput";
  std::uint64_t seed = 1001;
  int pin = -1;  // CPU to pin the process to (-1: no pinning)
};

[[noreturn]] void usage(const char* msg) {
  std::fprintf(stderr, "agora_bench: %s\nusage: agora_bench --workload W --engine ref|pool_sparse|pool_dense|pool_hashed "
                       "--boundary book|exchange|exchange-seq --mode throughput|latency [--seed N] [--pin CPU]\n", msg);
  std::exit(2);
}

Args parse(int argc, char** argv) {
  Args a;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string k = argv[i], v = argv[i + 1];
    if (k == "--workload") a.workload = v;
    else if (k == "--engine") a.engine = v;
    else if (k == "--boundary") a.boundary = v;
    else if (k == "--mode") a.mode = v;
    else if (k == "--seed") a.seed = std::strtoull(v.c_str(), nullptr, 10);
    else if (k == "--pin") a.pin = std::atoi(v.c_str());
    else usage(("unknown argument " + k).c_str());
  }
  if (a.boundary != "book" && a.boundary != "exchange" && a.boundary != "exchange-seq") usage("bad --boundary");
  if (a.mode != "throughput" && a.mode != "latency") usage("bad --mode");
  if (a.engine != "ref" && a.engine != "pool_sparse" && a.engine != "pool_dense" && a.engine != "pool_hashed")
    usage("bad --engine");
  return a;
}

struct Sink {
  std::uint64_t checksum = 0x9E3779B97F4A7C15ull;
  std::uint64_t events = 0, trades = 0;
  void consume(std::vector<Event>& v) {
    for (const Event& e : v) {
      // Order-sensitive fold over the semantic payload.
      std::uint64_t x = static_cast<std::uint64_t>(e.type) ^ (e.order_id << 8) ^ (e.other_order_id << 20) ^
                        static_cast<std::uint64_t>(e.price) * 0x100000001b3ull ^
                        static_cast<std::uint64_t>(e.qty) * 0x9E3779B97F4A7C15ull ^
                        static_cast<std::uint64_t>(e.qty2) * 31 ^ static_cast<std::uint64_t>(e.qty3) * 131 ^
                        (static_cast<std::uint64_t>(e.reason) << 48) ^ e.exec_id;
      checksum = (checksum ^ x) * 0x100000001b3ull + 0x632BE59BD9B4E019ull;
      trades += e.type == EventType::TradeExecuted;
    }
    events += v.size();
    v.clear();
  }
};

template <class Book>
struct BookDriver {
  explicit BookDriver(const Workload& w) : book(w.spec) { out.reserve(4096); }
  Book book;
  std::vector<Event> out;
  Seq ev = 1;
  ExecId ex = 1;
  Seq ingress = 1;
  void apply(const Workload& w, std::size_t i) {
    const BookOp& op = w.book_ops[i];
    EventEmitter em(out, ev, ex, Envelope{ingress++, 0, 1, op.src, 0});
    switch (op.kind) {
      case OpKind::Submit: book.submit(op.id, op.src, op.side, op.px, op.qty, op.tif, op.residual, em); break;
      case OpKind::Cancel: book.cancel(op.id, em); break;
      case OpKind::Replace: book.replace(op.id, op.id2, op.px, op.qty, em); break;
      case OpKind::None: break;
    }
  }
  const Book& the_book() const { return book; }
};

template <class Book>
struct ExchangeDriver {
  explicit ExchangeDriver(const Workload& w) : ex(w.cfg) {
    ex.add_instrument(w.spec);
    out.reserve(4096);
  }
  Exchange<Book> ex;
  std::vector<Event> out;
  void apply(const Workload& w, std::size_t i) { ex.process(w.commands[i], out); }
  const Book& the_book() const { return *ex.book(1); }
};

struct Expected {
  std::uint64_t checksum, snapshot_hash, events;
};

template <template <class> class Driver>
Expected reference_expectation(const Workload& w) {
  auto d = std::make_unique<Driver<reference::RefBook>>(w);
  Sink sink;
  for (std::size_t i = 0; i < w.prefill; ++i) {
    d->apply(w, i);
    d->out.clear();
  }
  for (std::size_t i = w.prefill; i < w.commands.size(); ++i) {
    d->apply(w, i);
    sink.consume(d->out);
  }
  return {sink.checksum, canonical::hash_snapshot(d->the_book().snapshot()), sink.events};
}

unsigned long long u(std::uint64_t v) { return static_cast<unsigned long long>(v); }

double pct(const std::vector<std::int64_t>& s, double p) {
  return static_cast<double>(s[static_cast<std::size_t>(p * static_cast<double>(s.size() - 1))]);
}

struct ClockInfo {
  std::int64_t resolution_ns;      // smallest nonzero difference between consecutive reads
  std::int64_t empty_pair_p50_ns;  // timer pair around nothing: the floor of every latency sample
};
ClockInfo measure_clock() {
  std::int64_t res = INT64_MAX;
  for (int i = 0; i < 200'000; ++i) {
    const auto a = Clock::now();
    auto b = Clock::now();
    while (b == a) b = Clock::now();
    res = std::min<std::int64_t>(res, std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
    if (i > 1000 && res <= 1) break;
  }
  std::vector<std::int64_t> pairs(200'000);
  for (auto& p : pairs) {
    const auto a = Clock::now();
    p = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - a).count();
  }
  std::sort(pairs.begin(), pairs.end());
  return {res, pairs[pairs.size() / 2]};
}

template <class Book>
std::size_t static_bytes(const Book& b) {
  if constexpr (requires { b.memory_bytes(); }) return b.memory_bytes();
  else return 0;
}

template <template <class> class Driver, class Book>
int run(const Args& a, const Workload& w) {
  const Expected expected = reference_expectation<Driver>(w);

  const std::size_t heap_base = g_live;
  g_peak = g_live;
  auto d = std::make_unique<Driver<Book>>(w);
  for (std::size_t i = 0; i < w.prefill; ++i) {
    d->apply(w, i);
    d->out.clear();
  }
  const std::size_t measured = w.commands.size() - w.prefill;
  std::vector<std::int64_t> samples;
  if (a.mode == "latency") samples.resize(measured);
  Sink sink;
  const std::size_t allocs_before = g_allocs;

  const auto t0 = Clock::now();
  if (a.mode == "throughput") {
    for (std::size_t i = w.prefill; i < w.commands.size(); ++i) {
      d->apply(w, i);
      sink.consume(d->out);
    }
  } else {
    for (std::size_t i = w.prefill, k = 0; i < w.commands.size(); ++i, ++k) {
      const auto s = Clock::now();
      d->apply(w, i);
      sink.consume(d->out);
      samples[k] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - s).count();
    }
  }
  const auto t1 = Clock::now();
  const std::size_t allocs = g_allocs - allocs_before;
  const std::size_t heap_peak_growth = g_peak - heap_base;

  const std::string inv = d->the_book().check_invariants();
  const std::uint64_t snap_hash = canonical::hash_snapshot(d->the_book().snapshot());
  const bool equivalent = sink.checksum == expected.checksum && snap_hash == expected.snapshot_hash &&
                          sink.events == expected.events;
  const bool valid = equivalent && inv.empty();
  const double secs = std::chrono::duration<double>(t1 - t0).count();
  const auto& st = w.stats;

  std::printf("{\"schema_version\":1,\"workload\":\"%s\",\"workload_version\":%d,\"description\":\"%s\",", w.def.name.c_str(),
              kWorkloadVersion, w.def.description.c_str());
  std::printf("\"engine\":\"%s\",\"boundary\":\"%s\",\"mode\":\"%s\",\"seed\":%llu,", a.engine.c_str(), a.boundary.c_str(),
              a.mode.c_str(), static_cast<unsigned long long>(a.seed));
  std::printf("\"prefill_ops\":%zu,\"ops\":%zu,\"events\":%llu,\"trades\":%llu,\"elapsed_s\":%.6f,", w.prefill, measured,
              static_cast<unsigned long long>(sink.events), static_cast<unsigned long long>(sink.trades), secs);
  std::printf("\"ops_per_s\":%.1f,\"events_per_s\":%.1f,", static_cast<double>(measured) / secs,
              static_cast<double>(sink.events) / secs);
  std::printf("\"heap_allocs_measured\":%zu,\"heap_allocs_per_op\":%.4f,\"heap_peak_bytes_since_construction\":%zu,", allocs,
              static_cast<double>(allocs) / static_cast<double>(measured), heap_peak_growth);
  if (const std::size_t sb = static_bytes(d->the_book()); sb) std::printf("\"book_static_bytes\":%zu,", sb);
  if (a.mode == "latency") {
    std::sort(samples.begin(), samples.end());
    std::printf("\"latency_ns\":{\"n\":%zu,\"p50\":%.0f,\"p95\":%.0f,\"p99\":%.0f,\"p999\":%.0f,\"max\":%.0f,"
                "\"closed_loop\":true,\"includes_timer_overhead\":true},",
                samples.size(), pct(samples, .5), pct(samples, .95), pct(samples, .99), pct(samples, .999),
                static_cast<double>(samples.back()));
    const ClockInfo ci = measure_clock();
    std::printf("\"clock\":{\"source\":\"std::chrono::steady_clock\",\"resolution_ns\":%lld,\"empty_pair_p50_ns\":%lld},",
                static_cast<long long>(ci.resolution_ns), static_cast<long long>(ci.empty_pair_p50_ns));
  }
  std::printf("\"workload_stats\":{\"cmd_new_passive\":%llu,\"cmd_cancel\":%llu,\"cmd_replace\":%llu,\"cmd_aggressive\":%llu,"
              "\"aggr_ioc\":%llu,\"aggr_fok\":%llu,\"aggr_market\":%llu,\"fok_unfillable\":%llu,\"rejects\":%llu,"
              "\"trades_per_aggressive\":%.3f,\"resting_min\":%llu,\"resting_p50\":%llu,\"resting_max\":%llu,"
              "\"end_bid_levels\":%llu,\"end_ask_levels\":%llu},",
              u(st.cmd_new_passive), u(st.cmd_cancel), u(st.cmd_replace),
              u(st.cmd_aggressive), u(st.aggr_ioc), u(st.aggr_fok),
              u(st.aggr_market), u(st.fok_unfillable), u(st.rejects),
              st.trades_per_aggressive, u(st.occ_min), u(st.occ_p50),
              u(st.occ_max), u(st.end_bid_levels), u(st.end_ask_levels));
  std::printf("\"checksum\":%llu,\"expected_checksum\":%llu,\"snapshot_hash\":%llu,\"expected_snapshot_hash\":%llu,",
              u(sink.checksum), u(expected.checksum), u(snap_hash),
              u(expected.snapshot_hash));
  std::printf("\"equivalent_to_reference\":%s,\"invariants\":\"%s\",\"valid\":%s,", equivalent ? "true" : "false",
              inv.empty() ? "ok" : inv.c_str(), valid ? "true" : "false");
  std::printf("\"idempotency\":\"%s\",\"pinning\":\"%s\",",
              a.boundary == "book" ? "n/a" : (w.cfg.idempotency == IdempotencyMode::Sequenced ? "sequenced" : "exact"),
              g_pinning.c_str());
  std::printf("\"build\":{\"type\":\"%s\",\"compiler\":\"%s %s\",\"flags\":\"%s\"}}\n", AGORA_BUILD_TYPE, AGORA_COMPILER_ID,
              AGORA_COMPILER_VERSION, AGORA_CXX_FLAGS);
  return valid ? 0 : 1;
}

template <template <class> class Driver>
int dispatch_engine(const Args& a, const Workload& w) {
  if (a.engine == "ref") return run<Driver, reference::RefBook>(a, w);
  if (a.engine == "pool_sparse") return run<Driver, book::PoolSparseBook>(a, w);
  if (a.engine == "pool_hashed") return run<Driver, book::PoolHashedBook>(a, w);
  return run<Driver, book::PoolDenseBook>(a, w);
}

}  // namespace

// Pins the process to one CPU and raises its priority, when asked. Applies to
// this benchmark process only; no system setting is changed. The outcome
// (including failure) is recorded in the result.
void apply_pinning(int cpu) {
  if (cpu < 0) {
    g_pinning = "none";
    return;
  }
#if defined(_WIN32)
  const bool aff = SetProcessAffinityMask(GetCurrentProcess(), DWORD_PTR{1} << cpu) != 0;
  const bool pri = SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS) != 0;
  g_pinning = "cpu " + std::to_string(cpu) + (aff ? "" : " (affinity FAILED)") +
              (pri ? ", HIGH_PRIORITY_CLASS" : ", priority FAILED");
#elif defined(__linux__)
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<std::size_t>(cpu), &set);
  const bool aff = sched_setaffinity(0, sizeof set, &set) == 0;
  g_pinning = "cpu " + std::to_string(cpu) + (aff ? "" : " (affinity FAILED)") + ", default priority";
#else
  g_pinning = "requested cpu " + std::to_string(cpu) + " (unsupported platform; not pinned)";
#endif
}

int main(int argc, char** argv) {
  const Args a = parse(argc, argv);
  const auto defs = all_workloads();
  auto it = std::find_if(defs.begin(), defs.end(), [&](const WorkloadDef& d) { return d.name == a.workload; });
  if (it == defs.end()) usage("unknown --workload (w0, w1-10k, w1-100k, w2-100k, w3-10k, w4-10k)");
  apply_pinning(a.pin);
  Workload w = Generator(*it, a.seed).build();
  if (a.boundary == "exchange-seq") {
    // Same commands; Sequenced idempotency (ADR-0009). Workload ids increase
    // per source and contain no retries, so events equal Exact mode's.
    w.cfg.idempotency = IdempotencyMode::Sequenced;
    w.cfg.max_sources = 64;
    w.cfg.retry_window = 1024;
  }
  return a.boundary == "book" ? dispatch_engine<BookDriver>(a, w) : dispatch_engine<ExchangeDriver>(a, w);
}
