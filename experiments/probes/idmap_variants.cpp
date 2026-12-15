// Replays the exact id-map traffic of a frozen workload (derived from the
// book's own events) through map variants that differ in one property each.
// Every variant must return the same answers (checksum). Variant order is
// shuffled each round; a null replay measures the loop itself.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "workload.hpp"
using namespace agora;
using namespace agora::bench;
using C = std::chrono::steady_clock;

enum class Op : std::uint8_t { FindMiss, Take, Erase, Insert };
struct T { Op op; std::uint32_t idx; OrderId id; };

struct Slot24 { OrderId key = 0; book::Handle val{}; bool used = false;
  bool full() const { return used; } void clear() { used = false; } void set(OrderId k, book::Handle v) { key = k; val = v; used = true; } };
struct Slot16 { OrderId key = 0; book::Handle val{book::kNil, 0};
  bool full() const { return val.index != book::kNil; } void clear() { val.index = book::kNil; } void set(OrderId k, book::Handle v) { key = k; val = v; } };
struct MixH { static std::size_t home(OrderId k, int, std::size_t mask) { return static_cast<std::size_t>(Mix64{}(k)) & mask; } };
struct Fib { static std::size_t home(OrderId k, int shift, std::size_t) { return static_cast<std::size_t>((k * 0x9E3779B97F4A7C15ull) >> shift); } };

// One multiply, then fold the high half into the low bits (nonlinear in k).
struct Fold1 { static std::size_t home(OrderId k, int, std::size_t mask) { k *= 0x9E3779B97F4A7C15ull; return static_cast<std::size_t>(k ^ (k >> 32)) & mask; } };
// Multiply, fold, multiply; top bits.
struct Fold2 { static std::size_t home(OrderId k, int shift, std::size_t) { k *= 0x9E3779B97F4A7C15ull; k ^= k >> 32; return static_cast<std::size_t>((k * 0xD6E8FEB86659FD93ull) >> shift); } };

template <class S, class H, bool EraseAt, std::size_t Room = 2>
struct Map {
  std::vector<S> s; std::size_t mask; int shift;
  explicit Map(std::size_t n) { std::size_t c = 16; int b = 4; while (c < Room * n) { c <<= 1; ++b; } s.resize(c); mask = c - 1; shift = 64 - b; }
  std::size_t home(OrderId k) const { return H::home(k, shift, mask); }
  std::size_t locate(OrderId k) const { std::size_t i = home(k); while (s[i].full()) { if (s[i].key == k) return i; i = (i + 1) & mask; } return ~std::size_t{0}; }
  void erase_at(std::size_t hole) {
    for (std::size_t j = hole;;) { j = (j + 1) & mask; if (!s[j].full()) break; const std::size_t h = home(s[j].key);
      if (hole <= j ? (hole < h && h <= j) : (hole < h || h <= j)) continue; s[hole] = s[j]; hole = j; }
    s[hole].clear();
  }
  std::uint64_t take(OrderId k) { std::size_t i = locate(k); const std::uint64_t r = s[i].val.index; if (!EraseAt) { asm volatile("" : : : "memory"); i = locate(k); } erase_at(i); return r; }
  void insert(OrderId k, book::Handle v) { std::size_t i = home(k); while (s[i].full()) i = (i + 1) & mask; s[i].set(k, v); }
};

struct Result { double ns; std::uint64_t sum; };
template <class M>
Result replay(const std::vector<T>& t, std::size_t start, std::size_t cap) {
  M m(cap); std::uint64_t sum = 0; C::time_point t0;
  for (std::size_t i = 0; i < t.size(); ++i) {
    if (i == start) t0 = C::now();
    switch (t[i].op) {
      case Op::FindMiss: sum += m.locate(t[i].id) == ~std::size_t{0}; break;
      case Op::Take: case Op::Erase: sum = sum * 31 + m.take(t[i].id); break;
      case Op::Insert: m.insert(t[i].id, book::Handle{t[i].idx, 1}); break;
    }
  }
  return {std::chrono::duration<double, std::nano>(C::now() - t0).count(), sum};
}
Result null_replay(const std::vector<T>& t, std::size_t start, std::size_t) {
  std::uint64_t sum = 0; const auto t0 = C::now();
  for (std::size_t i = start; i < t.size(); ++i) switch (t[i].op) { case Op::FindMiss: sum += 1; break; case Op::Take: case Op::Erase: sum = sum * 31 + t[i].id; break; case Op::Insert: sum ^= t[i].idx; break; }
  asm volatile("" : : "r"(sum) : "memory");
  return {std::chrono::duration<double, std::nano>(C::now() - t0).count(), 0};
}
template <class M> void probe_stats(const std::vector<T>& t, std::size_t cap, const char* name) {
  M m(cap); std::uint64_t probes = 0, n = 0, worst = 0;
  for (const T& x : t) {
    std::size_t i = m.home(x.id); std::uint64_t p = 1; while (m.s[i].full() && m.s[i].key != x.id) { i = (i + 1) & m.mask; ++p; }
    probes += p; ++n; worst = std::max(worst, p);
    if (x.op == Op::Insert) m.insert(x.id, {x.idx, 1}); else if (x.op != Op::FindMiss) m.take(x.id);
  }
  std::printf("    probes %-4s mean %.3f worst %llu (table %zu)\n", name, double(probes) / double(n), (unsigned long long)worst, m.s.size());
}

int main(int argc, char** argv) {
  for (int a = 1; a < argc; ++a) for (const auto& d : all_workloads()) if (d.name == argv[a]) {
    const Workload w = Generator(d, 1001).build();
    std::vector<T> t; std::size_t start = 0;
    { book::PoolDenseBook b(w.spec); std::vector<Event> out; Seq ev = 1; ExecId ex = 1; std::uint32_t idx = 0;
      for (std::size_t i = 0; i < w.book_ops.size(); ++i) {
        if (i == w.prefill) start = t.size();
        const BookOp& o = w.book_ops[i]; out.clear(); EventEmitter em(out, ev, ex, Envelope{i, 0, 1, o.src, 0});
        OrderId taker = 0;
        if (o.kind == OpKind::Submit) { t.push_back({Op::FindMiss, 0, o.id}); taker = o.id; b.submit(o.id, o.src, o.side, o.px, o.qty, o.tif, o.residual, em); }
        else if (o.kind == OpKind::Cancel) { t.push_back({Op::Take, 0, o.id}); b.cancel(o.id, em); }
        else if (o.kind == OpKind::Replace) { t.push_back({Op::Take, 0, o.id}); t.push_back({Op::FindMiss, 0, o.id2}); taker = o.id2; b.replace(o.id, o.id2, o.px, o.qty, em); }
        for (const Event& e : out) { if (e.type == EventType::OrderFilled && e.order_id != taker) t.push_back({Op::Erase, 0, e.order_id}); if (e.type == EventType::OrderRested) t.push_back({Op::Insert, idx++ % w.spec.max_resting_orders, e.order_id}); }
      } }
    using F = Result (*)(const std::vector<T>&, std::size_t, std::size_t);
    const std::vector<std::pair<const char*, F>> v = {
      {"null loop", null_replay}, {"current: 24B, mix, double locate", replay<Map<Slot24, MixH, false>>},
      {"A: erase_at only", replay<Map<Slot24, MixH, true>>}, {"B: 16B slots only", replay<Map<Slot16, MixH, false>>},
      {"C: fibonacci only", replay<Map<Slot24, Fib, false>>}, {"A+B", replay<Map<Slot16, MixH, true>>}, {"A+B+C", replay<Map<Slot16, Fib, true>>},
      {"D: fold1 only", replay<Map<Slot24, Fold1, false>>}, {"E: fold2 only", replay<Map<Slot24, Fold2, false>>},
      {"F: mix, table x2", replay<Map<Slot24, MixH, false, 4>>}, {"B+F: 16B, mix, table x2", replay<Map<Slot16, MixH, false, 4>>},
      {"B+D: 16B, fold1", replay<Map<Slot16, Fold1, false>>}};
    const int R = 21; std::vector<std::vector<double>> ns(v.size(), std::vector<double>(R)); std::uint64_t want = 0; Rng rng(7);
    const double ops = double(w.book_ops.size() - w.prefill);
    for (int r = 0; r < R; ++r) { std::vector<std::size_t> o(v.size()); for (std::size_t i = 0; i < o.size(); ++i) o[i] = i; for (std::size_t i = o.size() - 1; i > 0; --i) std::swap(o[i], o[rng.below(i + 1)]);
      for (std::size_t i : o) { const Result x = v[i].second(t, start, w.spec.max_resting_orders); ns[i][std::size_t(r)] = x.ns / ops; if (i) { if (!want) want = x.sum; if (x.sum != want) { std::printf("MISMATCH %s\n", v[i].first); return 1; } } } }
    std::printf("%s: %.2f map ops per book op\n", d.name.c_str(), double(t.size() - start) / ops);
    for (std::size_t i = 0; i < v.size(); ++i) { std::vector<double> q; int faster = 0; for (int r = 0; r < R; ++r) { q.push_back(ns[i][std::size_t(r)]); faster += ns[i][std::size_t(r)] < ns[1][std::size_t(r)]; } std::sort(q.begin(), q.end());
      std::printf("    %-34s median %6.1f  min %6.1f ns/book-op   faster than current %d/%d\n", v[i].first, q[R / 2], q[0], faster, R); }
    probe_stats<Map<Slot24, MixH, true>>(t, w.spec.max_resting_orders, "mix"); probe_stats<Map<Slot24, Fib, true>>(t, w.spec.max_resting_orders, "fib");
    probe_stats<Map<Slot24, Fold1, true>>(t, w.spec.max_resting_orders, "fld1"); probe_stats<Map<Slot24, Fold2, true>>(t, w.spec.max_resting_orders, "fld2"); probe_stats<Map<Slot24, MixH, true, 4>>(t, w.spec.max_resting_orders, "mx4");
  }
}
