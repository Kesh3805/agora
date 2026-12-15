// Worst-case check for the id-map hash: live order ids forming an arithmetic
// progression (every s-th order survives). Reports mean successful-lookup
// probe count per stride, for the full mix and for Fibonacci hashing.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>
using u64 = std::uint64_t;
u64 mix(u64 z) { z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return z ^ (z >> 31); }
template <class H> double mean_probes(u64 s, std::size_t n, int bits, H home, u64& worst) {
  static std::vector<u64> t; const std::size_t size = std::size_t{1} << bits; t.assign(size, 0); u64 total = 0; worst = 0;
  for (u64 k = 1; k <= n; ++k) { const u64 id = k * s; std::size_t i = home(id); u64 p = 1; while (t[i]) { i = (i + 1) & (size - 1); ++p; } t[i] = id; total += p; worst = std::max(worst, p); }
  return double(total) / double(n);
}
int main() {
  for (auto [bits, n] : {std::pair<int, std::size_t>{12, 1648}, {15, 13524}, {15, 16384}}) {
    std::vector<std::pair<double, u64>> f, m, d1, d2; u64 wf = 0, wm = 0, w1 = 0, w2 = 0, w;
    const u64 S = 20000;
    for (u64 s = 1; s <= S; ++s) {
      f.push_back({mean_probes(s, n, bits, [&](u64 k) { return std::size_t((k * 0x9E3779B97F4A7C15ull) >> (64 - bits)); }, w), s}); wf = std::max(wf, w);
      m.push_back({mean_probes(s, n, bits, [&](u64 k) { return std::size_t(mix(k)) & ((std::size_t{1} << bits) - 1); }, w), s}); wm = std::max(wm, w);
      d1.push_back({mean_probes(s, n, bits, [&](u64 k) { k *= 0x9E3779B97F4A7C15ull; return std::size_t(k ^ (k >> 32)) & ((std::size_t{1} << bits) - 1); }, w), s}); w1 = std::max(w1, w);
      d2.push_back({mean_probes(s, n, bits, [&](u64 k) { k *= 0x9E3779B97F4A7C15ull; k ^= k >> 32; return std::size_t((k * 0xD6E8FEB86659FD93ull) >> (64 - bits)); }, w), s}); w2 = std::max(w2, w);
    }
    auto rep = [&](const char* name, auto v, u64 worst) { std::sort(v.begin(), v.end()); int over3 = 0, over10 = 0; for (auto& x : v) { over3 += x.first > 3; over10 += x.first > 10; }
      std::printf("  %-4s mean probes: median %.2f p99 %.2f max %.1f (stride %llu) | strides >3: %d, >10: %d of %llu | longest probe %llu\n", name, v[v.size() / 2].first, v[v.size() * 99 / 100].first, v.back().first, (unsigned long long)v.back().second, over3, over10, (unsigned long long)S, (unsigned long long)worst); };
    std::printf("table 2^%d, %zu live\n", bits, n); rep("mix", m, wm); rep("fib", f, wf); rep("fld1", d1, w1); rep("fld2", d2, w2);
  }
}
