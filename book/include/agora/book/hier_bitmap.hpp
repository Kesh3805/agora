#pragma once
// HierBitmap: a hierarchical occupancy bitmap over [0, n).
//
// Level 0 holds one bit per index. Each higher level holds one bit per
// 64-bit word of the level below, set iff that word is nonzero. The top level
// is a single word. For n = 1,048,576 that is 16384 + 256 + 4 + 1 words
// (~130 KiB) and any search touches at most 2 words per level.
//
// Used by the dense price index: bit i set <=> price level (min_price + i)
// holds at least one order. Finding the best ask is find_first(); the best bid
// is find_last(); walking levels in priority order is next()/prev().

#include <bit>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace agora::book {

class HierBitmap {
 public:
  static constexpr std::size_t npos = ~std::size_t{0};

  explicit HierBitmap(std::size_t n) : n_(n) {
    std::size_t bits = n == 0 ? 1 : n;
    for (;;) {
      const std::size_t words = (bits + 63) / 64;
      levels_.emplace_back(words, 0);
      if (words == 1) break;
      bits = words;
    }
  }

  std::size_t size() const noexcept { return n_; }
  std::size_t memory_bytes() const noexcept {
    std::size_t b = 0;
    for (const auto& l : levels_) b += l.size() * sizeof(std::uint64_t);
    return b;
  }

  bool test(std::size_t i) const noexcept { return (levels_[0][i >> 6] >> (i & 63)) & 1u; }

  void set(std::size_t i) noexcept {
    for (auto& level : levels_) {
      std::uint64_t& w = level[i >> 6];
      const bool was_zero = w == 0;
      w |= std::uint64_t{1} << (i & 63);
      if (!was_zero) return;  // parent bit already set
      i >>= 6;
    }
  }

  void clear(std::size_t i) noexcept {
    for (auto& level : levels_) {
      std::uint64_t& w = level[i >> 6];
      w &= ~(std::uint64_t{1} << (i & 63));
      if (w != 0) return;  // word still nonzero: parent stays set
      i >>= 6;
    }
  }

  // Searches are not noexcept: Debug builds throw on a corrupt summary level.
  std::size_t find_first() const { return next(0); }
  std::size_t find_last() const { return n_ == 0 ? npos : prev(n_ - 1); }

  // Smallest set index >= i, or npos.
  std::size_t next(std::size_t i) const {
    if (i >= n_) return npos;
    std::size_t lvl = 0, pos = i;
    for (;;) {  // ascend until a word has a qualifying bit
      const auto& level = levels_[lvl];
      if ((pos >> 6) >= level.size()) return npos;
      const std::uint64_t w = level[pos >> 6] & (~std::uint64_t{0} << (pos & 63));
      if (w) {
        pos = (pos & ~std::size_t{63}) + static_cast<std::size_t>(std::countr_zero(w));
        break;
      }
      if (++lvl == levels_.size()) return npos;
      pos = (pos >> 6) + 1;
    }
    while (lvl > 0) {  // descend to the lowest set bit beneath
      --lvl;
      check_summary(levels_[lvl][pos]);
      pos = pos * 64 + static_cast<std::size_t>(std::countr_zero(levels_[lvl][pos]));
    }
    return pos;
  }

  // Largest set index <= i, or npos.
  std::size_t prev(std::size_t i) const {
    if (n_ == 0) return npos;
    if (i >= n_) i = n_ - 1;
    std::size_t lvl = 0, pos = i;
    for (;;) {
      const unsigned bit = static_cast<unsigned>(pos & 63);
      const std::uint64_t mask = bit == 63 ? ~std::uint64_t{0} : ((std::uint64_t{1} << (bit + 1)) - 1);
      const std::uint64_t w = levels_[lvl][pos >> 6] & mask;
      if (w) {
        pos = (pos & ~std::size_t{63}) + 63 - static_cast<std::size_t>(std::countl_zero(w));
        break;
      }
      if ((pos >> 6) == 0) return npos;
      if (++lvl == levels_.size()) return npos;
      pos = (pos >> 6) - 1;
    }
    while (lvl > 0) {
      --lvl;
      check_summary(levels_[lvl][pos]);
      pos = pos * 64 + 63 - static_cast<std::size_t>(std::countl_zero(levels_[lvl][pos]));
    }
    return pos;
  }

  // Full structural check (O(words)); for tests, not the hot path.
  std::string check() const {
    for (std::size_t l = 0; l + 1 < levels_.size(); ++l)
      for (std::size_t w = 0; w < levels_[l].size(); ++w) {
        const bool parent = (levels_[l + 1][w >> 6] >> (w & 63)) & 1u;
        if (parent != (levels_[l][w] != 0)) return "summary bit mismatch at level " + std::to_string(l + 1);
      }
    // No bits beyond n_ at level 0.
    if (n_ % 64 != 0 && (levels_[0].back() >> (n_ % 64)) != 0) return "bit set beyond size";
    return {};
  }

 private:
  // A set summary bit must point at a nonzero word. In Debug builds a
  // violation throws instead of silently indexing past the word (found by
  // mutation P6, which otherwise crashed the oracle with no diagnosis).
  static void check_summary([[maybe_unused]] std::uint64_t word) {
#ifndef NDEBUG
    if (word == 0) throw std::logic_error("HierBitmap: summary bit set over an empty word");
#endif
  }

  std::size_t n_;
  std::vector<std::vector<std::uint64_t>> levels_;
};

}  // namespace agora::book
