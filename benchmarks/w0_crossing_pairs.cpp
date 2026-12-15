// W0 — alternating crossing pairs at one price (PRD §9 frozen workload W0).
//
// THIS IS AN EDUCATIONAL CONTROL, NOT A MARKET. Each pair is:
//   BUY 1 @ 100 GTC   -> rests (book holds at most ONE order)
//   SELL 1 @ 100 GTC  -> crosses, fully fills both
// It exercises the shortest possible paths through the engine and says
// nothing about deep books, cancels, sweeps or realistic flow (see W1+).
//
// Two timing boundaries (declared in output):
//   book     : RefBook::submit + event production + event consumption.
//              Excludes venue validation, idempotency, id allocation.
//   exchange : Exchange::process (dedup, validation, ids, book) + event
//              consumption. Excludes I/O, persistence, network, strategy.
// Two modes:
//   throughput : one timer pair around the whole measured loop.
//   latency    : a timer pair around every operation (closed loop: the next
//                operation starts when the previous finished, so this is
//                service time, NOT latency under offered load).
//
// Usage: agora_bench_w0 --boundary book|exchange --mode throughput|latency
//                       [--ops N] [--warmup N]
// Prints one JSON object on stdout.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "agora/reference/ref_book.hpp"
#include "agora/venue/exchange.hpp"

// ---- allocation counting -------------------------------------------------
// Replaces global operator new/delete to count heap allocations in the timed
// region. Single-threaded benchmark, so plain counters suffice.
namespace {
std::size_t g_allocs = 0;
std::size_t g_alloc_bytes = 0;
}  // namespace

// Both operator new and operator delete are replaced consistently with
// malloc/free, which the standard permits; GCC's -Wmismatched-new-delete
// cannot see that pairing and warns, so it is silenced for this block only.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void* operator new(std::size_t n) {
  ++g_allocs;
  g_alloc_bytes += n;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

using namespace agora;
using Clock = std::chrono::steady_clock;

namespace {

struct Args {
  std::string boundary = "book";
  std::string mode = "throughput";
  std::uint64_t ops = 2'000'000;
  std::uint64_t warmup = 200'000;
};

Args parse(int argc, char** argv) {
  Args a;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string k = argv[i], v = argv[i + 1];
    if (k == "--boundary") a.boundary = v;
    else if (k == "--mode") a.mode = v;
    else if (k == "--ops") a.ops = std::strtoull(v.c_str(), nullptr, 10);
    else if (k == "--warmup") a.warmup = std::strtoull(v.c_str(), nullptr, 10);
    else {
      std::fprintf(stderr, "unknown argument %s\n", k.c_str());
      std::exit(2);
    }
  }
  if ((a.boundary != "book" && a.boundary != "exchange") || (a.mode != "throughput" && a.mode != "latency") ||
      a.ops == 0 || a.ops % 2 != 0) {
    std::fprintf(stderr, "invalid arguments (ops must be even and > 0)\n");
    std::exit(2);
  }
  return a;
}

// Consumes events so the compiler cannot discard their production.
struct Sink {
  std::uint64_t checksum = 0;
  std::uint64_t events = 0;
  std::uint64_t trades = 0;
  void consume(std::vector<Event>& v) {
    for (const Event& e : v) {
      checksum = checksum * 31 + e.event_seq + e.order_id + e.exec_id + static_cast<std::uint64_t>(e.qty);
      trades += e.type == EventType::TradeExecuted;
    }
    events += v.size();
    v.clear();
  }
};

// Driver for the "book" boundary: ids and emitter owned here.
struct BookDriver {
  explicit BookDriver(const InstrumentSpec& s) : book(s) {}
  reference::RefBook book;
  std::vector<Event> out;
  Seq next_event = 1;
  ExecId next_exec = 1;
  OrderId next_id = 1;
  Seq ingress = 1;
  void op(std::uint64_t i) {
    const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
    EventEmitter em(out, next_event, next_exec, Envelope{ingress++, 0, 1, 1, i});
    book.submit(next_id++, 1, side, 100, 1, TimeInForce::GTC, CancelReason::None, em);
  }
  std::string check() const { return book.check_invariants(); }
  std::size_t resting() const { return book.resting_count(); }
};

struct ExchangeDriver {
  explicit ExchangeDriver(const InstrumentSpec& s, std::size_t dedup) : ex(make_cfg(dedup)) { ex.add_instrument(s); }
  static ExchangeConfig make_cfg(std::size_t dedup) {
    ExchangeConfig c;
    c.dedup_capacity = dedup;
    return c;
  }
  Exchange<reference::RefBook> ex;
  std::vector<Event> out;
  void op(std::uint64_t i) {
    const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
    ex.process(Command::limit(1, 1, i + 1, side, 100, 1, TimeInForce::GTC), out);
  }
  std::string check() const { return ex.book(1)->check_invariants(); }
  std::size_t resting() const { return ex.book(1)->resting_count(); }
};

struct ClockInfo {
  double resolution_ns = 0;     // smallest positive delta observed
  double empty_p50_ns = 0;      // timer pair around nothing
  double empty_p99_ns = 0;
  double zero_fraction = 0;     // fraction of empty pairs reading 0
};

ClockInfo measure_clock() {
  constexpr int kN = 1'000'000;
  std::vector<std::int64_t> d(kN);
  std::int64_t min_pos = INT64_MAX;
  int zeros = 0;
  for (int i = 0; i < kN; ++i) {
    const auto a = Clock::now();
    const auto b = Clock::now();
    d[static_cast<std::size_t>(i)] = std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count();
    if (d[static_cast<std::size_t>(i)] > 0) min_pos = std::min(min_pos, d[static_cast<std::size_t>(i)]);
    else ++zeros;
  }
  std::sort(d.begin(), d.end());
  ClockInfo c;
  c.resolution_ns = min_pos == INT64_MAX ? -1.0 : static_cast<double>(min_pos);
  c.empty_p50_ns = static_cast<double>(d[kN / 2]);
  c.empty_p99_ns = static_cast<double>(d[static_cast<std::size_t>(kN * 0.99)]);
  c.zero_fraction = static_cast<double>(zeros) / kN;
  return c;
}

double pct(const std::vector<std::int64_t>& sorted, double p) {
  const auto idx = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1));
  return static_cast<double>(sorted[idx]);
}

template <class Driver>
int run(Driver& d, const Args& a, const char* boundary_desc) {
  Sink sink;
  for (std::uint64_t i = 0; i < a.warmup; ++i) {
    d.op(i);
    sink.consume(d.out);
  }
  d.out.reserve(16);
  const ClockInfo clock = measure_clock();
  std::vector<std::int64_t> samples;
  if (a.mode == "latency") samples.resize(a.ops);

  const std::uint64_t base = a.warmup;
  const std::uint64_t events_before = sink.events, trades_before = sink.trades;
  const std::size_t allocs_before = g_allocs, bytes_before = g_alloc_bytes;
  const auto t0 = Clock::now();
  if (a.mode == "throughput") {
    for (std::uint64_t i = 0; i < a.ops; ++i) {
      d.op(base + i);
      sink.consume(d.out);
    }
  } else {
    for (std::uint64_t i = 0; i < a.ops; ++i) {
      const auto s = Clock::now();
      d.op(base + i);
      sink.consume(d.out);
      const auto e = Clock::now();
      samples[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(e - s).count();
    }
  }
  const auto t1 = Clock::now();
  const std::size_t allocs = g_allocs - allocs_before, bytes = g_alloc_bytes - bytes_before;
  const double secs = std::chrono::duration<double>(t1 - t0).count();
  const std::uint64_t events = sink.events - events_before, trades = sink.trades - trades_before;

  // Post-run correctness: every pair must have traded and the book be empty.
  const std::string inv = d.check();
  const bool valid = inv.empty() && d.resting() == 0 && trades == a.ops / 2;

  std::printf("{\"workload\":\"W0-crossing-pairs\",\"boundary\":\"%s\",\"boundary_desc\":\"%s\",\"mode\":\"%s\",",
              a.boundary.c_str(), boundary_desc, a.mode.c_str());
  std::printf("\"engine\":\"reference\",\"ops\":%llu,\"warmup_ops\":%llu,\"events\":%llu,\"trades\":%llu,",
              static_cast<unsigned long long>(a.ops), static_cast<unsigned long long>(a.warmup),
              static_cast<unsigned long long>(events), static_cast<unsigned long long>(trades));
  std::printf("\"elapsed_s\":%.6f,\"ops_per_s\":%.1f,\"events_per_s\":%.1f,\"trades_per_s\":%.1f,", secs,
              static_cast<double>(a.ops) / secs, static_cast<double>(events) / secs,
              static_cast<double>(trades) / secs);
  std::printf("\"heap_allocs\":%zu,\"heap_allocs_per_op\":%.3f,\"heap_bytes_per_op\":%.1f,", allocs,
              static_cast<double>(allocs) / static_cast<double>(a.ops),
              static_cast<double>(bytes) / static_cast<double>(a.ops));
  if (a.mode == "latency") {
    std::sort(samples.begin(), samples.end());
    std::printf("\"latency_ns\":{\"n\":%zu,\"p50\":%.0f,\"p95\":%.0f,\"p99\":%.0f,\"p999\":%.0f,\"max\":%.0f,"
                "\"includes_timer_overhead\":true},",
                samples.size(), pct(samples, 0.50), pct(samples, 0.95), pct(samples, 0.99), pct(samples, 0.999),
                static_cast<double>(samples.back()));
  }
  std::printf("\"clock\":{\"source\":\"std::chrono::steady_clock\",\"resolution_ns\":%.0f,\"empty_pair_p50_ns\":%.0f,"
              "\"empty_pair_p99_ns\":%.0f,\"empty_pair_zero_fraction\":%.4f},",
              clock.resolution_ns, clock.empty_p50_ns, clock.empty_p99_ns, clock.zero_fraction);
  std::printf("\"checksum\":%llu,\"valid\":%s,\"invariants\":\"%s\",",
              static_cast<unsigned long long>(sink.checksum), valid ? "true" : "false", inv.empty() ? "ok" : "FAILED");
  std::printf("\"build\":{\"type\":\"%s\",\"compiler\":\"%s %s\",\"flags\":\"%s\"}}\n", AGORA_BUILD_TYPE,
              AGORA_COMPILER_ID, AGORA_COMPILER_VERSION, AGORA_CXX_FLAGS);
  return valid ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  const Args a = parse(argc, argv);
  const InstrumentSpec spec = make_test_instrument(1, 1024);
  if (a.boundary == "book") {
    BookDriver d(spec);
    return run(d, a, "RefBook::submit + event production + consumption; excludes validation/dedup/ids");
  }
  ExchangeDriver d(spec, static_cast<std::size_t>(a.ops + a.warmup));
  return run(d, a, "Exchange::process (dedup+validation+ids+book) + event consumption; excludes I/O");
}
