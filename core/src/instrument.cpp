#include "agora/core/instrument.hpp"

#include "agora/core/checked.hpp"

namespace agora {

std::string_view to_string(SpecError e) noexcept {
  switch (e) {
    case SpecError::None: return "None";
    case SpecError::BadPriceBounds: return "BadPriceBounds";
    case SpecError::BadMaxQty: return "BadMaxQty";
    case SpecError::BadTickValue: return "BadTickValue";
    case SpecError::BadLotSize: return "BadLotSize";
    case SpecError::BadCollar: return "BadCollar";
    case SpecError::BadCapacity: return "BadCapacity";
    case SpecError::BadSession: return "BadSession";
    case SpecError::NotionalOverflow: return "NotionalOverflow";
    case SpecError::AggregateOverflow: return "AggregateOverflow";
    case SpecError::DuplicateInstrument: return "DuplicateInstrument";
    case SpecError::UnsupportedByBook: return "UnsupportedByBook";
  }
  return "?SpecError";
}

SpecError validate(const InstrumentSpec& s) noexcept {
  if (s.min_price > s.max_price) return SpecError::BadPriceBounds;
  if (s.max_order_qty < 1) return SpecError::BadMaxQty;
  if (s.tick_value_nanos < 1) return SpecError::BadTickValue;
  if (s.lot_size < 1) return SpecError::BadLotSize;
  if (s.market_collar_ticks < 0) return SpecError::BadCollar;
  if (s.max_resting_orders < 1) return SpecError::BadCapacity;
  if (!is_valid(s.initial_session)) return SpecError::BadSession;

  // Worst-case per-order notional in tick-lots must fit (both price extremes).
  std::int64_t tmp = 0;
  if (!checked::mul(s.min_price, s.max_order_qty, tmp)) return SpecError::NotionalOverflow;
  if (!checked::mul(s.max_price, s.max_order_qty, tmp)) return SpecError::NotionalOverflow;
  // Worst-case aggregate resting quantity on one side must fit.
  if (!checked::mul(static_cast<std::int64_t>(s.max_resting_orders), s.max_order_qty, tmp))
    return SpecError::AggregateOverflow;
  // Spread arithmetic (max - min) must fit so price distances are representable.
  if (!checked::sub(s.max_price, s.min_price, tmp)) return SpecError::BadPriceBounds;
  return SpecError::None;
}

InstrumentSpec make_test_instrument(InstrumentId id, std::uint32_t capacity) {
  InstrumentSpec s;
  s.id = id;
  s.symbol = "SYN" + std::to_string(id);
  s.min_price = 1;
  s.max_price = 1'000'000;
  s.max_order_qty = 1'000'000;
  s.tick_value_nanos = 10'000'000;  // 0.01 currency units per tick (metadata only in V1)
  s.lot_size = 1;
  s.market_collar_ticks = 50;
  s.max_resting_orders = capacity;
  s.initial_session = SessionState::Continuous;
  return s;
}

}  // namespace agora
