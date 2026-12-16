#pragma once
// The feed's first books, kept as the reference for the fast ones: the obvious
// containers, no tricks. Same interface, checks and order of checks as
// feed::Reconstructor. ADR-0012.

#include <cstddef>
#include <iterator>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "agora/core/checked.hpp"
#include "agora/feed/reconstructor.hpp"

namespace agora::testing {

using namespace feed;

class SimpleBooks {
 public:
  explicit SimpleBooks(std::size_t max_orders) : max_orders_(max_orders) {}
  // orders_ holds iterators into books_: they survive a move, not a copy.
  SimpleBooks(const SimpleBooks&) = delete;
  SimpleBooks& operator=(const SimpleBooks&) = delete;
  SimpleBooks(SimpleBooks&&) = default;
  SimpleBooks& operator=(SimpleBooks&&) = default;

  void add_instrument(InstrumentId id, SessionState initial) { books_[id].session = initial; }

  // On an error nothing has changed. The message contradicts the book, so the
  // caller must not go on applying.
  [[nodiscard]] ApplyError apply(const MdEvent& e);

  using InstrumentImage = feed::Reconstructor::InstrumentImage;
  // Replaces ALL state. On an error the previous state is kept.
  [[nodiscard]] ApplyError restore(const std::vector<InstrumentImage>& images);

  // Order sources are 0. Empty for an unknown instrument.
  std::optional<BookSnapshot> snapshot(InstrumentId id) const;
  std::optional<SessionState> session(InstrumentId id) const;
  std::size_t order_count() const noexcept { return orders_.size(); }

 private:
  struct Resting {
    OrderId id{};
    Qty qty{};
  };
  struct Level {
    Qty total = 0;
    std::list<Resting> queue;  // front trades first
  };
  using Levels = std::map<Price, Level>;
  struct Book {
    Levels bids, asks;
    SessionState session{};
  };
  struct Where {
    InstrumentId instrument{};
    Side side{};
    Price price{};
    std::list<Resting>::iterator at;
  };

  ApplyError add(InstrumentId instrument, OrderId id, Side side, Price price, Qty qty, bool replaces);
  void take(std::unordered_map<OrderId, Where>::iterator it, Qty qty);

  std::size_t max_orders_;
  std::map<InstrumentId, Book> books_;
  std::unordered_map<OrderId, Where> orders_;
};

// `replaces`: another order leaves next, so the bound is not exceeded.
inline ApplyError SimpleBooks::add(InstrumentId instrument, OrderId id, Side side, Price price, Qty qty, bool replaces) {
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
inline void SimpleBooks::take(std::unordered_map<OrderId, Where>::iterator it, Qty qty) {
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

inline ApplyError SimpleBooks::apply(const MdEvent& e) {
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

inline ApplyError SimpleBooks::restore(const std::vector<InstrumentImage>& images) {
  SimpleBooks fresh(max_orders_);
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

inline std::optional<BookSnapshot> SimpleBooks::snapshot(InstrumentId id) const {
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

inline std::optional<SessionState> SimpleBooks::session(InstrumentId id) const {
  const auto it = books_.find(id);
  if (it == books_.end()) return std::nullopt;
  return it->second.session;
}

}  // namespace agora::testing
