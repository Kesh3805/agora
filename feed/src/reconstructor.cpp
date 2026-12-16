#include "agora/feed/reconstructor.hpp"

#include <iterator>
#include <utility>

#include "agora/core/checked.hpp"

namespace agora::feed {

std::string_view to_string(ApplyError e) noexcept {
  switch (e) {
    case ApplyError::None: return "None";
    case ApplyError::UnknownInstrument: return "UnknownInstrument";
    case ApplyError::UnknownOrder: return "UnknownOrder";
    case ApplyError::DuplicateOrder: return "DuplicateOrder";
    case ApplyError::WrongInstrument: return "WrongInstrument";
    case ApplyError::TooMuchQty: return "TooMuchQty";
    case ApplyError::TooManyOrders: return "TooManyOrders";
    case ApplyError::QtyOverflow: return "QtyOverflow";
    case ApplyError::BadSnapshot: return "BadSnapshot";
  }
  return "?";
}

// `replaces`: another order leaves next, so the bound is not exceeded.
ApplyError Reconstructor::add(InstrumentId instrument, OrderId id, Side side, Price price, Qty qty, bool replaces) {
  if (orders_.contains(id)) return ApplyError::DuplicateOrder;
  if (!replaces && orders_.size() >= max_orders_) return ApplyError::TooManyOrders;
  Book& book = books_.at(instrument);
  Levels& levels = side == Side::Buy ? book.bids : book.asks;
  const auto found = levels.find(price);
  Qty total = qty;
  if (found != levels.end() && !checked::add(found->second.total, qty, total)) return ApplyError::QtyOverflow;
  Level& level = found != levels.end() ? found->second : levels[price];
  level.total = total;
  level.queue.push_back({id, qty});
  orders_.emplace(id, Where{instrument, side, price, std::prev(level.queue.end())});
  return ApplyError::None;
}

// Pre: qty <= what is open. Removes the order, and its level, when empty.
void Reconstructor::take(std::unordered_map<OrderId, Where>::iterator it, Qty qty) {
  const Where w = it->second;
  Book& book = books_.at(w.instrument);
  Levels& levels = w.side == Side::Buy ? book.bids : book.asks;
  const auto level = levels.find(w.price);
  level->second.total -= qty;
  w.at->qty -= qty;
  if (w.at->qty > 0) return;
  level->second.queue.erase(w.at);
  if (level->second.queue.empty()) levels.erase(level);
  orders_.erase(it);
}

ApplyError Reconstructor::apply(const MdEvent& e) {
  if (e.kind == MdKind::List) {
    if (const auto [it, is_new] = books_.try_emplace(e.instrument); is_new) it->second.session = e.session;
    return ApplyError::None;
  }
  const auto book = books_.find(e.instrument);
  if (book == books_.end()) return ApplyError::UnknownInstrument;
  if (e.kind == MdKind::Trade) return ApplyError::None;
  if (e.kind == MdKind::Status) {
    book->second.session = e.session;
    return ApplyError::None;
  }
  if (e.kind == MdKind::Add) return add(e.instrument, e.order, e.side, e.price, e.qty, false);

  const auto it = orders_.find(e.order);
  if (it == orders_.end()) return ApplyError::UnknownOrder;
  const Where w = it->second;
  if (w.instrument != e.instrument) return ApplyError::WrongInstrument;
  const Qty open = w.at->qty;
  if (e.kind == MdKind::Delete) {
    take(it, open);
  } else if (e.kind == MdKind::Replace) {
    // The new order first, so that a refusal leaves the old one in place. A
    // level total that overflows only while both rest is refused as well.
    if (const ApplyError err = add(e.instrument, e.new_order, w.side, e.price, e.qty, true); err != ApplyError::None)
      return err;
    take(orders_.find(e.order), open);
  } else {  // Execute, ExecuteAt, Reduce
    if (e.qty > open) return ApplyError::TooMuchQty;
    take(it, e.qty);
  }
  return ApplyError::None;
}

ApplyError Reconstructor::restore(const std::vector<InstrumentImage>& images) {
  Reconstructor fresh(max_orders_);
  for (const InstrumentImage& in : images) {
    if (!is_valid(in.session) || fresh.books_.contains(in.instrument)) return ApplyError::BadSnapshot;
    fresh.add_instrument(in.instrument, in.session);
    for (const Side side : {Side::Buy, Side::Sell}) {
      const auto& levels = side == Side::Buy ? in.book.bids : in.book.asks;
      for (std::size_t i = 0; i < levels.size(); ++i) {
        const SnapshotLevel& l = levels[i];
        if (l.orders.empty()) return ApplyError::BadSnapshot;
        if (i > 0 && (side == Side::Buy ? l.price >= levels[i - 1].price : l.price <= levels[i - 1].price))
          return ApplyError::BadSnapshot;
        for (const SnapshotOrder& o : l.orders) {
          if (o.id == kNoOrder || o.qty <= 0) return ApplyError::BadSnapshot;
          const ApplyError err = fresh.add(in.instrument, o.id, side, l.price, o.qty, false);
          if (err == ApplyError::DuplicateOrder) return ApplyError::BadSnapshot;
          if (err != ApplyError::None) return err;
        }
        const Book& b = fresh.books_.at(in.instrument);
        if ((side == Side::Buy ? b.bids : b.asks).at(l.price).total != l.total_qty) return ApplyError::BadSnapshot;
      }
    }
  }
  *this = std::move(fresh);
  return ApplyError::None;
}

std::optional<BookSnapshot> Reconstructor::snapshot(InstrumentId id) const {
  const auto it = books_.find(id);
  if (it == books_.end()) return std::nullopt;
  const auto image = [](Price price, const Level& level) {
    SnapshotLevel l{price, level.total, {}};
    for (const Resting& r : level.queue) l.orders.push_back({r.id, 0, r.qty});
    return l;
  };
  BookSnapshot s;
  for (auto l = it->second.bids.rbegin(); l != it->second.bids.rend(); ++l) s.bids.push_back(image(l->first, l->second));
  for (const auto& [price, level] : it->second.asks) s.asks.push_back(image(price, level));
  return s;
}

std::optional<SessionState> Reconstructor::session(InstrumentId id) const {
  const auto it = books_.find(id);
  if (it == books_.end()) return std::nullopt;
  return it->second.session;
}

}  // namespace agora::feed
