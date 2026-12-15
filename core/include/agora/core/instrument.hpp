#pragma once
// Instrument specification and registration-time validation.
//
// Key idea (ADR-0002): we prove at *registration* that the worst-case
// products and sums the book can form fit in int64. After that, per-order
// arithmetic cannot overflow, and the checked operations on the hot path act
// as defence in depth rather than as the primary guard.

#include <cstdint>
#include <string>
#include <string_view>

#include "agora/core/types.hpp"

namespace agora {

struct InstrumentSpec {
  InstrumentId id{};
  std::string symbol;
  Price min_price{};               // inclusive, ticks (may be negative)
  Price max_price{};               // inclusive, ticks
  Qty max_order_qty{};             // lots, >= 1
  std::int64_t tick_value_nanos{}; // currency value of one tick for one lot unit, scaled 1e-9; metadata in V1
  std::int64_t lot_size{};         // instrument units per lot; metadata in V1
  Price market_collar_ticks{};     // market-order protection distance from opposite best, >= 0
  std::uint32_t max_resting_orders{};  // book capacity, >= 1
  SessionState initial_session{SessionState::Continuous};
};

enum class SpecError : std::uint8_t {
  None = 0,
  BadPriceBounds,
  BadMaxQty,
  BadTickValue,
  BadLotSize,
  BadCollar,
  BadCapacity,
  BadSession,
  NotionalOverflow,   // |price| * max_order_qty does not fit int64
  AggregateOverflow,  // max_resting_orders * max_order_qty does not fit int64
  DuplicateInstrument,
  UnsupportedByBook,  // valid spec, but the selected book variant cannot hold it (e.g. dense band too wide)
};

std::string_view to_string(SpecError e) noexcept;

// Returns SpecError::None if the spec is internally consistent.
SpecError validate(const InstrumentSpec& spec) noexcept;

// A permissive, internally-consistent spec used by tests, tools and benchmarks.
InstrumentSpec make_test_instrument(InstrumentId id, std::uint32_t capacity = 1u << 16);

}  // namespace agora
