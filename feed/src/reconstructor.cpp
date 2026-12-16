#include "agora/feed/reconstructor.hpp"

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

namespace {

// A position to write to: a freed one if there is one.
template <class T>
std::uint32_t take_slot(std::vector<T>& items, std::vector<std::uint32_t>& free) {
  if (free.empty()) {
    items.emplace_back();
    return static_cast<std::uint32_t>(items.size() - 1);
  }
  const std::uint32_t at = free.back();
  free.pop_back();
  return at;
}

}  // namespace

// `replaces`: another order leaves next, so the bound is not exceeded.
ApplyError Reconstructor::add(Book& book, InstrumentId instrument, OrderId id, Side side, Price price, Qty qty,
                              bool replaces) {
  if (find(id) != kNone) return ApplyError::DuplicateOrder;
  if (!replaces && index_.size() >= max_orders_) return ApplyError::TooManyOrders;
  PriceLadder& ladder = side == Side::Buy ? book.bids : book.asks;
  const PriceLadder::Place place = ladder.find(key(side, price));
  std::uint32_t l = place.value;
  if (l == kNone) {
    l = take_slot(levels_, free_levels_);
    levels_[l] = {qty, price, kNone, kNone, instrument, side};
    ladder.insert(place, key(side, price), l);
  } else if (!checked::add(levels_[l].total, qty, levels_[l].total)) {
    return ApplyError::QtyOverflow;
  }
  const std::uint32_t at = take_slot(orders_, free_orders_);
  Level& level = levels_[l];
  orders_[at] = {id, qty, level.last, kNone, l};
  (level.last == kNone ? level.first : orders_[level.last].next) = at;
  level.last = at;
  index_.insert(id, at);
  return ApplyError::None;
}

// Pre: qty <= what is open. Removes the order, and its level, when empty.
void Reconstructor::take(Book& book, std::uint32_t at, Qty qty) {
  Order& o = orders_[at];
  Level& level = levels_[o.level];
  level.total -= qty;
  o.qty -= qty;
  if (o.qty > 0) return;
  (o.prev == kNone ? level.first : orders_[o.prev].next) = o.next;
  (o.next == kNone ? level.last : orders_[o.next].prev) = o.prev;
  if (level.first == kNone) {
    PriceLadder& ladder = level.side == Side::Buy ? book.bids : book.asks;
    ladder.erase(ladder.find(key(level.side, level.price)));
    free_levels_.push_back(o.level);
  }
  index_.erase(o.id, at);
  free_orders_.push_back(at);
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
  if (e.kind == MdKind::Add) return add(book->second, e.instrument, e.order, e.side, e.price, e.qty, false);

  const std::uint32_t at = find(e.order);
  if (at == kNone) return ApplyError::UnknownOrder;
  const Level& level = levels_[orders_[at].level];
  if (level.instrument != e.instrument) return ApplyError::WrongInstrument;
  const Qty open = orders_[at].qty;
  if (e.kind == MdKind::Delete) {
    take(book->second, at, open);
  } else if (e.kind == MdKind::Replace) {
    // The new order first, so that a refusal leaves the old one in place. A
    // level total that overflows only while both rest is refused as well.
    const ApplyError err = add(book->second, e.instrument, e.new_order, level.side, e.price, e.qty, true);
    if (err != ApplyError::None) return err;
    take(book->second, at, open);
  } else {  // Execute, ExecuteAt, Reduce
    if (e.qty > open) return ApplyError::TooMuchQty;
    take(book->second, at, e.qty);
  }
  return ApplyError::None;
}

// One step of the chain slot -> order -> level -> price block for all events at
// a time, so that the waits overlap.
void Reconstructor::prefetch(std::span<const MdEvent> events) const noexcept {
  std::uint32_t at[kMostAhead];
  const auto on_order = [](const MdEvent& e) {
    return e.kind == MdKind::Execute || e.kind == MdKind::ExecuteAt || e.kind == MdKind::Reduce || e.kind == MdKind::Delete ||
           e.kind == MdKind::Replace;
  };
  for (const MdEvent& e : events) {
    if (e.kind == MdKind::Add || on_order(e)) index_.prefetch(e.order);
    if (e.kind == MdKind::Replace) index_.prefetch(e.new_order);
  }
  const auto ladder = [this](InstrumentId instrument, Side side, Price price) {
    const auto book = books_.find(instrument);
    if (book != books_.end()) (side == Side::Buy ? book->second.bids : book->second.asks).prefetch(key(side, price));
  };
  for (std::size_t i = 0; i < events.size(); ++i) {
    const MdEvent& e = events[i];
    at[i] = on_order(e) ? index_.guess(e.order) : kNone;
    if (at[i] != kNone) __builtin_prefetch(&orders_[at[i]]);
    if (e.kind == MdKind::Add) ladder(e.instrument, e.side, e.price);
  }
  for (std::size_t i = 0; i < events.size(); ++i)
    if (at[i] != kNone) __builtin_prefetch(&levels_[orders_[at[i]].level]);
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (at[i] == kNone) continue;
    const Level& level = levels_[orders_[at[i]].level];
    if (level.first == level.last) ladder(level.instrument, level.side, level.price);  // it may become empty
    if (events[i].kind == MdKind::Replace) ladder(level.instrument, level.side, events[i].price);
  }
}

ApplyError Reconstructor::restore(const std::vector<InstrumentImage>& images) {
  Reconstructor fresh(max_orders_);
  for (const InstrumentImage& in : images) {
    if (!is_valid(in.session) || fresh.books_.contains(in.instrument)) return ApplyError::BadSnapshot;
    fresh.add_instrument(in.instrument, in.session);
    Book& book = fresh.books_.at(in.instrument);
    for (const Side side : {Side::Buy, Side::Sell}) {
      const auto& levels = side == Side::Buy ? in.book.bids : in.book.asks;
      for (std::size_t i = 0; i < levels.size(); ++i) {
        const SnapshotLevel& l = levels[i];
        if (l.orders.empty()) return ApplyError::BadSnapshot;
        if (i > 0 && (side == Side::Buy ? l.price >= levels[i - 1].price : l.price <= levels[i - 1].price))
          return ApplyError::BadSnapshot;
        for (const SnapshotOrder& o : l.orders) {
          if (o.id == kNoOrder || o.qty <= 0) return ApplyError::BadSnapshot;
          const ApplyError err = fresh.add(book, in.instrument, o.id, side, l.price, o.qty, false);
          if (err == ApplyError::DuplicateOrder) return ApplyError::BadSnapshot;
          if (err != ApplyError::None) return err;
        }
        const std::uint32_t level = (side == Side::Buy ? book.bids : book.asks).find(key(side, l.price)).value;
        if (fresh.levels_[level].total != l.total_qty) return ApplyError::BadSnapshot;
      }
    }
  }
  *this = std::move(fresh);
  return ApplyError::None;
}

std::optional<BookSnapshot> Reconstructor::snapshot(InstrumentId id) const {
  const auto it = books_.find(id);
  if (it == books_.end()) return std::nullopt;
  const auto image = [this](const PriceLadder& ladder) {
    std::vector<SnapshotLevel> out;
    ladder.for_each_from_best([&](std::uint32_t l) {
      const Level& level = levels_[l];
      out.push_back({level.price, level.total, {}});
      for (std::uint32_t at = level.first; at != kNone; at = orders_[at].next)
        out.back().orders.push_back({orders_[at].id, 0, orders_[at].qty});
    });
    return out;
  };
  BookSnapshot s;
  s.bids = image(it->second.bids);
  s.asks = image(it->second.asks);
  return s;
}

std::optional<SessionState> Reconstructor::session(InstrumentId id) const {
  const auto it = books_.find(id);
  if (it == books_.end()) return std::nullopt;
  return it->second.session;
}

}  // namespace agora::feed
