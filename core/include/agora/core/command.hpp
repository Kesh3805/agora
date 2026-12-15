#pragma once
// Inbound command contract (PRD §4 CommandEnvelope, V1 in-memory form).
//
// A flat struct rather than std::variant: every field has a defined default,
// the struct is trivially copyable, and a codec (M3) can encode it field by
// field without relying on native layout or padding. Which fields are
// meaningful depends on `type`; see docs/domain/command-event-contract.md.

#include <cstdint>
#include <string_view>

#include "agora/core/types.hpp"

namespace agora {

enum class CommandType : std::uint8_t { NewOrder = 1, Cancel = 2, Replace = 3, SetSession = 4 };

constexpr bool is_valid(CommandType v) noexcept {
  return v == CommandType::NewOrder || v == CommandType::Cancel || v == CommandType::Replace ||
         v == CommandType::SetSession;
}
std::string_view to_string(CommandType v) noexcept;

struct Command {
  CommandType type{};
  InstrumentId instrument{};
  SourceId source{};
  ClientCmdId client_cmd_id{};
  LogicalTimeNs time{};
  // NewOrder
  Side side{};
  OrderType order_type{};
  TimeInForce tif{};
  Price price{};  // NewOrder limit price; Replace new price. Must be 0 for Market.
  Qty qty{};      // NewOrder quantity; Replace new total open quantity.
  // Cancel / Replace target
  OrderId order_id{};
  // SetSession
  SessionState session{};

  // Every field, including ones the type does not use. For "is this the same
  // request", use same_payload().
  bool operator==(const Command&) const = default;

  static Command limit(InstrumentId inst, SourceId src, ClientCmdId cid, Side side, Price px, Qty qty,
                       TimeInForce tif = TimeInForce::GTC, LogicalTimeNs t = 0) noexcept;
  static Command market(InstrumentId inst, SourceId src, ClientCmdId cid, Side side, Qty qty,
                        LogicalTimeNs t = 0) noexcept;
  static Command cancel(InstrumentId inst, SourceId src, ClientCmdId cid, OrderId target,
                        LogicalTimeNs t = 0) noexcept;
  static Command replace(InstrumentId inst, SourceId src, ClientCmdId cid, OrderId target, Price new_px,
                         Qty new_qty, LogicalTimeNs t = 0) noexcept;
  static Command set_session(InstrumentId inst, SourceId src, ClientCmdId cid, SessionState state,
                             LogicalTimeNs t = 0) noexcept;
};

// Idempotency comparison: true if `a` and `b` carry the same request.
// Compares type, instrument and only the payload fields meaningful for the
// type; ignores logical time (a retry legitimately arrives later).
bool same_payload(const Command& a, const Command& b) noexcept;

}  // namespace agora
