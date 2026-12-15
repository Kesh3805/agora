#pragma once
// EventAuditor: an independent conservation and lifecycle checker that reads
// ONLY the event stream (never a book's internals) and then cross-checks its
// view of open orders against a canonical snapshot.
//
// This matters because the reference book and an optimized book could share
// a conceptual bug; an auditor deriving state from first principles
// (accepted = executed + canceled + replaced-out + open) is a third,
// differently-shaped opinion.
//
// It also keeps its own price-time ordered view of resting orders, so it
// independently checks matching itself:
//   * every trade hits the best-priced, earliest-rested opposite order;
//   * an order only rests / has its residual canceled when nothing
//     acceptable remains on the opposite side (matching was exhaustive);
//   * an FOK is canceled only if acceptable liquidity was insufficient,
//     and then with zero executions;
//   * only GTC orders rest.
// What it cannot check: venue validation rules (it trusts accepted fields).

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "agora/core/event.hpp"
#include "agora/core/snapshot.hpp"

namespace agora {

class EventAuditor {
 public:
  void on_event(const Event& e);
  // Checks open orders for `instrument` against `snap` (ids, sides, prices,
  // remaining quantities and per-level FIFO order by priority sequence).
  void verify_snapshot(InstrumentId instrument, const BookSnapshot& snap);
  // Checks every terminal order satisfies the conservation identity.
  void verify_terminal_conservation();

  bool ok() const noexcept { return errors_.empty(); }
  const std::vector<std::string>& errors() const noexcept { return errors_; }

  std::uint64_t trades() const noexcept { return trades_; }
  Qty traded_qty() const noexcept { return traded_qty_; }
  std::size_t open_orders() const noexcept;

 private:
  enum class State : std::uint8_t { Live, Resting, Filled, Canceled, Replaced };
  struct Order {
    InstrumentId instrument{};
    SourceId source{};
    Side side{};
    Price limit{};
    Qty accepted{};
    Qty executed{};
    Qty canceled{};
    Qty replaced_out{};
    TimeInForce tif{};
    State state{State::Live};
    std::uint64_t priority{};  // order in which it began resting
  };
  struct RestKey {
    Price price;
    std::uint64_t priority;
    OrderId id;
  };
  struct BidFirst {  // highest price, then earliest priority
    bool operator()(const RestKey& a, const RestKey& b) const noexcept {
      return a.price != b.price ? a.price > b.price : a.priority < b.priority;
    }
  };
  struct AskFirst {  // lowest price, then earliest priority
    bool operator()(const RestKey& a, const RestKey& b) const noexcept {
      return a.price != b.price ? a.price < b.price : a.priority < b.priority;
    }
  };
  Qty remaining(const Order& o) const noexcept { return o.accepted - o.executed - o.canceled - o.replaced_out; }
  Order* find(OrderId id, const Event& e, const char* what);
  void unrest(OrderId id, const Order& o);
  // Best opposite resting order for a taker on `taker_side`.
  std::optional<RestKey> best_opposite(InstrumentId inst, Side taker_side) const;
  // Opposite quantity acceptable to `limit`, summed in priority order.
  Qty acceptable_liquidity(InstrumentId inst, Side taker_side, Price limit) const;
  static bool acceptable(Side taker_side, Price resting, Price limit) noexcept {
    return taker_side == Side::Buy ? resting <= limit : resting >= limit;
  }
  void fail(const Event& e, const std::string& msg);

  std::map<OrderId, Order> orders_;
  std::set<OrderId> live_;  // incoming orders not yet rested/filled/canceled
  std::map<InstrumentId, std::set<RestKey, BidFirst>> bids_;
  std::map<InstrumentId, std::set<RestKey, AskFirst>> asks_;
  Seq last_event_seq_{0};
  Seq last_ingress_seq_{0};
  ExecId last_exec_id_{0};
  std::uint64_t next_priority_{1};
  std::uint64_t trades_{0};
  Qty traded_qty_{0};
  std::vector<std::string> errors_;
};

}  // namespace agora
