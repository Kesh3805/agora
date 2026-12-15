#pragma once
// PoolBook<Levels>: the optimized order-book family (PRD FR-EX-03 variants 1-3).
//
//   storage   : OrderPool — fixed array of OrderNode, generation-checked handles
//   FIFO      : intrusive doubly-linked list per price level (prev/next slot indices)
//   id lookup : FixedHashMap<OrderId, Handle> — O(1) cancel, no list scan
//   prices    : Levels = DenseLevels (bitmap over the whole band) or
//               SparseLevels (sorted vector, best at the back)
//
// After construction no operation allocates (except snapshot(), which builds
// a result for callers off the hot path). Capacity exhaustion is impossible
// here by contract: the venue refuses GTC admission when the book is full, so
// a failed allocation is a broken invariant and throws std::logic_error.
//
// This file shares NO matching code with reference/ (ADR-0004). It also takes
// a different route on purpose: FOK preflight sums per-level aggregates
// rather than walking orders, and snapshots report the maintained aggregate
// rather than recomputing it — so a stale aggregate shows up as a divergence.

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "agora/book/order_pool.hpp"
#include "agora/book/price_levels.hpp"
#include "agora/core/fixed_hash_map.hpp"
#include "agora/venue/order_book.hpp"

namespace agora::book {

// kNil is never a real slot index, so it can mark an empty id-map slot.
struct NilHandle {
  static constexpr Handle marker() noexcept { return Handle{kNil, 0}; }
  static constexpr bool is(const Handle& h) noexcept { return h.index == kNil; }
};
// Order id -> handle. 16-byte slots, at most 1/4 full (ADR-0008 amendment).
using OrderIdMap = FixedHashMap<OrderId, Handle, Mix64, NilHandle, 4>;

template <class Levels>
class PoolBook {
 public:
  static SpecError supports(const InstrumentSpec& s) noexcept { return Levels::supports(s); }

  explicit PoolBook(const InstrumentSpec& s)
      : spec_(s), pool_(s.max_resting_orders), ids_(s.max_resting_orders), bids_(s, Side::Buy), asks_(s, Side::Sell) {
    scratch_.reserve(s.max_resting_orders);
  }

  std::size_t resting_count() const noexcept { return ids_.size(); }
  std::optional<Price> best_bid() const { return bids_.best(); }
  std::optional<Price> best_ask() const { return asks_.best(); }

  std::optional<OrderView> find(OrderId id) const {
    const OrderNode* n = node_of(id);
    if (!n) return std::nullopt;
    return OrderView{n->id, n->source, n->side, n->price, n->remaining};
  }

  void submit(OrderId id, SourceId src, Side side, Price limit, Qty qty, TimeInForce tif, CancelReason residual,
              EventEmitter& em) {
    if (ids_.find(id) != nullptr) throw std::logic_error("PoolBook::submit: duplicate order id");
    if (tif == TimeInForce::GTC && ids_.size() >= spec_.max_resting_orders)
      throw std::logic_error("PoolBook::submit: capacity precondition violated");
    Levels& opposite = side == Side::Buy ? asks_ : bids_;
    if (tif == TimeInForce::FOK && liquidity(opposite, side, limit, qty) < qty) {
      em.canceled(id, side, limit, qty, residual);
      return;
    }
    const Qty left = sweep(opposite, id, side, limit, qty, em);
    if (left == 0) {
      em.filled(id, side);
      return;
    }
    if (tif == TimeInForce::GTC) {
      rest(id, src, side, limit, left);
      em.rested(id, side, limit, left);
    } else {
      em.canceled(id, side, limit, left, residual);
    }
  }

  void cancel(OrderId id, EventEmitter& em) {
    const OrderNode o = take(id);
    em.canceled(o.id, o.side, o.price, o.remaining, CancelReason::UserRequested);
  }

  void replace(OrderId old_id, OrderId new_id, Price new_price, Qty new_qty, EventEmitter& em) {
    const OrderNode o = take(old_id);
    em.replaced(o.id, new_id, o.side, new_price, o.remaining, new_qty);
    submit(new_id, o.source, o.side, new_price, new_qty, TimeInForce::GTC, CancelReason::None, em);
  }

  void expire_all(EventEmitter& em) {
    scratch_.clear();  // reserved to capacity: no allocation
    ids_.for_each([&](OrderId id, const Handle&) { scratch_.push_back(id); });
    std::sort(scratch_.begin(), scratch_.end());  // contract: ascending order id
    for (OrderId id : scratch_) {
      const OrderNode o = take(id);
      em.canceled(o.id, o.side, o.price, o.remaining, CancelReason::SessionEnd);
    }
  }

  BookSnapshot snapshot() const {
    BookSnapshot s;
    snapshot_side(bids_, s.bids);
    snapshot_side(asks_, s.asks);
    return s;
  }

  std::size_t memory_bytes() const noexcept {
    return pool_.memory_bytes() + ids_.memory_bytes() + bids_.memory_bytes() + asks_.memory_bytes() +
           scratch_.capacity() * sizeof(OrderId);
  }

  // Bounded handle validation, exposed for tests of stale-handle rejection.
  bool handle_resolves(Handle h, OrderId expected) const {
    const OrderNode* n = pool_.get(h);
    return n != nullptr && n->id == expected;
  }
  std::optional<Handle> handle_of(OrderId id) const {
    const Handle* h = ids_.find(id);
    return h ? std::optional<Handle>(*h) : std::nullopt;
  }

  std::string check_invariants() const {
    std::string err;
    std::size_t counted = 0;
    auto check_side = [&](const Levels& lv, Side side) {
      std::optional<Price> prev_price;
      lv.for_each_from_best([&](Price p, const Level& l) {
        const std::string at = " at level " + std::to_string(p);
        if (prev_price && !(side == Side::Buy ? *prev_price > p : *prev_price < p)) {
          err = "levels out of priority order" + at;
          return false;
        }
        prev_price = p;
        if (p < spec_.min_price || p > spec_.max_price) { err = "level outside price band" + at; return false; }
        if (l.count == 0 || l.head == kNil || l.tail == kNil) { err = "empty level still indexed" + at; return false; }
        Qty sum = 0;
        std::uint32_t n = 0, prev = kNil;
        for (std::uint32_t idx = l.head; idx != kNil; idx = pool_.at(idx).next) {
          if (idx >= pool_.capacity()) { err = "link out of range" + at; return false; }
          const OrderNode& o = pool_.at(idx);
          if (!o.live) { err = "dead node linked" + at; return false; }
          if (o.prev != prev) { err = "broken back link" + at; return false; }
          if (o.side != side || o.price != p) { err = "node side/price mismatch" + at; return false; }
          if (o.remaining <= 0 || o.remaining > spec_.max_order_qty) { err = "bad remaining" + at; return false; }
          const Handle* h = ids_.find(o.id);
          if (!h || h->index != idx || h->generation != o.generation) { err = "id map disagrees with node" + at; return false; }
          sum += o.remaining;
          prev = idx;
          if (++n > l.count) { err = "FIFO longer than count (cycle?)" + at; return false; }
        }
        if (prev != l.tail) { err = "tail mismatch" + at; return false; }
        if (n != l.count) { err = "count mismatch" + at; return false; }
        if (sum != l.total) { err = "aggregate mismatch" + at; return false; }
        counted += n;
        return true;
      });
    };
    check_side(bids_, Side::Buy);
    if (!err.empty()) return err;
    check_side(asks_, Side::Sell);
    if (!err.empty()) return err;
    // An occupied level missing from the index would leave its orders uncounted.
    if (counted != ids_.size()) return "id map size != orders reachable from the price index";
    if (pool_.in_use() != ids_.size()) return "pool slots in use != resting orders (leak?)";
    if (ids_.size() > spec_.max_resting_orders) return "capacity exceeded";
    const auto bb = bids_.best(), ba = asks_.best();
    if (bb && ba && *bb >= *ba) return "book crossed";
    return {};
  }

 private:
  static bool acceptable(Side taker, Price resting, Price limit) noexcept {
    return taker == Side::Buy ? resting <= limit : resting >= limit;
  }
  Levels& side_levels(Side s) noexcept { return s == Side::Buy ? bids_ : asks_; }

  const OrderNode* node_of(OrderId id) const {
    const Handle* h = ids_.find(id);
    if (!h) return nullptr;
    const OrderNode* n = pool_.get(*h);
    return (n && n->id == id) ? n : nullptr;
  }

  Qty liquidity(const Levels& opposite, Side side, Price limit, Qty needed) const {
    Qty sum = 0;
    opposite.for_each_from_best([&](Price p, const Level& l) {
      if (!acceptable(side, p, limit)) return false;
      sum += l.total;  // per-level aggregate: O(levels), not O(orders)
      return sum < needed;
    });
    return sum;
  }

  Qty sweep(Levels& opposite, OrderId taker, Side side, Price limit, Qty qty, EventEmitter& em) {
    while (qty > 0) {
      const std::optional<Price> best = opposite.best();
      if (!best || !acceptable(side, *best, limit)) break;
      const Price px = *best;
      Level& lvl = *opposite.find(px);
      while (qty > 0 && lvl.head != kNil) {
        const std::uint32_t idx = lvl.head;
        OrderNode& m = pool_.at(idx);
        const Qty fill = std::min(qty, m.remaining);
        qty -= fill;
        m.remaining -= fill;
        lvl.total -= fill;
        em.trade(taker, m.id, m.source, side, px, fill, qty, m.remaining);
        if (m.remaining == 0) {
          em.filled(m.id, m.side);
          lvl.head = m.next;
          if (lvl.head == kNil)
            lvl.tail = kNil;
          else
            pool_.at(lvl.head).prev = kNil;
          --lvl.count;
          ids_.erase(m.id);
          pool_.release(idx);
        }
      }
      if (lvl.count == 0) opposite.remove(px);
    }
    return qty;
  }

  void rest(OrderId id, SourceId src, Side side, Price px, Qty qty) {
    const std::optional<Handle> h = pool_.allocate();
    if (!h) throw std::logic_error("PoolBook: pool exhausted despite capacity precondition");
    OrderNode& n = pool_.at(h->index);
    n.id = id;
    n.price = px;
    n.remaining = qty;
    n.source = src;
    n.side = side;
    if (!ids_.insert(id, *h)) throw std::logic_error("PoolBook: id map refused insert");
    Level& lvl = side_levels(side).get_or_create(px);
    n.prev = lvl.tail;
    n.next = kNil;
    if (lvl.tail != kNil)
      pool_.at(lvl.tail).next = h->index;
    else
      lvl.head = h->index;
    lvl.tail = h->index;
    ++lvl.count;
    lvl.total += qty;
  }

  // Unlinks a resting order and frees its slot; returns a copy of the node.
  OrderNode take(OrderId id) {
    const Handle* h = ids_.find(id);
    if (!h) throw std::logic_error("PoolBook: unknown order");
    OrderNode* n = pool_.get(*h);
    if (!n || n->id != id) throw std::logic_error("PoolBook: stale handle in id map");
    const OrderNode copy = *n;
    const std::uint32_t idx = h->index;  // read before erase: erase may move map slots
    Levels& lv = side_levels(copy.side);
    Level* lvl = lv.find(copy.price);
    if (!lvl) throw std::logic_error("PoolBook: order's level missing");
    if (copy.prev != kNil) pool_.at(copy.prev).next = copy.next; else lvl->head = copy.next;
    if (copy.next != kNil) pool_.at(copy.next).prev = copy.prev; else lvl->tail = copy.prev;
    --lvl->count;
    lvl->total -= copy.remaining;
    ids_.erase(id);
    pool_.release(idx);
    if (lvl->count == 0) lv.remove(copy.price);
    return copy;
  }

  void snapshot_side(const Levels& lv, std::vector<SnapshotLevel>& out) const {
    lv.for_each_from_best([&](Price p, const Level& l) {
      SnapshotLevel s;
      s.price = p;
      s.total_qty = l.total;  // maintained aggregate, deliberately not recomputed
      for (std::uint32_t idx = l.head; idx != kNil; idx = pool_.at(idx).next) {
        const OrderNode& o = pool_.at(idx);
        s.orders.push_back(SnapshotOrder{o.id, o.source, o.remaining});
      }
      out.push_back(std::move(s));
      return true;
    });
  }

  InstrumentSpec spec_;
  OrderPool pool_;
  OrderIdMap ids_;
  Levels bids_;
  Levels asks_;
  std::vector<OrderId> scratch_;  // expire_all ordering, reserved at construction
};

using PoolSparseBook = PoolBook<SparseLevels>;
using PoolDenseBook = PoolBook<DenseLevels>;
using PoolHashedBook = PoolBook<HashedLevels>;
static_assert(OrderBook<PoolSparseBook>);
static_assert(OrderBook<PoolHashedBook>);
static_assert(OrderBook<PoolDenseBook>);

}  // namespace agora::book
