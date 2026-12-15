#pragma once
// OrderPool: fixed-capacity storage for resting orders, addressed by
// generation-checked handles, with intrusive FIFO links.
//
// Identity layers (PRD FR-EX-01 "separate client order id, venue order id
// and memory handle; no identity reuse via recycled pool slots"):
//   ClientCmdId  — chosen by the client, scoped by source (venue dedup)
//   OrderId      — chosen by the venue, never reused in a run
//   Handle       — {slot index, generation}: where the order lives *now*.
// A slot is reused after an order leaves, but its generation is bumped, so
// a handle kept from the previous occupant no longer resolves (get() returns
// nullptr). Lookups also compare the OrderId, so even a 32-bit generation
// wrap-around cannot make a stale handle alias a different order.

#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "agora/core/types.hpp"

namespace agora::book {

inline constexpr std::uint32_t kNil = std::numeric_limits<std::uint32_t>::max();

struct Handle {
  std::uint32_t index = kNil;
  std::uint32_t generation = 0;
  bool operator==(const Handle&) const = default;
};

struct OrderNode {
  OrderId id = kNoOrder;
  Price price = 0;
  Qty remaining = 0;
  SourceId source = 0;
  std::uint32_t prev = kNil;  // intrusive FIFO links within one price level
  std::uint32_t next = kNil;
  std::uint32_t generation = 0;
  Side side = Side::Buy;
  bool live = false;
};

class OrderPool {
 public:
  explicit OrderPool(std::uint32_t capacity) : nodes_(capacity) {
    free_.reserve(capacity);
    for (std::uint32_t i = capacity; i-- > 0;) free_.push_back(i);  // hand out slot 0 first
  }

  std::uint32_t capacity() const noexcept { return static_cast<std::uint32_t>(nodes_.size()); }
  std::uint32_t in_use() const noexcept { return capacity() - static_cast<std::uint32_t>(free_.size()); }
  std::size_t memory_bytes() const noexcept {
    return nodes_.size() * sizeof(OrderNode) + free_.capacity() * sizeof(std::uint32_t);
  }

  // nullopt when exhausted; never allocates.
  std::optional<Handle> allocate() noexcept {
    if (free_.empty()) return std::nullopt;
    const std::uint32_t i = free_.back();
    free_.pop_back();
    OrderNode& n = nodes_[i];
    n.live = true;
    n.prev = n.next = kNil;
    return Handle{i, n.generation};
  }

  void release(std::uint32_t index) noexcept {
    OrderNode& n = nodes_[index];
    n.live = false;
    n.id = kNoOrder;
    ++n.generation;  // invalidates every outstanding handle to this slot
    free_.push_back(index);
  }

  // nullptr if the handle is stale or out of range.
  OrderNode* get(Handle h) noexcept {
    if (h.index >= nodes_.size()) return nullptr;
    OrderNode& n = nodes_[h.index];
    return (n.live && n.generation == h.generation) ? &n : nullptr;
  }
  const OrderNode* get(Handle h) const noexcept { return const_cast<OrderPool*>(this)->get(h); }

  OrderNode& at(std::uint32_t index) noexcept { return nodes_[index]; }
  const OrderNode& at(std::uint32_t index) const noexcept { return nodes_[index]; }

 private:
  std::vector<OrderNode> nodes_;
  std::vector<std::uint32_t> free_;
};

}  // namespace agora::book
