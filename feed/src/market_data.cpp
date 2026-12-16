#include "agora/feed/market_data.hpp"

#include <algorithm>
#include <stdexcept>

#include "agora/core/canonical.hpp"

namespace agora::feed {

std::string_view to_string(MdKind k) noexcept {
  switch (k) {
    case MdKind::Add: return "Add";
    case MdKind::Execute: return "Execute";
    case MdKind::Reduce: return "Reduce";
    case MdKind::Delete: return "Delete";
    case MdKind::Replace: return "Replace";
    case MdKind::Trade: return "Trade";
    case MdKind::Status: return "Status";
    case MdKind::ExecuteAt: return "ExecuteAt";
    case MdKind::List: return "List";
  }
  return "?";
}

std::string_view to_string(MdDecode s) noexcept {
  switch (s) {
    case MdDecode::Ok: return "Ok";
    case MdDecode::Length: return "Length";
    case MdDecode::UnknownKind: return "UnknownKind";
    case MdDecode::BadField: return "BadField";
    case MdDecode::NoEffect: return "NoEffect";
  }
  return "?";
}

void publish(std::span<const Event> events, std::vector<MdEvent>& out) {
  const bool traded =
      std::any_of(events.begin(), events.end(), [](const Event& e) { return e.type == EventType::TradeExecuted; });
  OrderId replaced = kNoOrder;  // the old order of a replace that only rests
  for (const Event& e : events) {
    MdEvent m;
    m.instrument = e.instrument;
    m.time = e.time;
    switch (e.type) {
      case EventType::OrderRested:
        if (replaced != kNoOrder) {
          m.kind = MdKind::Replace;
          m.order = replaced;
          m.new_order = e.order_id;
          replaced = kNoOrder;
        } else {
          m.kind = MdKind::Add;
          m.order = e.order_id;
          m.side = e.side;
        }
        m.price = e.price;
        m.qty = e.qty;
        break;
      case EventType::TradeExecuted:
        m.kind = MdKind::Execute;
        m.order = e.other_order_id;  // the maker: the taker was never displayed
        m.qty = e.qty;
        m.exec = e.exec_id;
        break;
      case EventType::OrderCanceled: {
        // Residuals of IOC, FOK and market orders never rested.
        const auto why = static_cast<CancelReason>(e.reason);
        if (why != CancelReason::UserRequested && why != CancelReason::SessionEnd) continue;
        m.kind = MdKind::Delete;
        m.order = e.order_id;
        break;
      }
      case EventType::OrderReplaced:
        if (!traded) {
          replaced = e.order_id;
          continue;
        }
        m.kind = MdKind::Delete;
        m.order = e.order_id;
        break;
      case EventType::SessionChanged:
        m.kind = MdKind::Status;
        m.session = static_cast<SessionState>(e.reason);
        break;
      case EventType::OrderAccepted:
      case EventType::OrderRejected:
      case EventType::OrderFilled:  // implied by the executions
      case EventType::DuplicateAck: continue;
    }
    out.push_back(m);
  }
}

namespace {

constexpr std::size_t kPrefix = 1 + 4 + 8;

// 0 for an unknown kind.
constexpr std::size_t size_of(MdKind k) noexcept {
  switch (k) {
    case MdKind::Add: return kPrefix + 8 + 1 + 8 + 8;
    case MdKind::Execute: return kPrefix + 24;
    case MdKind::Reduce: return kPrefix + 16;
    case MdKind::Delete: return kPrefix + 8;
    case MdKind::Replace: return kPrefix + 32;
    case MdKind::Trade: return kPrefix + 24;
    case MdKind::Status: return kPrefix + 1;
    case MdKind::ExecuteAt:
    case MdKind::List: break;
  }
  return 0;
}
static_assert(size_of(MdKind::Replace) == kMaxMdBytes);

}  // namespace

void encode(const MdEvent& e, std::vector<std::uint8_t>& out) {
  if (size_of(e.kind) == 0 || !e.printable) throw std::invalid_argument("not expressible in AGORA-MD 1");
  canonical::ByteWriter w;
  w.u8(static_cast<std::uint8_t>(e.kind));
  w.u32(e.instrument);
  w.i64(e.time);
  switch (e.kind) {
    case MdKind::Add:
      w.u64(e.order);
      w.u8(static_cast<std::uint8_t>(e.side));
      w.i64(e.price);
      w.i64(e.qty);
      break;
    case MdKind::Execute:
      w.u64(e.order);
      w.i64(e.qty);
      w.u64(e.exec);
      break;
    case MdKind::Reduce:
      w.u64(e.order);
      w.i64(e.qty);
      break;
    case MdKind::Delete: w.u64(e.order); break;
    case MdKind::Replace:
      w.u64(e.order);
      w.u64(e.new_order);
      w.i64(e.price);
      w.i64(e.qty);
      break;
    case MdKind::Trade:
      w.u64(e.exec);
      w.i64(e.price);
      w.i64(e.qty);
      break;
    case MdKind::Status: w.u8(static_cast<std::uint8_t>(e.session)); break;
    case MdKind::ExecuteAt:
    case MdKind::List: break;  // refused above
  }
  out.insert(out.end(), w.bytes().begin(), w.bytes().end());
}

MdDecode decode(std::span<const std::uint8_t> bytes, MdEvent& out) {
  if (bytes.empty()) return MdDecode::Length;
  MdEvent e;
  e.kind = static_cast<MdKind>(bytes[0]);
  const std::size_t size = size_of(e.kind);
  if (size == 0) return MdDecode::UnknownKind;
  if (bytes.size() != size) return MdDecode::Length;

  canonical::ByteReader r(bytes.subspan(1));
  std::uint8_t side = 0, session = 0;
  bool ok = r.u32(e.instrument) && r.i64(e.time);
  bool sane = true;
  switch (e.kind) {
    case MdKind::Add:
      ok = ok && r.u64(e.order) && r.u8(side) && r.i64(e.price) && r.i64(e.qty);
      e.side = static_cast<Side>(side);
      sane = e.order != kNoOrder && is_valid(e.side) && e.qty > 0;
      break;
    case MdKind::Execute:
      ok = ok && r.u64(e.order) && r.i64(e.qty) && r.u64(e.exec);
      sane = e.order != kNoOrder && e.qty > 0 && e.exec != 0;
      break;
    case MdKind::Reduce:
      ok = ok && r.u64(e.order) && r.i64(e.qty);
      sane = e.order != kNoOrder && e.qty > 0;
      break;
    case MdKind::Delete:
      ok = ok && r.u64(e.order);
      sane = e.order != kNoOrder;
      break;
    case MdKind::Replace:
      ok = ok && r.u64(e.order) && r.u64(e.new_order) && r.i64(e.price) && r.i64(e.qty);
      sane = e.order != kNoOrder && e.new_order != kNoOrder && e.qty > 0;
      break;
    case MdKind::Trade:
      ok = ok && r.u64(e.exec) && r.i64(e.price) && r.i64(e.qty);
      sane = e.exec != 0 && e.qty > 0;
      break;
    case MdKind::Status:
      ok = ok && r.u8(session);
      e.session = static_cast<SessionState>(session);
      sane = is_valid(e.session);
      break;
    case MdKind::ExecuteAt:
    case MdKind::List: break;  // refused above
  }
  if (!ok) return MdDecode::Length;
  if (!sane) return MdDecode::BadField;
  out = e;
  return MdDecode::Ok;
}

}  // namespace agora::feed
