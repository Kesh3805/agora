#pragma once
// Canonical book snapshot: the semantic state every book variant must agree
// on. Contains no pointers, handles, capacities or timing — only what a
// participant could, in principle, observe about priority and quantity.

#include <cstdint>
#include <string>
#include <vector>

#include "agora/core/types.hpp"

namespace agora {

struct SnapshotOrder {
  OrderId id{};
  SourceId source{};
  Qty qty{};
  bool operator==(const SnapshotOrder&) const = default;
};

struct SnapshotLevel {
  Price price{};
  Qty total_qty{};
  std::vector<SnapshotOrder> orders;  // FIFO priority order, front first
  bool operator==(const SnapshotLevel&) const = default;
};

struct BookSnapshot {
  std::vector<SnapshotLevel> bids;  // best (highest) first
  std::vector<SnapshotLevel> asks;  // best (lowest) first
  bool operator==(const BookSnapshot&) const = default;

  std::size_t order_count() const noexcept {
    std::size_t n = 0;
    for (const auto& l : bids) n += l.orders.size();
    for (const auto& l : asks) n += l.orders.size();
    return n;
  }
};

// Multi-line depth ladder for traces and the owner guide.
std::string format_ladder(const BookSnapshot& s);

}  // namespace agora
