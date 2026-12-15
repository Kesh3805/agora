#pragma once
// Exchange<Book>: the single-writer venue state machine (PRD FR-EX-01/02).
//
// One call to process() handles exactly one command, appends its complete
// ordered event list to `out`, and leaves every book uncrossed. Validation
// order is part of the contract (it decides which reject reason wins) and is
// documented in docs/domain/command-event-contract.md §3.

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <vector>

#include "agora/core/checked.hpp"
#include "agora/core/command.hpp"
#include "agora/core/emitter.hpp"
#include "agora/core/fixed_hash_map.hpp"
#include "agora/core/instrument.hpp"
#include "agora/venue/order_book.hpp"

namespace agora {

struct ExchangeConfig {
  // Maximum distinct (source, client_cmd_id) keys remembered for idempotency.
  // Storage is reserved up front (no allocation per command); must be < 2^32.
  std::size_t dedup_capacity = std::size_t{1} << 16;
  // First venue order id; tests set it near the maximum to exercise exhaustion.
  OrderId first_order_id = 1;
};

template <OrderBook Book>
class Exchange {
 public:
  static constexpr OrderId kOrderIdLimit = std::numeric_limits<OrderId>::max();  // never issued

  explicit Exchange(ExchangeConfig cfg = {})
      : cfg_(cfg), dedup_(check_dedup_capacity(cfg.dedup_capacity)), next_order_id_(cfg.first_order_id) {
    dedup_entries_.reserve(cfg.dedup_capacity);
  }

  SpecError add_instrument(const InstrumentSpec& spec) {
    if (const SpecError e = validate(spec); e != SpecError::None) return e;
    if (const SpecError e = Book::supports(spec); e != SpecError::None) return e;
    if (venues_.count(spec.id) != 0) return SpecError::DuplicateInstrument;
    venues_.try_emplace(spec.id, spec);
    return SpecError::None;
  }

  void process(const Command& cmd, std::vector<Event>& out) {
    const Seq ingress = next_ingress_++;
    EventEmitter em(out, next_event_seq_, next_exec_id_,
                    Envelope{ingress, cmd.time, cmd.instrument, cmd.source, cmd.client_cmd_id});
    const OrderId target = (cmd.type == CommandType::Cancel || cmd.type == CommandType::Replace) ? cmd.order_id
                                                                                                  : kNoOrder;
    // 1. Idempotency. Every command that reaches the venue consumes its
    //    (source, client_cmd_id), whatever its outcome.
    const DedupKey key{cmd.source, cmd.client_cmd_id};
    if (const std::uint32_t* idx = dedup_.find(key)) {
      const DedupEntry& prior = dedup_entries_[*idx];
      if (same_payload(prior.command(cmd.source, cmd.client_cmd_id), cmd))
        em.duplicate_ack(prior.ingress_seq);
      else
        em.rejected(RejectReason::DuplicateConflict, target);
      return;
    }
    if (dedup_entries_.size() >= cfg_.dedup_capacity) {
      em.rejected(RejectReason::DedupCapacityExhausted, target);  // not recorded
      return;
    }
    dedup_.insert(key, static_cast<std::uint32_t>(dedup_entries_.size()));
    dedup_entries_.push_back(DedupEntry::of(cmd, ingress));

    // 2. Command type and instrument.
    if (!is_valid(cmd.type)) {
      em.rejected(RejectReason::InvalidCommandType, kNoOrder);
      return;
    }
    auto vit = venues_.find(cmd.instrument);
    if (vit == venues_.end()) {
      em.rejected(RejectReason::UnknownInstrument, target);
      return;
    }
    Venue& v = vit->second;
    switch (cmd.type) {
      case CommandType::NewOrder: return new_order(v, cmd, em);
      case CommandType::Cancel: return cancel(v, cmd, em);
      case CommandType::Replace: return replace(v, cmd, em);
      case CommandType::SetSession: return set_session(v, cmd, em);
    }
  }

  const Book* book(InstrumentId id) const {
    auto it = venues_.find(id);
    return it == venues_.end() ? nullptr : &it->second.book;
  }
  std::optional<SessionState> session(InstrumentId id) const {
    auto it = venues_.find(id);
    if (it == venues_.end()) return std::nullopt;
    return it->second.session;
  }
  std::vector<InstrumentId> instruments() const {
    std::vector<InstrumentId> ids;
    for (const auto& [id, v] : venues_) ids.push_back(id);
    return ids;
  }
  Seq commands_processed() const noexcept { return next_ingress_ - 1; }
  Seq events_emitted() const noexcept { return next_event_seq_ - 1; }
  std::size_t dedup_size() const noexcept { return dedup_entries_.size(); }

 private:
  struct Venue {
    explicit Venue(const InstrumentSpec& s) : spec(s), book(s), session(s.initial_session) {}
    InstrumentSpec spec;
    Book book;
    SessionState session;
  };
  struct DedupKey {
    SourceId source;
    ClientCmdId id;
    bool operator==(const DedupKey&) const = default;
  };
  struct DedupKeyHash {
    std::size_t operator()(const DedupKey& k) const noexcept {
      std::uint64_t z = k.id ^ (static_cast<std::uint64_t>(k.source) * 0x9E3779B97F4A7C15ull);
      z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
      z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
      return static_cast<std::size_t>(z ^ (z >> 31));
    }
  };
  // Everything same_payload() can read, packed: 48 bytes instead of 80. Source
  // and client id are the table key; logical time is deliberately not part of
  // the payload. Enum fields keep their raw bytes, so malformed commands
  // compare exactly as before. Rebuilding a Command and reusing same_payload()
  // keeps one definition of "same payload".
  struct DedupEntry {
    Price price;
    Qty qty;
    OrderId order_id;
    Seq ingress_seq;
    InstrumentId instrument;
    CommandType type;
    Side side;
    OrderType order_type;
    TimeInForce tif;
    SessionState session;

    static DedupEntry of(const Command& c, Seq ingress) noexcept {
      return {c.price, c.qty, c.order_id, ingress, c.instrument, c.type, c.side, c.order_type, c.tif, c.session};
    }
    Command command(SourceId source, ClientCmdId cid) const noexcept {
      Command c;
      c.type = type;
      c.instrument = instrument;
      c.source = source;
      c.client_cmd_id = cid;
      c.side = side;
      c.order_type = order_type;
      c.tif = tif;
      c.price = price;
      c.qty = qty;
      c.order_id = order_id;
      c.session = session;
      return c;
    }
  };
  static_assert(sizeof(DedupEntry) <= 48, "dedup entry should stay packed");

  static std::size_t check_dedup_capacity(std::size_t n) {
    if (n == 0 || n >= std::numeric_limits<std::uint32_t>::max())
      throw std::invalid_argument("ExchangeConfig::dedup_capacity must be in [1, 2^32 - 1)");
    return n;
  }

  bool price_in_bounds(const Venue& v, Price p) const noexcept {
    return p >= v.spec.min_price && p <= v.spec.max_price;
  }
  bool qty_in_bounds(const Venue& v, Qty q) const noexcept { return q >= 1 && q <= v.spec.max_order_qty; }

  void new_order(Venue& v, const Command& cmd, EventEmitter& em) {
    if (!is_valid(cmd.side)) return em.rejected(RejectReason::InvalidSide, kNoOrder);
    if (!is_valid(cmd.order_type)) return em.rejected(RejectReason::InvalidOrderType, kNoOrder);
    if (!is_valid(cmd.tif)) return em.rejected(RejectReason::InvalidTif, kNoOrder);
    if (v.session != SessionState::Continuous) return em.rejected(RejectReason::SessionClosed, kNoOrder);
    const bool market = cmd.order_type == OrderType::Market;
    if (market && cmd.tif != TimeInForce::IOC) return em.rejected(RejectReason::UnsupportedCombination, kNoOrder);
    if (market ? cmd.price != 0 : !price_in_bounds(v, cmd.price))
      return em.rejected(RejectReason::InvalidPrice, kNoOrder);
    if (!qty_in_bounds(v, cmd.qty)) return em.rejected(RejectReason::InvalidQty, kNoOrder);
    if (cmd.tif == TimeInForce::GTC && v.book.resting_count() >= v.spec.max_resting_orders)
      return em.rejected(RejectReason::BookCapacityExhausted, kNoOrder);

    Price limit = cmd.price;
    if (market) {
      const std::optional<Price> best = cmd.side == Side::Buy ? v.book.best_ask() : v.book.best_bid();
      if (!best) return em.rejected(RejectReason::NoLiquidity, kNoOrder);
      // Protection price: opposite best +/- collar, bounded by the instrument's
      // price band. Bounding here is the declared collar policy, not a silent
      // repair of client input (the client supplied no price).
      Price p = 0;
      if (cmd.side == Side::Buy)
        limit = (checked::add(*best, v.spec.market_collar_ticks, p) && p <= v.spec.max_price) ? p : v.spec.max_price;
      else
        limit = (checked::sub(*best, v.spec.market_collar_ticks, p) && p >= v.spec.min_price) ? p : v.spec.min_price;
    }
    if (next_order_id_ == kOrderIdLimit) return em.rejected(RejectReason::OrderIdExhausted, kNoOrder);

    const OrderId id = next_order_id_++;
    const CancelReason residual = market                          ? CancelReason::MarketResidual
                                  : cmd.tif == TimeInForce::IOC   ? CancelReason::IocResidual
                                  : cmd.tif == TimeInForce::FOK   ? CancelReason::FokUnfillable
                                                                  : CancelReason::None;
    em.accepted(id, cmd.side, cmd.tif, limit, cmd.qty);
    v.book.submit(id, cmd.source, cmd.side, limit, cmd.qty, cmd.tif, residual, em);
  }

  void cancel(Venue& v, const Command& cmd, EventEmitter& em) {
    // Cancels are accepted while Closed: they cannot add risk.
    const std::optional<OrderView> o = cmd.order_id == kNoOrder ? std::nullopt : v.book.find(cmd.order_id);
    if (!o) return em.rejected(RejectReason::UnknownOrder, cmd.order_id);
    if (o->source != cmd.source) return em.rejected(RejectReason::NotOwner, cmd.order_id);
    v.book.cancel(cmd.order_id, em);
  }

  void replace(Venue& v, const Command& cmd, EventEmitter& em) {
    if (v.session != SessionState::Continuous) return em.rejected(RejectReason::SessionClosed, cmd.order_id);
    if (!price_in_bounds(v, cmd.price)) return em.rejected(RejectReason::InvalidPrice, cmd.order_id);
    if (!qty_in_bounds(v, cmd.qty)) return em.rejected(RejectReason::InvalidQty, cmd.order_id);
    const std::optional<OrderView> o = cmd.order_id == kNoOrder ? std::nullopt : v.book.find(cmd.order_id);
    if (!o) return em.rejected(RejectReason::UnknownOrder, cmd.order_id);
    if (o->source != cmd.source) return em.rejected(RejectReason::NotOwner, cmd.order_id);
    if (next_order_id_ == kOrderIdLimit) return em.rejected(RejectReason::OrderIdExhausted, cmd.order_id);
    const OrderId new_id = next_order_id_++;
    v.book.replace(cmd.order_id, new_id, cmd.price, cmd.qty, em);
  }

  void set_session(Venue& v, const Command& cmd, EventEmitter& em) {
    if (!is_valid(cmd.session) || cmd.session == v.session)
      return em.rejected(RejectReason::InvalidSessionState, kNoOrder);
    v.session = cmd.session;
    em.session_changed(cmd.session);
    if (cmd.session == SessionState::Closed) v.book.expire_all(em);
  }

  ExchangeConfig cfg_;
  std::map<InstrumentId, Venue> venues_;
  FixedHashMap<DedupKey, std::uint32_t, DedupKeyHash> dedup_;  // key -> index into dedup_entries_
  std::vector<DedupEntry> dedup_entries_;                       // reserved; append-only
  Seq next_ingress_{1};
  Seq next_event_seq_{1};
  ExecId next_exec_id_{1};
  OrderId next_order_id_;
};

}  // namespace agora
