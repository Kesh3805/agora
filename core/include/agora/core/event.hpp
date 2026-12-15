#pragma once
// Outbound canonical event contract (PRD §4 EventEnvelope, V1 in-memory form).
// Field meaning per event type is specified in
// docs/domain/command-event-contract.md; unused fields are zero.

#include <cstdint>
#include <string>
#include <string_view>

#include "agora/core/types.hpp"

namespace agora {

enum class EventType : std::uint8_t {
  OrderAccepted = 1,
  OrderRejected = 2,
  OrderRested = 3,
  TradeExecuted = 4,
  OrderFilled = 5,
  OrderCanceled = 6,
  OrderReplaced = 7,
  SessionChanged = 8,
  DuplicateAck = 9,
};

enum class RejectReason : std::uint16_t {
  None = 0,
  InvalidCommandType,
  UnknownInstrument,
  InvalidSide,
  InvalidOrderType,
  InvalidTif,
  UnsupportedCombination,
  SessionClosed,
  InvalidPrice,
  InvalidQty,
  NoLiquidity,             // market order with empty opposite side
  UnknownOrder,
  NotOwner,
  DuplicateConflict,       // same (source, client_cmd_id), different payload
  BookCapacityExhausted,   // GTC order could need a resting slot and none is free
  DedupCapacityExhausted,  // idempotency table full; command not recorded
  OrderIdExhausted,
  InvalidSessionState,     // invalid enum or transition to the current state
  StaleClientId,           // Sequenced idempotency: id <= source's high-water mark and outside the retry window
};

enum class CancelReason : std::uint16_t {
  None = 0,
  UserRequested = 1,
  IocResidual = 2,
  FokUnfillable = 3,
  MarketResidual = 4,
  SessionEnd = 5,
};

std::string_view to_string(EventType v) noexcept;
std::string_view to_string(RejectReason v) noexcept;
std::string_view to_string(CancelReason v) noexcept;

struct Event {
  // Envelope
  Seq event_seq{};       // contiguous from 1 within a run
  Seq ingress_seq{};     // the command that caused this event
  LogicalTimeNs time{};  // logical time of the causing command
  InstrumentId instrument{};
  SourceId source{};             // source of the causing command
  ClientCmdId client_cmd_id{};   // client id of the causing command
  EventType type{};
  // Payload (meaning depends on type)
  OrderId order_id{};
  OrderId other_order_id{};
  ExecId exec_id{};
  SourceId other_source{};
  Side side{};
  TimeInForce tif{};  // OrderAccepted only (market orders report IOC)
  Price price{};
  Qty qty{};
  Qty qty2{};
  Qty qty3{};
  std::uint16_t reason{};
  Seq ref_seq{};

  bool operator==(const Event&) const = default;
};

// Compact human-readable form used by handwritten traces and tools.
// Omits the envelope; see format_event_full for everything.
std::string format_event(const Event& e);
std::string format_event_full(const Event& e);

}  // namespace agora
