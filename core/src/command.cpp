#include "agora/core/command.hpp"

namespace agora {

std::string_view to_string(CommandType v) noexcept {
  switch (v) {
    case CommandType::NewOrder: return "NewOrder";
    case CommandType::Cancel: return "Cancel";
    case CommandType::Replace: return "Replace";
    case CommandType::SetSession: return "SetSession";
  }
  return "?CommandType";
}

namespace {
Command header(CommandType type, InstrumentId inst, SourceId src, ClientCmdId cid, LogicalTimeNs t) noexcept {
  Command c{};
  c.type = type;
  c.instrument = inst;
  c.source = src;
  c.client_cmd_id = cid;
  c.time = t;
  return c;
}
}  // namespace

Command Command::limit(InstrumentId inst, SourceId src, ClientCmdId cid, Side side, Price px, Qty qty,
                       TimeInForce tif, LogicalTimeNs t) noexcept {
  Command c = header(CommandType::NewOrder, inst, src, cid, t);
  c.side = side;
  c.order_type = OrderType::Limit;
  c.tif = tif;
  c.price = px;
  c.qty = qty;
  return c;
}

Command Command::market(InstrumentId inst, SourceId src, ClientCmdId cid, Side side, Qty qty,
                        LogicalTimeNs t) noexcept {
  Command c = header(CommandType::NewOrder, inst, src, cid, t);
  c.side = side;
  c.order_type = OrderType::Market;
  c.tif = TimeInForce::IOC;
  c.price = 0;
  c.qty = qty;
  return c;
}

Command Command::cancel(InstrumentId inst, SourceId src, ClientCmdId cid, OrderId target,
                        LogicalTimeNs t) noexcept {
  Command c = header(CommandType::Cancel, inst, src, cid, t);
  c.order_id = target;
  return c;
}

Command Command::replace(InstrumentId inst, SourceId src, ClientCmdId cid, OrderId target, Price new_px,
                         Qty new_qty, LogicalTimeNs t) noexcept {
  Command c = header(CommandType::Replace, inst, src, cid, t);
  c.order_id = target;
  c.price = new_px;
  c.qty = new_qty;
  return c;
}

Command Command::set_session(InstrumentId inst, SourceId src, ClientCmdId cid, SessionState state,
                             LogicalTimeNs t) noexcept {
  Command c = header(CommandType::SetSession, inst, src, cid, t);
  c.session = state;
  return c;
}

bool same_payload(const Command& a, const Command& b) noexcept {
  if (a.type != b.type || a.instrument != b.instrument || a.source != b.source ||
      a.client_cmd_id != b.client_cmd_id)
    return false;
  switch (a.type) {
    case CommandType::NewOrder:
      return a.side == b.side && a.order_type == b.order_type && a.tif == b.tif && a.price == b.price &&
             a.qty == b.qty;
    case CommandType::Cancel:
      return a.order_id == b.order_id;
    case CommandType::Replace:
      return a.order_id == b.order_id && a.price == b.price && a.qty == b.qty;
    case CommandType::SetSession:
      return a.session == b.session;
  }
  // Invalid command types: compare every payload field so that only a
  // byte-for-byte identical retry is treated as a duplicate.
  return a.side == b.side && a.order_type == b.order_type && a.tif == b.tif && a.price == b.price &&
         a.qty == b.qty && a.order_id == b.order_id && a.session == b.session;
}

}  // namespace agora
