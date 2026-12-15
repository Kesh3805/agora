#pragma once
// FixedHashMap: open-addressing hash map with a capacity fixed at
// construction. No allocation after the constructor (PRD §9: "hot-path
// allocation after init: zero").
//
// - Linear probing; table size = next power of two >= Room * max_entries, so
//   the load factor never exceeds 1/Room. A larger Room means fewer
//   collisions but a larger table; with 100k entries the larger table was
//   slower end to end (docs/measurement/perf3-id-map.md).
// - Empty: void stores a `used` flag per slot. A policy type instead reserves
//   one V as the empty marker (static V marker(); static bool is(const V&)),
//   which removes the flag and its padding; insert() refuses that value.
// - insert() refuses (returns false) when size() == max_entries: the caller
//   must turn that into an explicit, reported outcome.
// - erase() uses backward-shift deletion (no tombstones), so long runs of
//   inserts and erases never degrade lookups.
//
// Not thread-safe. Keys need operator==; Hash must be a good 64-bit mixer.
// Do NOT use a single multiply (Fibonacci hashing): it is faster on
// sequential keys but degrades to O(n) probes when surviving keys form an
// unlucky stride. tests/unit/test_book_structures.cpp guards against it.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace agora {

namespace detail {
template <class K, class V, class Empty>
struct HashSlot {
  K key{};
  V val = Empty::marker();
  bool used() const noexcept { return !Empty::is(val); }
  void fill(const K& k, const V& v) noexcept { key = k; val = v; }
  void reset() noexcept { val = Empty::marker(); }
  static bool storable(const V& v) noexcept { return !Empty::is(v); }
};
template <class K, class V>
struct HashSlot<K, V, void> {
  K key{};
  V val{};
  bool flag = false;
  bool used() const noexcept { return flag; }
  void fill(const K& k, const V& v) noexcept { key = k; val = v; flag = true; }
  void reset() noexcept { flag = false; }
  static bool storable(const V&) noexcept { return true; }
};
}  // namespace detail

template <class K, class V, class Hash, class Empty = void, std::size_t Room = 2>
class FixedHashMap {
  static_assert(Room >= 2, "probe loops rely on free slots");

 public:
  explicit FixedHashMap(std::size_t max_entries) : max_(max_entries) {
    std::size_t cap = 16;
    while (cap < max_entries * Room) cap <<= 1;
    slots_.resize(cap);
    mask_ = cap - 1;
  }

  std::size_t size() const noexcept { return size_; }
  std::size_t max_size() const noexcept { return max_; }
  std::size_t table_size() const noexcept { return slots_.size(); }
  std::size_t memory_bytes() const noexcept { return slots_.size() * sizeof(Slot); }

  V* find(const K& k) noexcept {
    const std::size_t i = locate(k);
    return i == kNotFound ? nullptr : &slots_[i].val;
  }
  const V* find(const K& k) const noexcept {
    const std::size_t i = locate(k);
    return i == kNotFound ? nullptr : &slots_[i].val;
  }

  // False if the key exists, the map is full, or v is the Empty marker;
  // nothing changes in that case.
  bool insert(const K& k, const V& v) noexcept {
    if (size_ >= max_ || !Slot::storable(v)) return false;
    std::size_t i = home(k);
    while (slots_[i].used()) {
      if (slots_[i].key == k) return false;
      i = (i + 1) & mask_;
    }
    slots_[i].fill(k, v);
    ++size_;
    return true;
  }

  bool erase(const K& k) noexcept {
    std::size_t hole = locate(k);
    if (hole == kNotFound) return false;
    // Backward-shift: walk the cluster after the hole; move back any entry
    // whose home slot is not cyclically in (hole, j], so every remaining key
    // stays reachable from its home without tombstones.
    std::size_t j = hole;
    for (;;) {
      j = (j + 1) & mask_;
      if (!slots_[j].used()) break;
      const std::size_t h = home(slots_[j].key);
      const bool stays = hole <= j ? (hole < h && h <= j) : (hole < h || h <= j);
      if (stays) continue;
      slots_[hole] = slots_[j];
      hole = j;
    }
    slots_[hole].reset();
    --size_;
    return true;
  }

  template <class F>
  void for_each(F&& f) const {
    for (const Slot& s : slots_)
      if (s.used()) f(s.key, s.val);
  }

  // Diagnostic, O(n): slots examined to find the worst-placed present key.
  std::size_t longest_probe() const noexcept {
    std::size_t worst = 0;
    for (std::size_t i = 0; i < slots_.size(); ++i)
      if (slots_[i].used()) {
        const std::size_t d = ((i - home(slots_[i].key)) & mask_) + 1;
        if (d > worst) worst = d;
      }
    return worst;
  }

 private:
  static constexpr std::size_t kNotFound = ~std::size_t{0};
  using Slot = detail::HashSlot<K, V, Empty>;
  std::size_t home(const K& k) const noexcept { return static_cast<std::size_t>(Hash{}(k)) & mask_; }
  std::size_t locate(const K& k) const noexcept {
    std::size_t i = home(k);
    while (slots_[i].used()) {
      if (slots_[i].key == k) return i;
      i = (i + 1) & mask_;
    }
    return kNotFound;
  }

  std::vector<Slot> slots_;
  std::size_t mask_ = 0;
  std::size_t size_ = 0;
  std::size_t max_;
};

// SplitMix64 finalizer: a strong, cheap 64-bit mixer for integer keys.
struct Mix64 {
  constexpr std::uint64_t operator()(std::uint64_t z) const noexcept {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
};

}  // namespace agora
