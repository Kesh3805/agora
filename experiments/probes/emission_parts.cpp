// Fixed per-op costs in isolation. Each loop does N iterations between one timer pair.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>
#include "agora/book/order_pool.hpp"
#include "agora/core/emitter.hpp"
#include "agora/core/fixed_hash_map.hpp"
#include "agora/core/rng.hpp"
using namespace agora;
using C = std::chrono::steady_clock;
// Forces all pending writes to memory to be treated as observed.
inline void barrier(void* p) { asm volatile("" : : "g"(p) : "memory"); }
template <class F> double per(std::size_t n, F f) {
  double best = 1e18, all[7];
  for (double& a : all) { auto t = C::now(); for (std::size_t i = 0; i < n; ++i) f(i); a = std::chrono::duration<double, std::nano>(C::now() - t).count() / double(n); best = std::min(best, a); }
  std::sort(all, all + 7); std::printf("   median %6.1f ns  min %6.1f ns\n", all[3], best); return all[3];
}
int main() {
  const std::size_t N = 2'000'000;
  std::uint64_t sink = 0;
  std::printf("clock read:\n"); per(N, [&](std::size_t) { sink += std::uint64_t(C::now().time_since_epoch().count()); });
  std::vector<Event> out; out.reserve(4096); Seq ev = 1; ExecId ex = 1;
  std::printf("emit 1 canceled event + clear (current emitter):\n");
  per(N, [&](std::size_t i) { EventEmitter em(out, ev, ex, Envelope{i, 0, 1, 1, 0}); em.canceled(i, Side::Buy, 100, 5, CancelReason::UserRequested); barrier(out.data()); out.clear(); });
  std::printf("same event written in place:\n");
  per(N, [&](std::size_t i) { Event& e = out.emplace_back(); e.event_seq = ev++; e.ingress_seq = i; e.instrument = 1; e.source = 1; e.type = EventType::OrderCanceled; e.order_id = i; e.side = Side::Buy; e.price = 100; e.qty = 5; e.reason = 1; barrier(out.data()); out.clear(); });
  std::printf("current emitter + checksum-style read of the event:\n");
  per(N, [&](std::size_t i) { EventEmitter em(out, ev, ex, Envelope{i, 0, 1, 1, 0}); em.canceled(i, Side::Buy, 100, 5, CancelReason::UserRequested); barrier(out.data()); for (const Event& e : out) sink = (sink ^ (e.order_id + std::uint64_t(e.price) + std::uint64_t(e.qty) + e.reason)) * 0x100000001b3ull; out.clear(); });
  for (std::size_t cap : {1649u, 13524u, 126024u}) {
    FixedHashMap<OrderId, book::Handle, Mix64> m(cap); Rng r(1); std::vector<OrderId> live; OrderId next = 1;
    const std::size_t n = cap * 3 / 4; for (std::size_t i = 0; i < n; ++i) { live.push_back(next); m.insert(next++, {}); }
    std::vector<std::uint32_t> pick(1 << 16); for (auto& p : pick) p = std::uint32_t(r.below(n));
    std::printf("id map find+erase(random)+insert, cap %zu:\n", cap);
    per(N, [&](std::size_t i) { OrderId& v = live[pick[i & 65535]]; sink += m.find(v)->index; m.erase(v); v = next++; m.insert(v, {}); });
  }
  if (sink == 42) std::puts("");
}
