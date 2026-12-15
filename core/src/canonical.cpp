#include "agora/core/canonical.hpp"

namespace agora::canonical {

void encode(const Command& c, ByteWriter& w) {
  w.u8(static_cast<std::uint8_t>(c.type));
  w.u32(c.instrument);
  w.u32(c.source);
  w.u64(c.client_cmd_id);
  w.i64(c.time);
  w.u8(static_cast<std::uint8_t>(c.side));
  w.u8(static_cast<std::uint8_t>(c.order_type));
  w.u8(static_cast<std::uint8_t>(c.tif));
  w.i64(c.price);
  w.i64(c.qty);
  w.u64(c.order_id);
  w.u8(static_cast<std::uint8_t>(c.session));
}

bool decode(ByteReader& r, Command& out) {
  Command c;
  std::uint8_t type = 0, side = 0, order_type = 0, tif = 0, session = 0;
  if (!(r.u8(type) && r.u32(c.instrument) && r.u32(c.source) && r.u64(c.client_cmd_id) && r.i64(c.time) &&
        r.u8(side) && r.u8(order_type) && r.u8(tif) && r.i64(c.price) && r.i64(c.qty) && r.u64(c.order_id) &&
        r.u8(session)))
    return false;
  c.type = static_cast<CommandType>(type);
  c.side = static_cast<Side>(side);
  c.order_type = static_cast<OrderType>(order_type);
  c.tif = static_cast<TimeInForce>(tif);
  c.session = static_cast<SessionState>(session);
  out = c;
  return true;
}

namespace {
bool emittable(const Event& e) noexcept {
  bool has_side = true;
  std::uint16_t lo = 0, hi = 0;  // allowed range of `reason`
  switch (e.type) {
    case EventType::OrderAccepted:
    case EventType::OrderRested:
    case EventType::TradeExecuted:
    case EventType::OrderFilled:
    case EventType::OrderReplaced: break;
    case EventType::OrderCanceled:
      lo = static_cast<std::uint16_t>(CancelReason::UserRequested);
      hi = static_cast<std::uint16_t>(CancelReason::SessionEnd);
      break;
    case EventType::OrderRejected:
      has_side = false;
      lo = static_cast<std::uint16_t>(RejectReason::InvalidCommandType);
      hi = static_cast<std::uint16_t>(RejectReason::StaleClientId);
      break;
    case EventType::SessionChanged:
      has_side = false;
      lo = static_cast<std::uint16_t>(SessionState::Closed);
      hi = static_cast<std::uint16_t>(SessionState::Continuous);
      break;
    case EventType::DuplicateAck: has_side = false; break;
    default: return false;
  }
  const bool side_ok = has_side ? is_valid(e.side) : e.side == Side{};
  const bool tif_ok = e.type == EventType::OrderAccepted ? is_valid(e.tif) : e.tif == TimeInForce{};
  return side_ok && tif_ok && e.reason >= lo && e.reason <= hi;
}
}  // namespace

bool decode(ByteReader& r, Event& out) {
  Event e;
  std::uint8_t type = 0, side = 0, tif = 0;
  if (!(r.u64(e.event_seq) && r.u64(e.ingress_seq) && r.i64(e.time) && r.u32(e.instrument) && r.u32(e.source) &&
        r.u64(e.client_cmd_id) && r.u8(type) && r.u64(e.order_id) && r.u64(e.other_order_id) && r.u64(e.exec_id) &&
        r.u32(e.other_source) && r.u8(side) && r.u8(tif) && r.i64(e.price) && r.i64(e.qty) && r.i64(e.qty2) &&
        r.i64(e.qty3) && r.u16(e.reason) && r.u64(e.ref_seq)))
    return false;
  e.type = static_cast<EventType>(type);
  e.side = static_cast<Side>(side);
  e.tif = static_cast<TimeInForce>(tif);
  if (!emittable(e)) return false;
  out = e;
  return true;
}

void encode(const Event& e, ByteWriter& w) {
  w.u64(e.event_seq);
  w.u64(e.ingress_seq);
  w.i64(e.time);
  w.u32(e.instrument);
  w.u32(e.source);
  w.u64(e.client_cmd_id);
  w.u8(static_cast<std::uint8_t>(e.type));
  w.u64(e.order_id);
  w.u64(e.other_order_id);
  w.u64(e.exec_id);
  w.u32(e.other_source);
  w.u8(static_cast<std::uint8_t>(e.side));
  w.u8(static_cast<std::uint8_t>(e.tif));
  w.i64(e.price);
  w.i64(e.qty);
  w.i64(e.qty2);
  w.i64(e.qty3);
  w.u16(e.reason);
  w.u64(e.ref_seq);
}

namespace {
void encode_side(const std::vector<SnapshotLevel>& levels, ByteWriter& w) {
  w.u64(levels.size());
  for (const auto& l : levels) {
    w.i64(l.price);
    w.i64(l.total_qty);
    w.u64(l.orders.size());
    for (const auto& o : l.orders) {
      w.u64(o.id);
      w.u32(o.source);
      w.i64(o.qty);
    }
  }
}
}  // namespace

void encode(const BookSnapshot& s, ByteWriter& w) {
  encode_side(s.bids, w);
  encode_side(s.asks, w);
}

std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes, std::uint64_t seed) noexcept {
  std::uint64_t h = seed;
  for (std::uint8_t b : bytes) {
    h ^= b;
    h *= 0x100000001b3ull;
  }
  return h;
}

std::uint64_t hash_events(std::span<const Event> events) {
  ByteWriter w;
  w.u16(kEventEncodingVersion);
  std::uint64_t h = fnv1a64(w.bytes());
  for (const Event& e : events) {
    w.clear();
    encode(e, w);
    h = fnv1a64(w.bytes(), h);
  }
  return h;
}

std::uint64_t hash_snapshot(const BookSnapshot& s) {
  ByteWriter w;
  w.u16(kSnapshotEncodingVersion);
  encode(s, w);
  return fnv1a64(w.bytes());
}

std::int64_t first_divergence(std::span<const Event> a, std::span<const Event> b) noexcept {
  const std::size_t n = a.size() < b.size() ? a.size() : b.size();
  for (std::size_t i = 0; i < n; ++i)
    if (!(a[i] == b[i])) return static_cast<std::int64_t>(i);
  if (a.size() != b.size()) return static_cast<std::int64_t>(n);
  return -1;
}

}  // namespace agora::canonical
