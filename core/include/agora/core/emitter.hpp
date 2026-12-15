#pragma once
// EventEmitter: the only way books and the venue append events.
//
// It stamps the envelope (event_seq, ingress_seq, time, instrument, causing
// source/client id) so that every book variant produces byte-identical
// envelopes, and owns the run-wide execution-id counter. Books therefore
// cannot disagree on identities, only on semantics, which is what the oracle
// comparison is meant to detect.

#include <vector>

#include "agora/core/event.hpp"

namespace agora {

struct Envelope {
  Seq ingress_seq{};
  LogicalTimeNs time{};
  InstrumentId instrument{};
  SourceId source{};
  ClientCmdId client_cmd_id{};
};

class EventEmitter {
 public:
  EventEmitter(std::vector<Event>& out, Seq& next_event_seq, ExecId& next_exec_id, const Envelope& env) noexcept
      : out_(out), next_event_seq_(next_event_seq), next_exec_id_(next_exec_id), env_(env) {}

  void accepted(OrderId id, Side side, TimeInForce tif, Price limit, Qty qty) {
    Event e = base(EventType::OrderAccepted);
    e.order_id = id;
    e.side = side;
    e.tif = tif;
    e.price = limit;
    e.qty = qty;
    push(e);
  }
  void rejected(RejectReason reason, OrderId target) {
    Event e = base(EventType::OrderRejected);
    e.reason = static_cast<std::uint16_t>(reason);
    e.order_id = target;
    push(e);
  }
  void rested(OrderId id, Side side, Price price, Qty qty) {
    Event e = base(EventType::OrderRested);
    e.order_id = id;
    e.side = side;
    e.price = price;
    e.qty = qty;
    push(e);
  }
  // qty2 = taker remaining after this execution, qty3 = maker remaining after.
  void trade(OrderId taker, OrderId maker, SourceId maker_source, Side taker_side, Price price, Qty qty,
             Qty taker_remaining, Qty maker_remaining) {
    Event e = base(EventType::TradeExecuted);
    e.exec_id = next_exec_id_++;
    e.order_id = taker;
    e.other_order_id = maker;
    e.other_source = maker_source;
    e.side = taker_side;
    e.price = price;
    e.qty = qty;
    e.qty2 = taker_remaining;
    e.qty3 = maker_remaining;
    push(e);
  }
  void filled(OrderId id, Side side) {
    Event e = base(EventType::OrderFilled);
    e.order_id = id;
    e.side = side;
    push(e);
  }
  void canceled(OrderId id, Side side, Price price, Qty canceled_qty, CancelReason reason) {
    Event e = base(EventType::OrderCanceled);
    e.order_id = id;
    e.side = side;
    e.price = price;
    e.qty = canceled_qty;
    e.reason = static_cast<std::uint16_t>(reason);
    push(e);
  }
  // qty = remaining quantity removed from the old order; qty2 = new order quantity.
  void replaced(OrderId old_id, OrderId new_id, Side side, Price new_price, Qty old_remaining, Qty new_qty) {
    Event e = base(EventType::OrderReplaced);
    e.order_id = old_id;
    e.other_order_id = new_id;
    e.side = side;
    e.price = new_price;
    e.qty = old_remaining;
    e.qty2 = new_qty;
    push(e);
  }
  void session_changed(SessionState state) {
    Event e = base(EventType::SessionChanged);
    e.reason = static_cast<std::uint16_t>(state);
    push(e);
  }
  void duplicate_ack(Seq original_ingress_seq) {
    Event e = base(EventType::DuplicateAck);
    e.ref_seq = original_ingress_seq;
    push(e);
  }

 private:
  Event base(EventType t) const noexcept {
    Event e{};
    e.ingress_seq = env_.ingress_seq;
    e.time = env_.time;
    e.instrument = env_.instrument;
    e.source = env_.source;
    e.client_cmd_id = env_.client_cmd_id;
    e.type = t;
    return e;
  }
  void push(Event& e) {
    e.event_seq = next_event_seq_++;
    out_.push_back(e);
  }

  std::vector<Event>& out_;
  Seq& next_event_seq_;
  ExecId& next_exec_id_;
  Envelope env_;
};

}  // namespace agora
