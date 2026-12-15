#pragma once
// Price-level indexes for one side of a PoolBook. Both expose the same
// interface so PoolBook<Levels> is written once (docs/adr/0008-pool-books.md):
//
//   static SpecError supports(const InstrumentSpec&)
//   Level* find(Price)                     nullptr if no orders at that price
//   Level& get_or_create(Price)            never allocates
//   void   remove(Price)                   level must be empty
//   std::optional<Price> best() const
//   template<F> void for_each_from_best(F) F(Price, const Level&) -> bool (continue?)
//
// Memory (S = sizeof(Level) = 24 bytes, B = band width in ticks, C = capacity):
//   DenseLevels : B * S  + bitmap ~B/8 bytes    (independent of occupancy)
//   SparseLevels: C * (S + 16) + C * 4 bytes    (independent of band width)
//   HashedLevels: C * (S + 4) + hash ~C * 32 + bitmap ~B/8 bytes

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

#include "agora/book/hier_bitmap.hpp"
#include "agora/book/order_pool.hpp"
#include "agora/core/fixed_hash_map.hpp"
#include "agora/core/instrument.hpp"

namespace agora::book {

struct Level {
  std::uint32_t head = kNil;  // oldest order (front of FIFO)
  std::uint32_t tail = kNil;  // newest order
  std::uint32_t count = 0;
  Qty total = 0;  // aggregate remaining quantity
};

// ---------------------------------------------------------------------------
// Dense: one Level per tick of the instrument's whole price band.
// ---------------------------------------------------------------------------
class DenseLevels {
 public:
  // 4,194,304 levels -> 96 MiB of Level per side. Wider bands are refused at
  // registration rather than rebased: rebasing would move live levels while
  // orders reference them, and refusing is explicit and simple to test.
  static constexpr std::uint64_t kMaxLevels = std::uint64_t{1} << 22;

  static SpecError supports(const InstrumentSpec& s) noexcept {
    // validate() already proved max - min fits in int64.
    const auto width = static_cast<std::uint64_t>(s.max_price - s.min_price) + 1u;
    return width <= kMaxLevels ? SpecError::None : SpecError::UnsupportedByBook;
  }

  DenseLevels(const InstrumentSpec& s, Side side)
      : min_(s.min_price),
        side_(side),
        levels_(static_cast<std::size_t>(s.max_price - s.min_price) + 1),
        occupied_(levels_.size()) {}

  std::size_t memory_bytes() const noexcept { return levels_.size() * sizeof(Level) + occupied_.memory_bytes(); }

  Level* find(Price p) noexcept {
    Level& l = levels_[offset(p)];
    return l.count ? &l : nullptr;
  }
  Level& get_or_create(Price p) noexcept {
    const std::size_t i = offset(p);
    if (levels_[i].count == 0) {
      levels_[i] = Level{};
      occupied_.set(i);
    }
    return levels_[i];
  }
  void remove(Price p) noexcept { occupied_.clear(offset(p)); }

  std::optional<Price> best() const {
    const std::size_t i = side_ == Side::Buy ? occupied_.find_last() : occupied_.find_first();
    if (i == HierBitmap::npos) return std::nullopt;
    return price_at(i);
  }

  template <class F>
  void for_each_from_best(F&& f) const {
    if (side_ == Side::Buy) {
      for (std::size_t i = occupied_.find_last(); i != HierBitmap::npos; i = i == 0 ? HierBitmap::npos : occupied_.prev(i - 1))
        if (!f(price_at(i), levels_[i])) return;
    } else {
      for (std::size_t i = occupied_.find_first(); i != HierBitmap::npos; i = occupied_.next(i + 1))
        if (!f(price_at(i), levels_[i])) return;
    }
  }

  const HierBitmap& bitmap() const noexcept { return occupied_; }

 private:
  std::size_t offset(Price p) const noexcept { return static_cast<std::size_t>(p - min_); }
  Price price_at(std::size_t i) const noexcept { return min_ + static_cast<Price>(i); }

  Price min_;
  Side side_;
  std::vector<Level> levels_;
  HierBitmap occupied_;
};

// ---------------------------------------------------------------------------
// Sparse: sorted vector of occupied prices, worst first, best at the back.
// Levels live in a fixed pool so references stay valid across inserts.
// ---------------------------------------------------------------------------
class SparseLevels {
 public:
  static SpecError supports(const InstrumentSpec&) noexcept { return SpecError::None; }

  SparseLevels(const InstrumentSpec& s, Side side) : side_(side), pool_(s.max_resting_orders) {
    sorted_.reserve(s.max_resting_orders);  // levels <= resting orders <= capacity
    free_.reserve(s.max_resting_orders);
    for (std::uint32_t i = s.max_resting_orders; i-- > 0;) free_.push_back(i);
  }

  std::size_t memory_bytes() const noexcept {
    return pool_.size() * sizeof(Level) + sorted_.capacity() * sizeof(Entry) + free_.capacity() * sizeof(std::uint32_t);
  }

  Level* find(Price p) noexcept {
    auto it = lower(p);
    return (it != sorted_.end() && it->price == p) ? &pool_[it->level] : nullptr;
  }

  Level& get_or_create(Price p) {
    auto it = lower(p);
    if (it != sorted_.end() && it->price == p) return pool_[it->level];
    if (free_.empty()) throw std::logic_error("SparseLevels: level pool exhausted (capacity invariant broken)");
    const std::uint32_t idx = free_.back();
    free_.pop_back();
    pool_[idx] = Level{};
    sorted_.insert(it, Entry{p, idx});  // capacity reserved: shifts, never reallocates
    return pool_[idx];
  }

  void remove(Price p) {
    auto it = lower(p);
    if (it == sorted_.end() || it->price != p) throw std::logic_error("SparseLevels::remove: no such level");
    free_.push_back(it->level);
    sorted_.erase(it);
  }

  std::optional<Price> best() const noexcept {
    if (sorted_.empty()) return std::nullopt;
    return sorted_.back().price;
  }

  template <class F>
  void for_each_from_best(F&& f) const {
    for (auto it = sorted_.rbegin(); it != sorted_.rend(); ++it)
      if (!f(it->price, pool_[it->level])) return;
  }

  std::size_t level_count() const noexcept { return sorted_.size(); }

 private:
  struct Entry {
    Price price;
    std::uint32_t level;
  };
  // "a sorts before b" == a is a WORSE price for this side.
  bool worse(Price a, Price b) const noexcept { return side_ == Side::Buy ? a < b : a > b; }
  std::vector<Entry>::iterator lower(Price p) {
    return std::lower_bound(sorted_.begin(), sorted_.end(), p,
                            [this](const Entry& e, Price v) { return worse(e.price, v); });
  }

  Side side_;
  std::vector<Level> pool_;
  std::vector<Entry> sorted_;
  std::vector<std::uint32_t> free_;
};

// ---------------------------------------------------------------------------
// Hashed: occupancy bitmap over the whole band (1 bit/tick) for best/next
// price, plus an open-addressing map price -> Level slot in a fixed pool.
// Combines Dense's O(log64 B) ordering with Sparse's capacity-bounded Level
// storage: a 4M-tick band costs ~0.5 MB of bitmap per side instead of 96 MiB
// of Levels, and no operation shifts memory.
// ---------------------------------------------------------------------------
class HashedLevels {
 public:
  // 2^28 ticks -> 32 MiB of bitmap per side; wider bands are refused.
  static constexpr std::uint64_t kMaxTicks = std::uint64_t{1} << 28;

  static SpecError supports(const InstrumentSpec& s) noexcept {
    const auto width = static_cast<std::uint64_t>(s.max_price - s.min_price) + 1u;
    return width <= kMaxTicks ? SpecError::None : SpecError::UnsupportedByBook;
  }

  HashedLevels(const InstrumentSpec& s, Side side)
      : min_(s.min_price),
        side_(side),
        occupied_(static_cast<std::size_t>(s.max_price - s.min_price) + 1),
        index_(s.max_resting_orders),
        pool_(s.max_resting_orders) {
    free_.reserve(s.max_resting_orders);
    for (std::uint32_t i = s.max_resting_orders; i-- > 0;) free_.push_back(i);
  }

  std::size_t memory_bytes() const noexcept {
    return occupied_.memory_bytes() + index_.memory_bytes() + pool_.size() * sizeof(Level) +
           free_.capacity() * sizeof(std::uint32_t);
  }

  Level* find(Price p) noexcept {
    const std::uint32_t* i = index_.find(offset(p));
    return i ? &pool_[*i] : nullptr;
  }
  const Level* find(Price p) const noexcept {
    const std::uint32_t* i = index_.find(offset(p));
    return i ? &pool_[*i] : nullptr;
  }

  Level& get_or_create(Price p) {
    const std::uint64_t off = offset(p);
    if (const std::uint32_t* i = index_.find(off)) return pool_[*i];
    if (free_.empty()) throw std::logic_error("HashedLevels: level pool exhausted (capacity invariant broken)");
    const std::uint32_t idx = free_.back();
    free_.pop_back();
    if (!index_.insert(off, idx)) throw std::logic_error("HashedLevels: index refused insert");
    pool_[idx] = Level{};
    occupied_.set(static_cast<std::size_t>(off));
    return pool_[idx];
  }

  void remove(Price p) {
    const std::uint64_t off = offset(p);
    const std::uint32_t* i = index_.find(off);
    if (!i) throw std::logic_error("HashedLevels::remove: no such level");
    free_.push_back(*i);
    index_.erase(off);
    occupied_.clear(static_cast<std::size_t>(off));
  }

  std::optional<Price> best() const {
    const std::size_t i = side_ == Side::Buy ? occupied_.find_last() : occupied_.find_first();
    if (i == HierBitmap::npos) return std::nullopt;
    return price_at(i);
  }

  template <class F>
  void for_each_from_best(F&& f) const {
    if (side_ == Side::Buy) {
      for (std::size_t i = occupied_.find_last(); i != HierBitmap::npos; i = i == 0 ? HierBitmap::npos : occupied_.prev(i - 1))
        if (!f(price_at(i), *find(price_at(i)))) return;
    } else {
      for (std::size_t i = occupied_.find_first(); i != HierBitmap::npos; i = occupied_.next(i + 1))
        if (!f(price_at(i), *find(price_at(i)))) return;
    }
  }

 private:
  std::uint64_t offset(Price p) const noexcept { return static_cast<std::uint64_t>(p - min_); }
  Price price_at(std::size_t i) const noexcept { return min_ + static_cast<Price>(i); }

  Price min_;
  Side side_;
  HierBitmap occupied_;
  FixedHashMap<std::uint64_t, std::uint32_t, Mix64> index_;
  std::vector<Level> pool_;
  std::vector<std::uint32_t> free_;
};

}  // namespace agora::book
