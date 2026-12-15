#pragma once
// ExchangeState: the complete semantic state of an Exchange as plain data.
//
// Invariant that makes it worth having: two exchanges with equal
// ExchangeStates answer every future command sequence with identical events.
// Anything that cannot affect an event (pool slots, generations, hash layout,
// ring phase, source registration order) is left out, so states taken from
// different book variants are comparable. See
// docs/design/m3-journal-replay-draft.md §1. No I/O and no byte encoding here.
//
// The checks below treat a state as untrusted input: it may come from a file.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

#include "agora/core/command.hpp"
#include "agora/core/instrument.hpp"
#include "agora/core/types.hpp"

namespace agora {

// Idempotency contract: docs/domain/command-event-contract.md §3 (Exact) and
// §3a (Sequenced); rationale in docs/adr/0009-sequenced-idempotency.md.
enum class IdempotencyMode : std::uint8_t {
  Exact = 1,      // remember every (source, client_cmd_id); any order; lifetime limit dedup_capacity
  Sequenced = 2,  // ids increase per source; retries acknowledged within retry_window; no lifetime limit
};

struct ExchangeConfig {
  IdempotencyMode idempotency = IdempotencyMode::Exact;
  // Exact: maximum distinct (source, client_cmd_id) keys remembered.
  // Storage is reserved up front (no allocation per command); must be < 2^32.
  std::size_t dedup_capacity = std::size_t{1} << 16;
  // Sequenced: distinct sources remembered, and recorded commands kept per
  // source for retry acknowledgement. max_sources * retry_window < 2^32.
  std::size_t max_sources = 256;
  std::size_t retry_window = 256;
  // First venue order id; tests set it near the maximum to exercise exhaustion.
  OrderId first_order_id = 1;

  bool operator==(const ExchangeConfig&) const = default;
};

// Nullptr if the configuration is usable, else the reason it is not.
constexpr const char* config_problem(const ExchangeConfig& c) noexcept {
  constexpr std::size_t kU32 = std::numeric_limits<std::uint32_t>::max();
  // Id 0 means "no order": an order with id 0 could never be canceled.
  if (c.first_order_id == kNoOrder) return "ExchangeConfig::first_order_id must not be 0 (kNoOrder)";
  if (c.idempotency == IdempotencyMode::Exact) {
    if (c.dedup_capacity == 0 || c.dedup_capacity >= kU32)
      return "ExchangeConfig::dedup_capacity must be in [1, 2^32 - 1)";
  } else if (c.idempotency == IdempotencyMode::Sequenced) {
    if (c.max_sources == 0 || c.retry_window == 0 || c.max_sources >= kU32 || c.retry_window >= kU32 ||
        c.max_sources * c.retry_window >= kU32)
      return "ExchangeConfig: need max_sources, retry_window >= 1 and product < 2^32";
  } else {
    return "ExchangeConfig::idempotency is not a valid mode";
  }
  return nullptr;
}

// One resting order.
struct OrderRow {
  Side side{};
  Price price{};
  OrderId id{};
  SourceId source{};
  Qty qty{};  // remaining
  bool operator==(const OrderRow&) const = default;
};

struct InstrumentState {
  InstrumentSpec spec;
  SessionState session{};
  std::vector<OrderRow> orders;  // bids then asks, best price first, FIFO within a price

  // InstrumentSpec has no operator==, so this one cannot be defaulted. The
  // structured bindings stop compiling when a field is added to the spec,
  // which is the point: a forgotten field would make unequal states "equal".
  friend bool operator==(const InstrumentState& x, const InstrumentState& y) {
    const auto& [id, symbol, min_px, max_px, max_qty, tick, lot, collar, capacity, initial] = x.spec;
    const InstrumentSpec& o = y.spec;
    return id == o.id && symbol == o.symbol && min_px == o.min_price && max_px == o.max_price &&
           max_qty == o.max_order_qty && tick == o.tick_value_nanos && lot == o.lot_size &&
           collar == o.market_collar_ticks && capacity == o.max_resting_orders && initial == o.initial_session &&
           x.session == y.session && x.orders == y.orders;
  }
};

// One remembered command. The payload enums keep their raw bytes and may be
// invalid: malformed commands are remembered too, and a retry must compare
// equal to what was really sent.
struct IdempotencyRow {
  SourceId source{};
  ClientCmdId client_cmd_id{};
  Seq ingress_seq{};  // of the original command
  InstrumentId instrument{};
  CommandType type{};
  Side side{};
  OrderType order_type{};
  TimeInForce tif{};
  Price price{};
  Qty qty{};
  OrderId order_id{};
  SessionState session{};
  bool operator==(const IdempotencyRow&) const = default;
};

struct ExchangeState {
  ExchangeConfig config;
  std::vector<InstrumentState> instruments;  // ascending id
  // Next value each counter will hand out.
  Seq next_ingress_seq{1};
  Seq next_event_seq{1};
  ExecId next_exec_id{1};
  OrderId next_order_id{1};
  // Exact: ascending ingress. Sequenced: ascending source, then oldest to
  // newest. A source's high-water mark is its newest row, so it is not stored.
  std::vector<IdempotencyRow> idempotency;

  bool operator==(const ExchangeState&) const = default;
};

enum class RestoreError : std::uint8_t {
  None = 0,
  NotFresh,                 // the exchange already has instruments or processed commands
  InvalidConfig,            // the state's own config is unusable
  ConfigMismatch,           // valid, but not this exchange's config
  InvalidCounter,           // a next-id counter is 0
  OrderIdCounterTooLow,     // next_order_id < first_order_id
  InstrumentOrder,          // instrument ids not strictly ascending (includes duplicates)
  InvalidInstrument,        // validate(spec) failed
  UnsupportedInstrument,    // this book variant cannot hold the instrument
  InvalidSession,
  ClosedWithOrders,         // closing a session expires every order
  TooManyOrders,            // more than max_resting_orders
  InvalidSide,
  PriceOutOfBand,
  QtyOutOfRange,
  OrderIdOutOfRange,        // outside [first_order_id, next_order_id)
  OrderRowOrder,            // not bids then asks, best price first
  QueueOrder,               // ids decrease within a price level
  CrossedBook,              // best bid >= best ask
  DuplicateOrderId,         // across all instruments
  TooManyDedupEntries,      // Exact: more than dedup_capacity
  TooManySources,           // Sequenced: more than max_sources
  TooManySourceEntries,     // Sequenced: more than retry_window for one source
  SourceOrder,              // Sequenced: sources not ascending
  ClientIdOrder,            // Sequenced: client ids of a source not strictly increasing
  IngressOrder,             // original ingress not strictly increasing (Exact: overall; Sequenced: per source)
  DuplicateIngress,         // Sequenced: two sources claim the same original command
  IngressOutOfRange,        // original ingress outside [1, next_ingress_seq)
  DuplicateDedupKey,        // Exact: the same (source, client_cmd_id) twice
  RebuildMismatch,          // the rebuilt book differs from the state: a book defect, not bad input
};

constexpr std::string_view to_string(RestoreError e) noexcept {
  switch (e) {
    case RestoreError::None: return "None";
    case RestoreError::NotFresh: return "NotFresh";
    case RestoreError::InvalidConfig: return "InvalidConfig";
    case RestoreError::ConfigMismatch: return "ConfigMismatch";
    case RestoreError::InvalidCounter: return "InvalidCounter";
    case RestoreError::OrderIdCounterTooLow: return "OrderIdCounterTooLow";
    case RestoreError::InstrumentOrder: return "InstrumentOrder";
    case RestoreError::InvalidInstrument: return "InvalidInstrument";
    case RestoreError::UnsupportedInstrument: return "UnsupportedInstrument";
    case RestoreError::InvalidSession: return "InvalidSession";
    case RestoreError::ClosedWithOrders: return "ClosedWithOrders";
    case RestoreError::TooManyOrders: return "TooManyOrders";
    case RestoreError::InvalidSide: return "InvalidSide";
    case RestoreError::PriceOutOfBand: return "PriceOutOfBand";
    case RestoreError::QtyOutOfRange: return "QtyOutOfRange";
    case RestoreError::OrderIdOutOfRange: return "OrderIdOutOfRange";
    case RestoreError::OrderRowOrder: return "OrderRowOrder";
    case RestoreError::QueueOrder: return "QueueOrder";
    case RestoreError::CrossedBook: return "CrossedBook";
    case RestoreError::DuplicateOrderId: return "DuplicateOrderId";
    case RestoreError::TooManyDedupEntries: return "TooManyDedupEntries";
    case RestoreError::TooManySources: return "TooManySources";
    case RestoreError::TooManySourceEntries: return "TooManySourceEntries";
    case RestoreError::SourceOrder: return "SourceOrder";
    case RestoreError::ClientIdOrder: return "ClientIdOrder";
    case RestoreError::IngressOrder: return "IngressOrder";
    case RestoreError::DuplicateIngress: return "DuplicateIngress";
    case RestoreError::IngressOutOfRange: return "IngressOutOfRange";
    case RestoreError::DuplicateDedupKey: return "DuplicateDedupKey";
    case RestoreError::RebuildMismatch: return "RebuildMismatch";
  }
  return "?RestoreError";
}

// The state checks that do not depend on the book variant. They only read;
// Exchange::restore_state() runs all of them before it changes anything.
namespace state_check {

// One instrument's session and orders, given an already validated spec. The
// row count and each quantity are bounded before anyone sums quantities;
// together with validate()'s aggregate check that rules out overflow.
inline RestoreError instrument(const InstrumentState& in, OrderId first_order_id, OrderId next_order_id) noexcept {
  if (!is_valid(in.session)) return RestoreError::InvalidSession;
  if (in.session == SessionState::Closed && !in.orders.empty()) return RestoreError::ClosedWithOrders;
  if (in.orders.size() > in.spec.max_resting_orders) return RestoreError::TooManyOrders;
  const OrderRow* prev = nullptr;
  const OrderRow* best_bid = nullptr;
  const OrderRow* best_ask = nullptr;
  for (const OrderRow& o : in.orders) {
    if (!is_valid(o.side)) return RestoreError::InvalidSide;
    if (o.price < in.spec.min_price || o.price > in.spec.max_price) return RestoreError::PriceOutOfBand;
    if (o.qty < 1 || o.qty > in.spec.max_order_qty) return RestoreError::QtyOutOfRange;
    if (o.id < first_order_id || o.id >= next_order_id) return RestoreError::OrderIdOutOfRange;
    if (prev != nullptr && prev->side == o.side) {
      if (o.side == Side::Buy ? o.price > prev->price : o.price < prev->price) return RestoreError::OrderRowOrder;
      // An order keeps its place until it leaves the book, and a replace gets
      // a new id at the back, so ids always ascend within a level. A reversed
      // queue is therefore detectable. (Equal ids: DuplicateOrderId.)
      if (o.price == prev->price && o.id < prev->id) return RestoreError::QueueOrder;
    } else if (prev != nullptr && o.side == Side::Buy) {
      return RestoreError::OrderRowOrder;  // a bid after an ask
    }
    if (o.side == Side::Buy && best_bid == nullptr) best_bid = &o;
    if (o.side == Side::Sell && best_ask == nullptr) best_ask = &o;
    prev = &o;
  }
  if (best_bid != nullptr && best_ask != nullptr && best_bid->price >= best_ask->price)
    return RestoreError::CrossedBook;
  return RestoreError::None;
}

// Order ids are venue-wide, so uniqueness cannot be checked per instrument.
inline RestoreError unique_order_ids(const std::vector<InstrumentState>& instruments) {
  std::vector<OrderId> ids;
  for (const InstrumentState& in : instruments)
    for (const OrderRow& o : in.orders) ids.push_back(o.id);
  std::sort(ids.begin(), ids.end());
  return std::adjacent_find(ids.begin(), ids.end()) == ids.end() ? RestoreError::None
                                                                 : RestoreError::DuplicateOrderId;
}

inline RestoreError exact_rows(const ExchangeState& s) {
  if (s.idempotency.size() > s.config.dedup_capacity) return RestoreError::TooManyDedupEntries;
  std::vector<std::pair<SourceId, ClientCmdId>> keys;
  keys.reserve(s.idempotency.size());
  Seq prev = 0;
  for (const IdempotencyRow& r : s.idempotency) {
    if (r.ingress_seq == 0 || r.ingress_seq >= s.next_ingress_seq) return RestoreError::IngressOutOfRange;
    if (r.ingress_seq <= prev) return RestoreError::IngressOrder;
    prev = r.ingress_seq;
    keys.emplace_back(r.source, r.client_cmd_id);
  }
  std::sort(keys.begin(), keys.end());
  return std::adjacent_find(keys.begin(), keys.end()) == keys.end() ? RestoreError::None
                                                                    : RestoreError::DuplicateDedupKey;
}

inline RestoreError sequenced_rows(const ExchangeState& s) {
  std::vector<Seq> ingresses;
  ingresses.reserve(s.idempotency.size());
  std::size_t sources = 0;
  std::size_t in_source = 0;
  const IdempotencyRow* prev = nullptr;
  for (const IdempotencyRow& r : s.idempotency) {
    if (r.ingress_seq == 0 || r.ingress_seq >= s.next_ingress_seq) return RestoreError::IngressOutOfRange;
    if (prev == nullptr || r.source != prev->source) {
      if (prev != nullptr && r.source < prev->source) return RestoreError::SourceOrder;
      if (++sources > s.config.max_sources) return RestoreError::TooManySources;
      in_source = 1;
    } else {
      if (++in_source > s.config.retry_window) return RestoreError::TooManySourceEntries;
      // seq_find() binary-searches the ring, so order is a safety property here.
      if (r.client_cmd_id <= prev->client_cmd_id) return RestoreError::ClientIdOrder;
      if (r.ingress_seq <= prev->ingress_seq) return RestoreError::IngressOrder;
    }
    prev = &r;
    ingresses.push_back(r.ingress_seq);
  }
  // One ingress number is one command, so no two sources can share it.
  std::sort(ingresses.begin(), ingresses.end());
  return std::adjacent_find(ingresses.begin(), ingresses.end()) == ingresses.end() ? RestoreError::None
                                                                                  : RestoreError::DuplicateIngress;
}

}  // namespace state_check

}  // namespace agora
