#include "agora/reference/ref_book.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace agora::reference {

namespace {
// True if a resting price on the opposite side is acceptable to the taker.
bool acceptable(Side taker_side, Price resting, Price limit) noexcept {
  return taker_side == Side::Buy ? resting <= limit : resting >= limit;
}
}  // namespace

RefBook::RefBook(const InstrumentSpec& spec) : spec_(spec) {}

std::optional<Price> RefBook::best_bid() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.begin()->first;
}

std::optional<Price> RefBook::best_ask() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.begin()->first;
}

std::optional<OrderView> RefBook::find(OrderId id) const {
  auto it = index_.find(id);
  if (it == index_.end()) return std::nullopt;
  const Locator loc = it->second;
  const Queue& q = loc.side == Side::Buy ? bids_.at(loc.price) : asks_.at(loc.price);
  for (const RefOrder& o : q)
    if (o.id == id) return OrderView{o.id, o.source, o.side, o.price, o.remaining};
  throw std::logic_error("RefBook index points at a level that lacks the order");
}

template <class Levels>
Qty RefBook::available(const Levels& opposite, Side taker_side, Price limit, Qty needed) {
  Qty sum = 0;
  for (const auto& [price, queue] : opposite) {
    if (!acceptable(taker_side, price, limit)) break;
    for (const RefOrder& o : queue) {
      sum += o.remaining;  // bounded by capacity * max_qty, proven to fit at registration
      if (sum >= needed) return sum;
    }
  }
  return sum;
}

template <class Levels>
Qty RefBook::match_against(Levels& opposite, OrderId taker, Side taker_side, Price limit, Qty qty,
                           EventEmitter& em) {
  Qty remaining = qty;
  while (remaining > 0 && !opposite.empty()) {
    auto level = opposite.begin();  // best opposite price
    const Price price = level->first;
    if (!acceptable(taker_side, price, limit)) break;
    Queue& queue = level->second;
    while (remaining > 0 && !queue.empty()) {
      RefOrder& maker = queue.front();  // FIFO: oldest order at this price first
      const Qty fill = std::min(remaining, maker.remaining);
      remaining -= fill;
      maker.remaining -= fill;
      // Maker-price execution: the trade prints at the resting order's price.
      em.trade(taker, maker.id, maker.source, taker_side, price, fill, remaining, maker.remaining);
      if (maker.remaining == 0) {
        em.filled(maker.id, maker.side);
        index_.erase(maker.id);
        queue.pop_front();
      }
    }
    if (queue.empty()) opposite.erase(level);
  }
  return remaining;
}

void RefBook::rest(const RefOrder& o) {
  if (o.side == Side::Buy)
    bids_[o.price].push_back(o);
  else
    asks_[o.price].push_back(o);
  index_.emplace(o.id, Locator{o.side, o.price});
}

void RefBook::submit(OrderId id, SourceId src, Side side, Price limit, Qty qty, TimeInForce tif,
                     CancelReason residual, EventEmitter& em) {
  if (index_.count(id) != 0) throw std::logic_error("RefBook::submit: duplicate order id");
  if (tif == TimeInForce::GTC && index_.size() >= spec_.max_resting_orders)
    throw std::logic_error("RefBook::submit: capacity precondition violated");

  if (tif == TimeInForce::FOK) {
    const Qty avail = side == Side::Buy ? available(asks_, side, limit, qty) : available(bids_, side, limit, qty);
    if (avail < qty) {
      em.canceled(id, side, limit, qty, residual);  // all-or-nothing: nothing executes
      return;
    }
  }

  const Qty left = side == Side::Buy ? match_against(asks_, id, side, limit, qty, em)
                                     : match_against(bids_, id, side, limit, qty, em);
  if (left == 0) {
    em.filled(id, side);
    return;
  }
  if (tif == TimeInForce::GTC) {
    rest(RefOrder{id, src, side, limit, left});
    em.rested(id, side, limit, left);
  } else {
    em.canceled(id, side, limit, left, residual);
  }
}

RefBook::RefOrder RefBook::remove(OrderId id) {
  auto it = index_.find(id);
  if (it == index_.end()) throw std::logic_error("RefBook::remove: unknown order");
  const Locator loc = it->second;
  index_.erase(it);
  auto erase_from = [&](auto& levels) {
    auto level = levels.find(loc.price);
    if (level == levels.end()) throw std::logic_error("RefBook::remove: missing level");
    Queue& q = level->second;
    auto pos = std::find_if(q.begin(), q.end(), [&](const RefOrder& o) { return o.id == id; });
    if (pos == q.end()) throw std::logic_error("RefBook::remove: order not in level");
    RefOrder copy = *pos;
    q.erase(pos);
    if (q.empty()) levels.erase(level);
    return copy;
  };
  return loc.side == Side::Buy ? erase_from(bids_) : erase_from(asks_);
}

void RefBook::cancel(OrderId id, EventEmitter& em) {
  const RefOrder o = remove(id);
  em.canceled(o.id, o.side, o.price, o.remaining, CancelReason::UserRequested);
}

void RefBook::replace(OrderId old_id, OrderId new_id, Price new_price, Qty new_qty, EventEmitter& em) {
  const RefOrder old = remove(old_id);
  em.replaced(old.id, new_id, old.side, new_price, old.remaining, new_qty);
  // The replacement is a brand-new GTC order: new identity, new time priority,
  // and it may trade if the new price crosses. A slot was just freed, so the
  // capacity precondition holds.
  submit(new_id, old.source, old.side, new_price, new_qty, TimeInForce::GTC, CancelReason::None, em);
}

void RefBook::expire_all(EventEmitter& em) {
  std::vector<OrderId> ids;
  ids.reserve(index_.size());
  for (const auto& [id, loc] : index_) ids.push_back(id);  // std::map: ascending id
  for (OrderId id : ids) {
    const RefOrder o = remove(id);
    em.canceled(o.id, o.side, o.price, o.remaining, CancelReason::SessionEnd);
  }
}

template <class Levels>
void RefBook::snapshot_side(const Levels& levels, std::vector<SnapshotLevel>& out) {
  for (const auto& [price, queue] : levels) {
    SnapshotLevel l;
    l.price = price;
    for (const RefOrder& o : queue) {
      l.orders.push_back(SnapshotOrder{o.id, o.source, o.remaining});
      l.total_qty += o.remaining;
    }
    out.push_back(std::move(l));
  }
}

BookSnapshot RefBook::snapshot() const {
  BookSnapshot s;
  snapshot_side(bids_, s.bids);
  snapshot_side(asks_, s.asks);
  return s;
}

std::string RefBook::check_invariants() const {
  std::size_t counted = 0;
  std::set<OrderId> seen;
  auto check = [&](const auto& levels, Side side) -> std::string {
    for (const auto& [price, queue] : levels) {
      if (queue.empty()) return "empty level at " + std::to_string(price);
      if (price < spec_.min_price || price > spec_.max_price) return "level outside price band";
      for (const RefOrder& o : queue) {
        ++counted;
        if (!seen.insert(o.id).second) return "duplicate order id o" + std::to_string(o.id);
        if (o.side != side) return "order on wrong side o" + std::to_string(o.id);
        if (o.price != price) return "order price != level price o" + std::to_string(o.id);
        if (o.remaining <= 0 || o.remaining > spec_.max_order_qty) return "bad remaining o" + std::to_string(o.id);
        auto it = index_.find(o.id);
        if (it == index_.end()) return "order missing from index o" + std::to_string(o.id);
        if (it->second.side != side || it->second.price != price) return "stale index entry o" + std::to_string(o.id);
      }
    }
    return {};
  };
  if (auto e = check(bids_, Side::Buy); !e.empty()) return e;
  if (auto e = check(asks_, Side::Sell); !e.empty()) return e;
  if (counted != index_.size()) return "index size != orders in levels";
  if (index_.size() > spec_.max_resting_orders) return "capacity exceeded";
  if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first) return "book crossed";
  return {};
}

}  // namespace agora::reference
