#pragma once
// Order id -> position of the order in an array. Open addressing with linear
// probing, at most half full. A slot holds 32 bits of the hash and the
// position; the id itself is compared by the caller's `id_of`. ADR-0012.

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "agora/core/types.hpp"

namespace agora::feed {

class OrderIndex {
 public:
  static constexpr std::uint32_t kNone = 0xFFFF'FFFF;  // also marks a free slot

  std::size_t size() const noexcept { return size_; }

  // id_of(position) -> OrderId, for positions that were inserted.
  template <class IdOf>
  std::uint32_t find(OrderId id, IdOf&& id_of) const noexcept {
    const std::uint32_t h = hash(id);
    for (std::size_t i = home(h); slots_[i].at != kNone; i = (i + 1) & mask_)
      if (slots_[i].hash == h && id_of(slots_[i].at) == id) return slots_[i].at;
    return kNone;
  }

  // For prefetching: fetches the slot, and later guesses the position without
  // looking at the order. The guess may be wrong or kNone.
  void prefetch(OrderId id) const noexcept { __builtin_prefetch(&slots_[home(hash(id))]); }
  std::uint32_t guess(OrderId id) const noexcept {
    return find(id, [id](std::uint32_t) { return id; });
  }

  // Pre: `id` is absent.
  void insert(OrderId id, std::uint32_t at) {
    if ((size_ + 1) * 2 > slots_.size()) grow();
    place({hash(id), at});
    ++size_;
  }

  // Pre: `id` was inserted with `at`.
  void erase(OrderId id, std::uint32_t at) noexcept {
    std::size_t hole = home(hash(id));
    while (slots_[hole].at != at) hole = (hole + 1) & mask_;
    // Move back every later entry of the run that may stand in the hole.
    for (std::size_t i = (hole + 1) & mask_; slots_[i].at != kNone; i = (i + 1) & mask_) {
      const std::size_t from_home = (i - home(slots_[i].hash)) & mask_;
      if (from_home < ((i - hole) & mask_)) continue;
      slots_[hole] = slots_[i];
      hole = i;
    }
    slots_[hole].at = kNone;
    --size_;
  }

 private:
  struct Slot {
    std::uint32_t hash = 0;
    std::uint32_t at = kNone;
  };
  static std::uint32_t hash(OrderId id) noexcept { return static_cast<std::uint32_t>(id * 0x9E37'79B9'7F4A'7C15ull >> 32); }
  std::size_t home(std::uint32_t h) const noexcept { return h >> shift_; }

  void place(Slot s) noexcept {
    std::size_t i = home(s.hash);
    while (slots_[i].at != kNone) i = (i + 1) & mask_;
    slots_[i] = s;
  }
  void grow() {
    std::vector<Slot> old(slots_.size() * 2);
    std::swap(old, slots_);
    mask_ = slots_.size() - 1;
    --shift_;
    for (const Slot& s : old)
      if (s.at != kNone) place(s);
  }

  std::vector<Slot> slots_ = std::vector<Slot>(16);  // a power of two: 2^(32 - shift_)
  std::size_t mask_ = 15, size_ = 0;
  unsigned shift_ = 28;
};

}  // namespace agora::feed
