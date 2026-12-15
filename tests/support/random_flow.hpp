#pragma once
// Seeded random command-flow generator for property tests.
//
// It is *adversarial-ish*, not realistic: it mixes valid orders around a mid
// with cancels/replaces of live orders, wrong owners, unknown ids, malformed
// fields, exact and conflicting duplicates and session toggles, so that every
// rejection path runs alongside matching. It learns live order ids only from
// emitted events (never from book internals).

#include <map>
#include <unordered_map>
#include <vector>

#include "agora/core/command.hpp"
#include "agora/core/event.hpp"
#include "agora/core/rng.hpp"

namespace agora::testing {

struct FlowConfig {
  std::uint64_t seed = 1;
  std::vector<InstrumentId> instruments{1, 2};
  Price mid = 1000;
  SourceId sources = 4;
  Price price_scale = 1;  // spreads prices over price_scale times as many ticks
  Qty qty_scale = 1;
};

class RandomFlow {
 public:
  explicit RandomFlow(FlowConfig cfg) : cfg_(cfg), rng_(cfg.seed) {}

  Command next() {
    Command c;
    // Closed sessions are short interruptions: reopen with p = 1/20 per command.
    for (const auto& [inst, st] : session_) {
      if (st == SessionState::Closed && rng_.chance(1, 20)) {
        c = Command::set_session(inst, 99, ++next_cid_, SessionState::Continuous, ++time_);
        history_.push_back(c);
        return c;
      }
    }
    const std::uint64_t r = rng_.below(1000);
    if (r < 400) c = new_limit(TimeInForce::GTC);
    else if (r < 480) c = new_limit(TimeInForce::IOC);
    else if (r < 530) c = new_limit(TimeInForce::FOK);
    else if (r < 580) c = new_market();
    else if (r < 780) c = cancel();
    else if (r < 910) c = replace();
    else if (r < 950) c = malformed();
    else if (r < 975 && !history_.empty()) return history_[rng_.below(history_.size())];  // exact retry
    else if (r < 997 && !history_.empty()) {
      Command d = history_[rng_.below(history_.size())];  // conflicting reuse of a client id
      d.qty += 1;
      d.order_id += 1;
      return d;
    } else {
      const InstrumentId inst = pick_instrument();
      // 1 in 10 requests the current state: an invalid (no-op) transition.
      const SessionState st = rng_.chance(1, 10) ? opposite_of(toggle(inst)) : toggle(inst);
      c = Command::set_session(inst, 99, 0, st);
    }
    c.client_cmd_id = ++next_cid_;
    c.time = ++time_;
    history_.push_back(c);
    return c;
  }

  // Feed back emitted events so cancels/replaces can target live orders.
  void observe(const Event& e) {
    switch (e.type) {
      case EventType::OrderRested: add(e.order_id, Live{e.instrument, e.source, e.side, e.price}); break;
      case EventType::OrderFilled:
      case EventType::OrderCanceled: remove(e.order_id); break;
      case EventType::OrderReplaced: remove(e.order_id); break;  // new id arrives via OrderRested
      case EventType::SessionChanged:
        session_[e.instrument] = static_cast<SessionState>(e.reason);
        break;
      default: break;
    }
    if (e.order_id > max_seen_id_) max_seen_id_ = e.order_id;
  }

 private:
  struct Live {
    InstrumentId instrument;
    SourceId source;
    Side side;
    Price price;
  };

  InstrumentId pick_instrument() {
    if (rng_.chance(1, 200)) return 9999;  // unknown instrument
    return cfg_.instruments[rng_.below(cfg_.instruments.size())];
  }
  SourceId pick_source() { return static_cast<SourceId>(rng_.between(1, cfg_.sources)); }
  Side pick_side() { return rng_.chance(1, 2) ? Side::Buy : Side::Sell; }
  static SessionState opposite_of(SessionState s) {
    return s == SessionState::Closed ? SessionState::Continuous : SessionState::Closed;
  }
  SessionState toggle(InstrumentId i) {
    auto it = session_.find(i);
    const SessionState cur = it == session_.end() ? SessionState::Continuous : it->second;
    return cur == SessionState::Closed ? SessionState::Continuous : SessionState::Closed;
  }
  Price pick_price(Side side) {
    // Buys mostly below mid, sells mostly above, with overlap so crosses happen.
    const Price off = rng_.between(-2 * cfg_.price_scale, 6 * cfg_.price_scale);
    return side == Side::Buy ? cfg_.mid - off : cfg_.mid + off;
  }
  // NOTE: every random draw is a separate statement. C++ leaves the order in
  // which function arguments are evaluated unspecified, so
  // f(rng(), rng()) may consume the stream differently on GCC and Clang.
  Command new_limit(TimeInForce tif) {
    const InstrumentId inst = pick_instrument();
    const SourceId src = pick_source();
    const Side s = pick_side();
    const Price px = pick_price(s);
    const Qty qty = rng_.between(1, 20) * cfg_.qty_scale;
    return Command::limit(inst, src, 0, s, px, qty, tif);
  }
  Command new_market() {
    const InstrumentId inst = pick_instrument();
    const SourceId src = pick_source();
    const Side s = pick_side();
    const Qty qty = rng_.between(1, 30) * cfg_.qty_scale;
    return Command::market(inst, src, 0, s, qty);
  }
  Command cancel() {
    const InstrumentId inst = pick_instrument();
    if (live_.empty() || rng_.chance(1, 20)) {
      const SourceId src = pick_source();
      const auto id = static_cast<OrderId>(rng_.between(0, static_cast<std::int64_t>(max_seen_id_) + 3));
      return Command::cancel(inst, src, 0, id);
    }
    const auto& [id, info] = live_[rng_.below(live_.size())];
    const SourceId src = rng_.chance(1, 20) ? info.source % cfg_.sources + 1 : info.source;
    return Command::cancel(info.instrument, src, 0, id);
  }
  Command replace() {
    if (live_.empty()) return new_limit(TimeInForce::GTC);
    const auto& [id, info] = live_[rng_.below(live_.size())];
    const SourceId src = rng_.chance(1, 20) ? info.source % cfg_.sources + 1 : info.source;
    const Price px = pick_price(info.side);
    const Qty qty = rng_.between(1, 20) * cfg_.qty_scale;
    return Command::replace(info.instrument, src, 0, id, px, qty);
  }
  Command malformed() {
    Command c = new_limit(TimeInForce::GTC);
    switch (rng_.below(6)) {
      case 0: c.price = 0; break;
      case 1: c.qty = 0; break;
      case 2: c.qty = -c.qty; break;
      case 3: c.side = static_cast<Side>(3); break;
      case 4: c.tif = static_cast<TimeInForce>(4); break;
      default: c.qty = 10'000'000; break;
    }
    return c;
  }

  void add(OrderId id, Live l) {
    pos_[id] = live_.size();
    live_.emplace_back(id, l);
  }
  void remove(OrderId id) {
    auto it = pos_.find(id);
    if (it == pos_.end()) return;
    const std::size_t i = it->second;
    pos_.erase(it);
    if (i + 1 != live_.size()) {
      live_[i] = live_.back();
      pos_[live_[i].first] = i;
    }
    live_.pop_back();
  }

  FlowConfig cfg_;
  Rng rng_;
  std::vector<std::pair<OrderId, Live>> live_;
  std::unordered_map<OrderId, std::size_t> pos_;
  std::map<InstrumentId, SessionState> session_;  // ordered: iteration must be deterministic
  std::vector<Command> history_;
  OrderId max_seen_id_ = 0;
  ClientCmdId next_cid_ = 0;
  LogicalTimeNs time_ = 0;
};

}  // namespace agora::testing
