#include "agora/core/auditor.hpp"

#include <sstream>

namespace agora {

namespace {
constexpr std::size_t kMaxErrors = 64;
}

void EventAuditor::fail(const Event& e, const std::string& msg) {
  if (errors_.size() >= kMaxErrors) return;
  errors_.push_back("event_seq=" + std::to_string(e.event_seq) + " [" + format_event(e) + "]: " + msg);
}

EventAuditor::Order* EventAuditor::find(OrderId id, const Event& e, const char* what) {
  auto it = orders_.find(id);
  if (it == orders_.end()) {
    fail(e, std::string(what) + " references unknown order o" + std::to_string(id));
    return nullptr;
  }
  return &it->second;
}

void EventAuditor::unrest(OrderId id, const Order& o) {
  const RestKey k{o.limit, o.priority, id};
  if (o.side == Side::Buy)
    bids_[o.instrument].erase(k);
  else
    asks_[o.instrument].erase(k);
}

std::optional<EventAuditor::RestKey> EventAuditor::best_opposite(InstrumentId inst, Side taker_side) const {
  if (taker_side == Side::Buy) {
    auto it = asks_.find(inst);
    if (it == asks_.end() || it->second.empty()) return std::nullopt;
    return *it->second.begin();
  }
  auto it = bids_.find(inst);
  if (it == bids_.end() || it->second.empty()) return std::nullopt;
  return *it->second.begin();
}

Qty EventAuditor::acceptable_liquidity(InstrumentId inst, Side taker_side, Price limit) const {
  Qty sum = 0;
  auto accumulate = [&](const auto& levels) {
    for (const RestKey& k : levels) {
      if (!acceptable(taker_side, k.price, limit)) break;
      sum += remaining(orders_.at(k.id));
    }
  };
  if (taker_side == Side::Buy) {
    if (auto it = asks_.find(inst); it != asks_.end()) accumulate(it->second);
  } else {
    if (auto it = bids_.find(inst); it != bids_.end()) accumulate(it->second);
  }
  return sum;
}

std::size_t EventAuditor::open_orders() const noexcept {
  std::size_t n = 0;
  for (const auto& [id, o] : orders_)
    if (o.state == State::Resting) ++n;
  return n;
}

void EventAuditor::on_event(const Event& e) {
  if (e.event_seq != last_event_seq_ + 1) fail(e, "event_seq not contiguous");
  last_event_seq_ = e.event_seq;
  if (e.ingress_seq < last_ingress_seq_) fail(e, "ingress_seq went backwards");
  if (e.ingress_seq != last_ingress_seq_) {
    // A new command began: no incoming order from the previous command may
    // still be unresolved (it must have rested, filled or been canceled).
    for (OrderId id : live_) fail(e, "order o" + std::to_string(id) + " left unresolved by its command");
    live_.clear();
  }
  last_ingress_seq_ = e.ingress_seq;

  switch (e.type) {
    case EventType::OrderAccepted: {
      if (e.order_id == kNoOrder || orders_.count(e.order_id) != 0) {
        fail(e, "accepted order id is zero or reused");
        break;
      }
      if (e.qty <= 0) fail(e, "accepted non-positive quantity");
      Order o;
      o.instrument = e.instrument;
      o.source = e.source;
      o.side = e.side;
      o.limit = e.price;
      o.accepted = e.qty;
      o.tif = e.tif;
      if (!is_valid(e.tif)) fail(e, "accepted order has invalid time-in-force");
      orders_.emplace(e.order_id, o);
      live_.insert(e.order_id);
      break;
    }
    case EventType::OrderRejected:
    case EventType::SessionChanged:
    case EventType::DuplicateAck:
      break;
    case EventType::OrderRested: {
      Order* o = find(e.order_id, e, "rest");
      if (!o) break;
      if (o->state != State::Live) fail(e, "rested an order that is not live");
      if (e.qty != remaining(*o)) fail(e, "rested qty != remaining");
      if (e.qty <= 0) fail(e, "rested non-positive quantity");
      if (e.price != o->limit) fail(e, "rested at a price other than its limit");
      if (e.side != o->side) fail(e, "rested on wrong side");
      if (o->tif != TimeInForce::GTC) fail(e, "non-GTC order rested");
      if (auto best = best_opposite(o->instrument, o->side); best && acceptable(o->side, best->price, o->limit))
        fail(e, "rested while marketable against o" + std::to_string(best->id) + " (matching not exhaustive)");
      o->state = State::Resting;
      live_.erase(e.order_id);
      o->priority = next_priority_++;
      if (o->side == Side::Buy)
        bids_[o->instrument].insert(RestKey{o->limit, o->priority, e.order_id});
      else
        asks_[o->instrument].insert(RestKey{o->limit, o->priority, e.order_id});
      break;
    }
    case EventType::TradeExecuted: {
      if (e.exec_id != last_exec_id_ + 1) fail(e, "exec_id not contiguous");
      last_exec_id_ = e.exec_id;
      Order* t = find(e.order_id, e, "trade taker");
      Order* m = find(e.other_order_id, e, "trade maker");
      if (!t || !m) break;
      if (t->state != State::Live) fail(e, "taker is not the live incoming order");
      if (m->state != State::Resting) fail(e, "maker is not resting");
      if (t->instrument != e.instrument || m->instrument != e.instrument) fail(e, "cross-instrument trade");
      if (e.side != t->side || m->side != opposite(t->side)) fail(e, "trade sides inconsistent");
      if (e.price != m->limit) fail(e, "trade not at maker price");
      if (t->side == Side::Buy ? e.price > t->limit : e.price < t->limit) fail(e, "trade violates taker limit");
      if (e.qty <= 0) fail(e, "non-positive trade quantity");
      if (e.qty > remaining(*t) || e.qty > remaining(*m)) fail(e, "trade exceeds remaining quantity");
      if (e.other_source != m->source) fail(e, "maker source mismatch");
      if (auto best = best_opposite(t->instrument, t->side); !best || best->id != e.other_order_id)
        fail(e, "price-time priority violated: expected maker o" + (best ? std::to_string(best->id) : std::string("<none>")));
      t->executed += e.qty;
      m->executed += e.qty;
      if (e.qty2 != remaining(*t)) fail(e, "reported taker remaining is wrong");
      if (e.qty3 != remaining(*m)) fail(e, "reported maker remaining is wrong");
      ++trades_;
      traded_qty_ += e.qty;
      break;
    }
    case EventType::OrderFilled: {
      Order* o = find(e.order_id, e, "fill");
      if (!o) break;
      if (o->state != State::Live && o->state != State::Resting) fail(e, "filled a terminal order");
      if (remaining(*o) != 0) fail(e, "filled with remaining quantity");
      if (o->state == State::Resting) unrest(e.order_id, *o);
      o->state = State::Filled;
      live_.erase(e.order_id);
      break;
    }
    case EventType::OrderCanceled: {
      Order* o = find(e.order_id, e, "cancel");
      if (!o) break;
      const auto reason = static_cast<CancelReason>(e.reason);
      const bool needs_resting = reason == CancelReason::UserRequested || reason == CancelReason::SessionEnd;
      if (needs_resting && o->state != State::Resting) fail(e, "cancel of non-resting order");
      if (!needs_resting && o->state != State::Live) fail(e, "residual cancel of non-incoming order");
      if (e.qty != remaining(*o) || e.qty <= 0) fail(e, "canceled qty != remaining");
      if (e.price != o->limit) fail(e, "cancel price != order limit");
      switch (reason) {
        case CancelReason::IocResidual:
        case CancelReason::MarketResidual:
          if (o->tif != TimeInForce::IOC) fail(e, "residual cancel reason does not match IOC time-in-force");
          if (auto best = best_opposite(o->instrument, o->side); best && acceptable(o->side, best->price, o->limit))
            fail(e, "residual canceled while still marketable (matching not exhaustive)");
          break;
        case CancelReason::FokUnfillable:
          if (o->tif != TimeInForce::FOK) fail(e, "FokUnfillable on a non-FOK order");
          if (o->executed != 0) fail(e, "FOK partially executed before cancel");
          if (acceptable_liquidity(o->instrument, o->side, o->limit) >= o->accepted)
            fail(e, "FOK canceled although acceptable liquidity was sufficient");
          break;
        case CancelReason::UserRequested:
        case CancelReason::SessionEnd:
          break;
        default:
          fail(e, "unknown cancel reason");
      }
      if (o->state == State::Resting) unrest(e.order_id, *o);
      o->canceled += e.qty;
      o->state = State::Canceled;
      live_.erase(e.order_id);
      break;
    }
    case EventType::OrderReplaced: {
      Order* o = find(e.order_id, e, "replace");
      if (!o) break;
      if (o->state != State::Resting) fail(e, "replaced a non-resting order");
      if (e.qty != remaining(*o)) fail(e, "replaced-out qty != remaining");
      if (e.side != o->side) fail(e, "replace changed side");
      if (o->state == State::Resting) unrest(e.order_id, *o);
      o->replaced_out += e.qty;
      o->state = State::Replaced;
      const Order old = *o;
      if (e.other_order_id == kNoOrder || orders_.count(e.other_order_id) != 0) {
        fail(e, "replacement id is zero or reused");
        break;
      }
      if (e.qty2 <= 0) fail(e, "replacement non-positive quantity");
      Order n;
      n.instrument = old.instrument;
      n.source = old.source;
      n.side = old.side;
      n.limit = e.price;
      n.accepted = e.qty2;
      n.tif = TimeInForce::GTC;  // replacements are GTC by contract
      orders_.emplace(e.other_order_id, n);
      live_.insert(e.other_order_id);
      break;
    }
    default:
      fail(e, "unknown event type");
  }
}

void EventAuditor::verify_snapshot(InstrumentId instrument, const BookSnapshot& snap) {
  Event none{};
  none.event_seq = last_event_seq_;
  std::size_t seen = 0;
  auto check_side = [&](const std::vector<SnapshotLevel>& levels, Side side) {
    for (std::size_t i = 0; i < levels.size(); ++i) {
      const auto& l = levels[i];
      std::ostringstream where;
      where << "snapshot " << to_string(side) << " level " << l.price << ": ";
      if (i > 0) {
        const bool ordered = side == Side::Buy ? levels[i - 1].price > l.price : levels[i - 1].price < l.price;
        if (!ordered) fail(none, where.str() + "levels not strictly in priority order");
      }
      if (l.orders.empty()) fail(none, where.str() + "empty level present");
      Qty sum = 0;
      std::uint64_t last_priority = 0;
      for (const auto& so : l.orders) {
        sum += so.qty;
        ++seen;
        auto it = orders_.find(so.id);
        if (it == orders_.end()) {
          fail(none, where.str() + "order o" + std::to_string(so.id) + " unknown to event stream");
          continue;
        }
        const Order& o = it->second;
        if (o.state != State::Resting) fail(none, where.str() + "o" + std::to_string(so.id) + " not resting per events");
        if (o.side != side || o.limit != l.price || o.instrument != instrument)
          fail(none, where.str() + "o" + std::to_string(so.id) + " side/price/instrument mismatch");
        if (remaining(o) != so.qty) fail(none, where.str() + "o" + std::to_string(so.id) + " qty mismatch");
        if (o.source != so.source) fail(none, where.str() + "o" + std::to_string(so.id) + " source mismatch");
        if (o.priority <= last_priority) fail(none, where.str() + "FIFO order violated at o" + std::to_string(so.id));
        last_priority = o.priority;
      }
      if (sum != l.total_qty) fail(none, where.str() + "aggregate qty mismatch");
    }
  };
  check_side(snap.bids, Side::Buy);
  check_side(snap.asks, Side::Sell);
  if (!snap.bids.empty() && !snap.asks.empty() && snap.bids.front().price >= snap.asks.front().price)
    fail(none, "snapshot book is crossed or locked");

  std::size_t expected = 0;
  for (const auto& [id, o] : orders_)
    if (o.state == State::Resting && o.instrument == instrument) ++expected;
  if (expected != seen)
    fail(none, "snapshot has " + std::to_string(seen) + " orders, events imply " + std::to_string(expected));
}

void EventAuditor::verify_terminal_conservation() {
  Event none{};
  none.event_seq = last_event_seq_;
  for (const auto& [id, o] : orders_) {
    const Qty rem = remaining(o);
    if (rem < 0) fail(none, "o" + std::to_string(id) + " over-executed (negative remaining)");
    const bool terminal = o.state == State::Filled || o.state == State::Canceled || o.state == State::Replaced;
    if (terminal && rem != 0) fail(none, "o" + std::to_string(id) + " terminal with remaining quantity");
    if (o.state == State::Live) fail(none, "o" + std::to_string(id) + " never resolved");
  }
}

}  // namespace agora
