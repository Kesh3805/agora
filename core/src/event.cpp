#include "agora/core/event.hpp"

#include <sstream>

namespace agora {

std::string_view to_string(EventType v) noexcept {
  switch (v) {
    case EventType::OrderAccepted: return "OrderAccepted";
    case EventType::OrderRejected: return "OrderRejected";
    case EventType::OrderRested: return "OrderRested";
    case EventType::TradeExecuted: return "TradeExecuted";
    case EventType::OrderFilled: return "OrderFilled";
    case EventType::OrderCanceled: return "OrderCanceled";
    case EventType::OrderReplaced: return "OrderReplaced";
    case EventType::SessionChanged: return "SessionChanged";
    case EventType::DuplicateAck: return "DuplicateAck";
  }
  return "?EventType";
}

std::string_view to_string(RejectReason v) noexcept {
  switch (v) {
    case RejectReason::None: return "None";
    case RejectReason::InvalidCommandType: return "InvalidCommandType";
    case RejectReason::UnknownInstrument: return "UnknownInstrument";
    case RejectReason::InvalidSide: return "InvalidSide";
    case RejectReason::InvalidOrderType: return "InvalidOrderType";
    case RejectReason::InvalidTif: return "InvalidTif";
    case RejectReason::UnsupportedCombination: return "UnsupportedCombination";
    case RejectReason::SessionClosed: return "SessionClosed";
    case RejectReason::InvalidPrice: return "InvalidPrice";
    case RejectReason::InvalidQty: return "InvalidQty";
    case RejectReason::NoLiquidity: return "NoLiquidity";
    case RejectReason::UnknownOrder: return "UnknownOrder";
    case RejectReason::NotOwner: return "NotOwner";
    case RejectReason::DuplicateConflict: return "DuplicateConflict";
    case RejectReason::BookCapacityExhausted: return "BookCapacityExhausted";
    case RejectReason::DedupCapacityExhausted: return "DedupCapacityExhausted";
    case RejectReason::OrderIdExhausted: return "OrderIdExhausted";
    case RejectReason::InvalidSessionState: return "InvalidSessionState";
    case RejectReason::StaleClientId: return "StaleClientId";
  }
  return "?RejectReason";
}

std::string_view to_string(CancelReason v) noexcept {
  switch (v) {
    case CancelReason::None: return "None";
    case CancelReason::UserRequested: return "UserRequested";
    case CancelReason::IocResidual: return "IocResidual";
    case CancelReason::FokUnfillable: return "FokUnfillable";
    case CancelReason::MarketResidual: return "MarketResidual";
    case CancelReason::SessionEnd: return "SessionEnd";
  }
  return "?CancelReason";
}

std::string format_event(const Event& e) {
  std::ostringstream os;
  switch (e.type) {
    case EventType::OrderAccepted:
      os << "ACCEPT o" << e.order_id << ' ' << to_string(e.side) << ' ' << e.qty << '@' << e.price;
      break;
    case EventType::OrderRejected:
      os << "REJECT " << to_string(static_cast<RejectReason>(e.reason));
      if (e.order_id != kNoOrder) os << " o" << e.order_id;
      break;
    case EventType::OrderRested:
      os << "REST o" << e.order_id << ' ' << to_string(e.side) << ' ' << e.qty << '@' << e.price;
      break;
    case EventType::TradeExecuted:
      os << "TRADE x" << e.exec_id << " taker=o" << e.order_id << " maker=o" << e.other_order_id << ' '
         << to_string(e.side) << ' ' << e.qty << '@' << e.price << " taker_left=" << e.qty2
         << " maker_left=" << e.qty3;
      break;
    case EventType::OrderFilled:
      os << "FILL o" << e.order_id;
      break;
    case EventType::OrderCanceled:
      os << "CANCEL o" << e.order_id << ' ' << to_string(e.side) << ' ' << e.qty << '@' << e.price << ' '
         << to_string(static_cast<CancelReason>(e.reason));
      break;
    case EventType::OrderReplaced:
      os << "REPLACE o" << e.order_id << "->o" << e.other_order_id << ' ' << to_string(e.side)
         << " old_left=" << e.qty << " new=" << e.qty2 << '@' << e.price;
      break;
    case EventType::SessionChanged:
      os << "SESSION " << to_string(static_cast<SessionState>(e.reason));
      break;
    case EventType::DuplicateAck:
      os << "DUPACK ingress=" << e.ref_seq;
      break;
    default:
      os << "?EVENT(" << static_cast<int>(e.type) << ')';
  }
  return os.str();
}

std::string format_event_full(const Event& e) {
  std::ostringstream os;
  os << "ev=" << e.event_seq << " in=" << e.ingress_seq << " t=" << e.time << " inst=" << e.instrument
     << " src=" << e.source << " cid=" << e.client_cmd_id << " | " << format_event(e);
  if (e.type == EventType::OrderAccepted) os << ' ' << to_string(e.tif);
  return os.str();
}

}  // namespace agora
