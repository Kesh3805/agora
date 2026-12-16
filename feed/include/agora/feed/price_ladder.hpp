#pragma once
// A sorted map from a key to a 32-bit value, in blocks of at most 128 keys.
// The best price of a book side is made the largest key, so that changes near
// it move little. ADR-0012.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace agora::feed {

class PriceLadder {
 public:
  using Key = std::int64_t;
  static constexpr std::uint32_t kNone = 0xFFFF'FFFF;
  static constexpr std::size_t kBlock = 128;

  struct Place {
    std::size_t block = 0;  // position in the directory
    std::size_t at = 0;     // in the block
    std::uint32_t value = kNone;
  };

  // Where `key` is, or with value kNone where it belongs.
  Place find(Key key) const noexcept {
    if (order_.empty()) return {};
    const std::size_t b = block_of(key);
    const Block& k = blocks_[order_[b]];
    const std::size_t i = lower(k.keys, k.n, key);
    return {b, i, i < k.n && k.keys[i] == key ? k.values[i] : kNone};
  }

  // Fetches the parts of the block that a search for `key` reads first.
  void prefetch(Key key) const noexcept {
    if (order_.size() <= 8) return;  // 12 KB: in cache anyway
    const Block& k = blocks_[order_[block_of(key)]];
    __builtin_prefetch(&k.n);
    for (const std::size_t i : {std::size_t{31}, std::size_t{47}, std::size_t{63}, std::size_t{95}}) __builtin_prefetch(&k.keys[i]);
  }

  // Pre: `p` is what find(key) just returned, with value kNone.
  void insert(Place p, Key key, std::uint32_t value) {
    if (order_.empty()) add_block(0, key);
    else if (blocks_[order_[p.block]].n == kBlock) {
      split(p.block);
      if (key >= starts_[p.block + 1]) {
        ++p.block;
        p.at -= kBlock / 2;
      }
    }
    // Only the first block takes keys below its start. Splitting it must keep the directory sorted.
    if (key < starts_[p.block]) starts_[p.block] = key;
    Block& k = blocks_[order_[p.block]];
    std::move_backward(k.keys + p.at, k.keys + k.n, k.keys + k.n + 1);
    std::move_backward(k.values + p.at, k.values + k.n, k.values + k.n + 1);
    k.keys[p.at] = key;
    k.values[p.at] = value;
    ++k.n;
  }

  // Pre: `p` is what find() just returned, with a value.
  void erase(Place p) {
    Block& k = blocks_[order_[p.block]];
    std::move(k.keys + p.at + 1, k.keys + k.n, k.keys + p.at);
    std::move(k.values + p.at + 1, k.values + k.n, k.values + p.at);
    if (--k.n > 0) return;
    free_.push_back(order_[p.block]);
    order_.erase(order_.begin() + static_cast<std::ptrdiff_t>(p.block));
    starts_.erase(starts_.begin() + static_cast<std::ptrdiff_t>(p.block));
  }

  // f(value), largest key first.
  template <class F>
  void for_each_from_best(F&& f) const {
    for (std::size_t b = order_.size(); b-- > 0;) {
      const Block& k = blocks_[order_[b]];
      for (std::size_t i = k.n; i-- > 0;) f(k.values[i]);
    }
  }

 private:
  struct Block {
    std::uint32_t n = 0;
    std::uint32_t values[kBlock];
    Key keys[kBlock];
  };

  // Number of keys below `key`; no branch depends on the data.
  static std::size_t lower(const Key* keys, std::size_t n, Key key) noexcept {
    std::size_t at = 0;
    while (n > 0) {
      const std::size_t half = (n + 1) / 2;
      at += keys[at + half - 1] < key ? half : 0;
      n -= half;
    }
    return at;
  }
  static std::size_t below_or_at(const Key* starts, std::size_t n, Key key) noexcept {
    const std::size_t i = lower(starts, n, key);
    if (i < n && starts[i] == key) return i;
    return i > 0 ? i - 1 : 0;
  }

  // The last block that starts at or below the key; the first one takes all smaller keys. Pre: not empty.
  std::size_t block_of(Key key) const noexcept {
    return key >= starts_.back() ? order_.size() - 1 : below_or_at(starts_.data(), starts_.size(), key);
  }

  void add_block(std::size_t position, Key start) {
    std::uint32_t id;
    if (free_.empty()) {
      id = static_cast<std::uint32_t>(blocks_.size());
      blocks_.emplace_back();
    } else {
      id = free_.back();
      free_.pop_back();
    }
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(position), id);
    starts_.insert(starts_.begin() + static_cast<std::ptrdiff_t>(position), start);
  }
  void split(std::size_t position) {
    add_block(position + 1, blocks_[order_[position]].keys[kBlock / 2]);
    Block& left = blocks_[order_[position]];
    Block& right = blocks_[order_[position + 1]];
    std::copy(left.keys + kBlock / 2, left.keys + kBlock, right.keys);
    std::copy(left.values + kBlock / 2, left.values + kBlock, right.values);
    left.n = right.n = kBlock / 2;
  }

  std::vector<Block> blocks_;
  std::vector<std::uint32_t> free_;
  // The directory. All keys of block i are >= starts_[i] and < starts_[i + 1].
  std::vector<std::uint32_t> order_;
  std::vector<Key> starts_;
};

}  // namespace agora::feed
