// Where does book-boundary time go? Replays a frozen workload's book ops
// through an engine, reading the clock between consecutive ops (intervals
// telescope, so their sum is the exact total) and attributing each interval
// to the op's kind. Also runs a variant that skips the checksum fold.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

#include "agora/book/pool_book.hpp"
#include "workload.hpp"

using namespace agora;
using namespace agora::bench;
using Clock = std::chrono::steady_clock;

enum K { Passive, Aggressive, FokPreflightKill, Cancel, Replace, None, NK };
const char* kName[NK] = {"submit GTC (rest/cross)", "submit IOC/market", "submit FOK", "cancel", "replace", "none"};

template <class Book>
void run(const Workload& w, bool fold, int rep) {
  Book book(w.spec);
  std::vector<Event> out;
  out.reserve(4096);
  Seq ev = 1;
  ExecId ex = 1;
  auto apply = [&](std::size_t i) {
    const BookOp& op = w.book_ops[i];
    EventEmitter em(out, ev, ex, Envelope{i + 1, 0, 1, op.src, 0});
    switch (op.kind) {
      case OpKind::Submit: book.submit(op.id, op.src, op.side, op.px, op.qty, op.tif, op.residual, em); break;
      case OpKind::Cancel: book.cancel(op.id, em); break;
      case OpKind::Replace: book.replace(op.id, op.id2, op.px, op.qty, em); break;
      case OpKind::None: break;
    }
  };
  for (std::size_t i = 0; i < w.prefill; ++i) {
    apply(i);
    out.clear();
  }
  double ns[NK] = {};
  std::uint64_t n[NK] = {}, events[NK] = {};
  std::uint64_t sum = 0;
  auto t = Clock::now();
  const auto t0 = t;
  for (std::size_t i = w.prefill; i < w.book_ops.size(); ++i) {
    apply(i);
    const BookOp& op = w.book_ops[i];
    K k = op.kind == OpKind::Cancel ? Cancel : op.kind == OpKind::Replace ? Replace : op.kind == OpKind::None ? None
          : op.tif == TimeInForce::GTC ? Passive : op.tif == TimeInForce::FOK ? FokPreflightKill : Aggressive;
    events[k] += out.size();
    if (fold)
      for (const Event& e : out) sum = (sum ^ (e.order_id + static_cast<std::uint64_t>(e.qty))) * 0x100000001b3ull;
    out.clear();
    const auto t2 = Clock::now();
    ns[k] += static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t).count());
    ++n[k];
    t = t2;
  }
  const double total = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t - t0).count());
  std::printf("  rep %d fold=%d: %.1f ns/op overall (incl. 1 clock read/op)\n", rep, fold, total / static_cast<double>(w.book_ops.size() - w.prefill));
  for (int k = 0; k < NK; ++k)
    if (n[k])
      std::printf("    %-24s %6.1f%% of ops  %6.1f%% of time  %7.1f ns/op  %.2f events/op\n", kName[k],
                  100.0 * static_cast<double>(n[k]) / static_cast<double>(w.book_ops.size() - w.prefill), 100.0 * ns[k] / total,
                  ns[k] / static_cast<double>(n[k]), static_cast<double>(events[k]) / static_cast<double>(n[k]));
  if (sum == 42) std::puts("");
}

int main(int argc, char** argv) {
  const std::string name = argc > 1 ? argv[1] : "w1-10k";
  const std::string engine = argc > 2 ? argv[2] : "pool_dense";
  for (auto d : all_workloads())
    if (d.name == name) {
      if (argc > 3) d.depth = std::strtoull(argv[3], nullptr, 10);
      const Workload w = Generator(d, 1001).build();
      std::printf("depth %zu, capacity %u\n", d.depth, w.spec.max_resting_orders);
      std::printf("%s %s\n", name.c_str(), engine.c_str());
      for (int rep = 0; rep < 2; ++rep)
        for (bool fold : {true, false}) {
          if (engine == "pool_dense") run<book::PoolDenseBook>(w, fold, rep);
          else run<book::PoolHashedBook>(w, fold, rep);
        }
    }
}
