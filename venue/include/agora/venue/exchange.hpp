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

// Idempotency contract: docs/domain/command-event-contract.md §3 (Exact) and
// §3a (Sequenced); rationale in docs/adr/0009-sequenced-idempotency.md.
enum class IdempotencyMode : std::uint8_t {
  Exact = 1,      // remember every (source, client_cmd_id); any order; lifetime limit dedup_capacity
  Sequenced = 2,  // ids increase per source; retries acknowledged within retry_window; no lifetime limit
};

struct ExchangeConfig {
  IdempotencyMode idempotency = IdempotencyMode::Exact;
  // Exact: maximum distinct (source, client_cmd_id) keys remembered.
  // Storage is reserved up front (no allocation per command); must be < 2^32.
  std::size_t dedup_capacity = std::size_t{1} << 16;
  // Sequenced: distinct sources remembered, and recorded commands kept per
  // source for retry acknowledgement. max_sources * retry_window < 2^32.
  std::size_t max_sources = 256;
  std::size_t retry_window = 256;
  // First venue order id; tests set it near the maximum to exercise exhaustion.
  OrderId first_order_id = 1;
};

template <OrderBook Book>
class Exchange {
 public:
  static constexpr OrderId kOrderIdLimit = std::numeric_limits<OrderId>::max();  // never issued

  explicit Exchange(ExchangeConfig cfg = {})
      : cfg_(check_config(cfg)),
        dedup_(sequenced() ? 1 : cfg.dedup_capacity),
        seq_index_(sequenced() ? cfg.max_sources : 1),
        next_order_id_(cfg.first_order_id) {
    if (sequenced()) {
      seq_sources_.reserve(cfg.max_sources);
      seq_ids_.resize(cfg.max_sources * cfg.retry_window);
      seq_entries_.resize(cfg.max_sources * cfg.retry_window);
    } else {
      dedup_entries_.reserve(cfg.dedup_capacity);
    }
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
    if (sequenced()) {
      if (!sequenced_admit(cmd, ingress, target, em)) return;
    } else if (!exact_admit(cmd, ingress, target, em)) {
      return;
    }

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
  std::size_t sources_known() const noexcept { return seq_sources_.size(); }

 private:
  struct DedupEntry;  // defined below; declared here for the helpers' signatures
  bool sequenced() const noexcept { return cfg_.idempotency == IdempotencyMode::Sequenced; }

  // Exact mode (contract §3 step 1). Returns true if the command proceeds.
  bool exact_admit(const Command& cmd, Seq ingress, OrderId target, EventEmitter& em) {
    const DedupKey key{cmd.source, cmd.client_cmd_id};
    if (const std::uint32_t* idx = dedup_.find(key)) {
      answer_retry(dedup_entries_[*idx], cmd, target, em);
      return false;
    }
    if (dedup_entries_.size() >= cfg_.dedup_capacity) {
      em.rejected(RejectReason::DedupCapacityExhausted, target);  // not recorded
      return false;
    }
    dedup_.insert(key, static_cast<std::uint32_t>(dedup_entries_.size()));
    dedup_entries_.push_back(DedupEntry::of(cmd, ingress));
    return true;
  }

  // Sequenced mode (contract §3a). Per source: high-water mark plus a ring of
  // the last retry_window recorded commands. Ids in the ring strictly
  // increase from oldest to newest, so a retry is found by binary search.
  bool sequenced_admit(const Command& cmd, Seq ingress, OrderId target, EventEmitter& em) {
    const std::uint32_t* si = seq_index_.find(cmd.source);
    if (si == nullptr) {
      if (seq_sources_.size() >= cfg_.max_sources) {
        em.rejected(RejectReason::DedupCapacityExhausted, target);  // not recorded
        return false;
      }
      const auto idx = static_cast<std::uint32_t>(seq_sources_.size());
      seq_sources_.push_back(SourceState{0, static_cast<std::uint32_t>(idx * cfg_.retry_window), 0, 0});
      seq_index_.insert(cmd.source, idx);
      seq_record(seq_sources_.back(), cmd, ingress);
      return true;
    }
    SourceState& s = seq_sources_[*si];
    if (cmd.client_cmd_id > s.high) {
      seq_record(s, cmd, ingress);
      return true;
    }
    if (const DedupEntry* prior = seq_find(s, cmd.client_cmd_id)) {
      answer_retry(*prior, cmd, target, em);
      return false;
    }
    em.rejected(RejectReason::StaleClientId, target);  // too old for the window, or out of order
    return false;
  }

  struct SourceState {
    ClientCmdId high;       // highest recorded id (valid once count > 0)
    std::uint32_t base;     // first slot of this source's ring
    std::uint32_t next;     // ring position of the next write
    std::uint32_t count;    // recorded commands held, <= retry_window
  };

  void seq_record(SourceState& s, const Command& cmd, Seq ingress) noexcept {
    const std::size_t slot = s.base + s.next;
    seq_ids_[slot] = cmd.client_cmd_id;
    seq_entries_[slot] = DedupEntry::of(cmd, ingress);
    s.high = cmd.client_cmd_id;
    s.next = static_cast<std::uint32_t>((s.next + 1) % cfg_.retry_window);
    if (s.count < cfg_.retry_window) ++s.count;
  }

  const DedupEntry* seq_find(const SourceState& s, ClientCmdId id) const noexcept {
    const std::size_t w = cfg_.retry_window;
    const std::size_t oldest = (s.next + w - s.count) % w;
    auto phys = [&](std::size_t logical) { return s.base + (oldest + logical) % w; };
    std::size_t lo = 0, hi = s.count;  // search [lo, hi) for id
    while (lo < hi) {
      const std::size_t mid = lo + (hi - lo) / 2;
      const ClientCmdId v = seq_ids_[phys(mid)];
      if (v == id) return &seq_entries_[phys(mid)];
      if (v < id)
        lo = mid + 1;
      else
        hi = mid;
    }
    return nullptr;
  }

  template <class Entry>
  void answer_retry(const Entry& prior, const Command& cmd, OrderId target, EventEmitter& em) {
    if (same_payload(prior.command(cmd.source, cmd.client_cmd_id), cmd))
      em.duplicate_ack(prior.ingress_seq);
    else
      em.rejected(RejectReason::DuplicateConflict, target);
  }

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

  static ExchangeConfig check_config(const ExchangeConfig& c) {
    constexpr std::size_t kU32 = std::numeric_limits<std::uint32_t>::max();
    // Id 0 means "no order": an order with id 0 could never be canceled.
    if (c.first_order_id == kNoOrder)
      throw std::invalid_argument("ExchangeConfig::first_order_id must not be 0 (kNoOrder)");
    if (c.idempotency == IdempotencyMode::Exact) {
      if (c.dedup_capacity == 0 || c.dedup_capacity >= kU32)
        throw std::invalid_argument("ExchangeConfig::dedup_capacity must be in [1, 2^32 - 1)");
    } else if (c.idempotency == IdempotencyMode::Sequenced) {
      if (c.max_sources == 0 || c.retry_window == 0 || c.max_sources >= kU32 || c.retry_window >= kU32 ||
          c.max_sources * c.retry_window >= kU32)
        throw std::invalid_argument("ExchangeConfig: need max_sources, retry_window >= 1 and product < 2^32");
    } else {
      throw std::invalid_argument("ExchangeConfig::idempotency is not a valid mode");
    }
    return c;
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
  FixedHashMap<DedupKey, std::uint32_t, DedupKeyHash> dedup_;  // Exact: key -> index into dedup_entries_
  std::vector<DedupEntry> dedup_entries_;                       // Exact: reserved; append-only
  FixedHashMap<SourceId, std::uint32_t, Mix64> seq_index_;      // Sequenced: source -> seq_sources_ index
  std::vector<SourceState> seq_sources_;                        // Sequenced: reserved to max_sources
  std::vector<ClientCmdId> seq_ids_;                            // Sequenced: rings, max_sources * window
  std::vector<DedupEntry> seq_entries_;                         // Sequenced: payloads, parallel to seq_ids_
  Seq next_ingress_{1};
  Seq next_event_seq_{1};
  ExecId next_exec_id_{1};
  OrderId next_order_id_;
};

}  // namespace agora
