#pragma once
// Normalized market data: what a public feed says happened to resting orders.
// Decoders produce it, the reconstructor consumes it. Nothing here is an
// instruction to trade; a receiver never matches. Decisions: ADR-0011.

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "agora/core/event.hpp"
#include "agora/core/types.hpp"

namespace agora::feed {

enum class MdKind : std::uint8_t {
  Add = 1,      // order, side, price, qty: joins the back of its price level
  Execute = 2,  // order, qty, exec: a resting order traded at its own price
  Reduce = 3,   // order, qty: partly canceled, keeps its place
  Delete = 4,   // order: removed
  Replace = 5,  // order, new_order, price, qty: same side, back of the queue
  Trade = 6,    // exec, price, qty: a print that changes no book by itself
  Status = 7,   // session
  // Not in AGORA-MD version 1; only from other sources:
  ExecuteAt = 8,  // like Execute, at `price` instead of the order's own
  List = 9,       // session: the instrument exists. No change if it does already
};
std::string_view to_string(MdKind k) noexcept;

// Fields a kind does not list are zero.
struct MdEvent {
  MdKind kind{};
  InstrumentId instrument{};
  LogicalTimeNs time{};
  OrderId order{};
  OrderId new_order{};
  Side side{};
  Price price{};
  Qty qty{};
  ExecId exec{};
  SessionState session{};
  bool printable = true;  // false: counted again in a later Trade, so leave it out of volumes
  bool operator==(const MdEvent&) const = default;
};

// Appends what the public may know about one command. `events` must be all
// events of exactly one command, as the exchange emitted them.
void publish(std::span<const Event> events, std::vector<MdEvent>& out);

// ---- AGORA-MD version 1: our own synthetic message format (not ITCH) ------
// u8 kind | u32 instrument | i64 time | the kind's fields in the order listed
// above: ids u64, price and qty i64, side and session u8. Little-endian.

inline constexpr std::uint16_t kMdFormatVersion = 1;
inline constexpr std::size_t kMaxMdBytes = 45;

enum class MdDecode : std::uint8_t {
  Ok,
  Length,       // not exactly the length its kind has
  UnknownKind,  // may change state in a way we cannot know
  BadField,     // an id of zero, a quantity below 1, or an invalid enum
  NoEffect,     // a good message that changes no book (never for AGORA-MD)
};
std::string_view to_string(MdDecode s) noexcept;

// Appends. Throws std::invalid_argument for what version 1 cannot express.
void encode(const MdEvent& e, std::vector<std::uint8_t>& out);
// On any status but Ok, `out` is untouched.
[[nodiscard]] MdDecode decode(std::span<const std::uint8_t> bytes, MdEvent& out);

}  // namespace agora::feed
