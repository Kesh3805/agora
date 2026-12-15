#pragma once
// RefBook: the reference oracle order book (PRD FR-EX-03).
//
// Deliberately boring: std::map of price -> std::list FIFO, plus a
// std::map index from OrderId to (side, price). Cancel does a linear scan of
// one level. Every structure is a standard container whose behaviour a
// reviewer can predict without reading our code. It is NOT tuned and must
// never share matching code with optimized variants (M2).

#include <functional>
#include <list>
#include <map>
#include <optional>
#include <string>

#include "agora/venue/order_book.hpp"

namespace agora::reference {

class RefBook {
 public:
  static SpecError supports(const InstrumentSpec&) noexcept { return SpecError::None; }
  explicit RefBook(const InstrumentSpec& spec);

  std::size_t resting_count() const noexcept { return index_.size(); }
  std::optional<Price> best_bid() const;
  std::optional<Price> best_ask() const;
  std::optional<OrderView> find(OrderId id) const;

  void submit(OrderId id, SourceId src, Side side, Price limit, Qty qty, TimeInForce tif, CancelReason residual,
              EventEmitter& em);
  void cancel(OrderId id, EventEmitter& em);
  void replace(OrderId old_id, OrderId new_id, Price new_price, Qty new_qty, EventEmitter& em);
  void expire_all(EventEmitter& em);

  BookSnapshot snapshot() const;
  std::string check_invariants() const;

 private:
  struct RefOrder {
    OrderId id;
    SourceId source;
    Side side;
    Price price;
    Qty remaining;
  };
  using Queue = std::list<RefOrder>;
  using BidLevels = std::map<Price, Queue, std::greater<Price>>;  // begin() = highest bid
  using AskLevels = std::map<Price, Queue, std::less<Price>>;     // begin() = lowest ask
  struct Locator {
    Side side;
    Price price;
  };

  template <class Levels>
  Qty match_against(Levels& opposite, OrderId taker, Side taker_side, Price limit, Qty qty, EventEmitter& em);
  template <class Levels>
  static Qty available(const Levels& opposite, Side taker_side, Price limit, Qty needed);
  template <class Levels>
  static void snapshot_side(const Levels& levels, std::vector<SnapshotLevel>& out);
  // Removes a resting order; returns a copy of it.
  RefOrder remove(OrderId id);
  void rest(const RefOrder& o);

  InstrumentSpec spec_;
  BidLevels bids_;
  AskLevels asks_;
  std::map<OrderId, Locator> index_;
};

static_assert(OrderBook<RefBook>);

}  // namespace agora::reference
