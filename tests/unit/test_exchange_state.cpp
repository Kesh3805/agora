// ExchangeState: export_state() / restore_state() (M3 design draft §1, §6).
//   1. Snapshot + tail: random flow, snapshots at several points, restored into
//      every engine; the tail's events and the final state must be identical.
//   2. Handwritten: every ring phase, id exhaustion.
//   3. Every restore check broken in turn: specific error, nothing changed.

#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/core/rng.hpp"
#include "agora/reference/ref_book.hpp"
#include "agora/venue/exchange.hpp"
#include "../framework/test.hpp"
#include "../support/random_flow.hpp"

using namespace agora;
using reference::RefBook;

namespace {

template <class F>
void for_each_engine(F&& f) {
  f.template operator()<RefBook>("ref");
  f.template operator()<book::PoolSparseBook>("pool_sparse");
  f.template operator()<book::PoolDenseBook>("pool_dense");
  f.template operator()<book::PoolHashedBook>("pool_hashed");
}

constexpr IdempotencyMode kModes[] = {IdempotencyMode::Exact, IdempotencyMode::Sequenced};

// A narrow band keeps DenseLevels small: the tests construct many books.
InstrumentSpec narrow_spec(InstrumentId id, std::uint32_t capacity, Price mid) {
  InstrumentSpec s = make_test_instrument(id, capacity);
  s.min_price = mid - 100;
  s.max_price = mid + 100;
  return s;
}

bool is_reject(const Event& e, RejectReason r) {
  return e.type == EventType::OrderRejected && static_cast<RejectReason>(e.reason) == r;
}

// ---- 1. snapshot + tail -----------------------------------------------------

struct Scenario {
  std::uint64_t seed;
  Price mid;
  std::uint32_t capacity_1, capacity_2;
  std::size_t dedup_capacity;
  std::size_t max_sources, retry_window;
  OrderId first_order_id;

  ExchangeConfig config(IdempotencyMode mode) const {
    ExchangeConfig c;
    c.idempotency = mode;
    c.dedup_capacity = dedup_capacity;
    c.max_sources = max_sources;
    c.retry_window = retry_window;
    c.first_order_id = first_order_id;
    return c;
  }
  std::vector<InstrumentSpec> specs() const {
    return {narrow_spec(1, capacity_1, mid), narrow_spec(2, capacity_2, mid)};
  }
};

constexpr std::size_t kCommands = 400;
// The flow uses sources 1-4 and 99; generate() adds 98, so 6 in all.
constexpr Scenario kScenarios[] = {
    {1, 1000, 4, 12, 4096, 6, 8, 1},     // full books, wrapped rings
    {2, 1000, 5, 64, 120, 5, 3, 1},      // full Exact table; one source too many; tiny rings
    {3, -3, 6, 64, 4096, 6, 64, 5'000},  // negative prices; rings that only partly fill
};

// RandomFlow retries from its whole history, which a small ring has mostly
// forgotten. This adds recent retries (so some straddle any snapshot point),
// frequent session changes, and commands with invalid types, for which the
// idempotency comparison reads every raw field.
std::vector<Command> generate(const Scenario& sc, IdempotencyMode mode) {
  Exchange<RefBook> ex(sc.config(mode));
  for (const InstrumentSpec& s : sc.specs()) REQUIRE(ex.add_instrument(s) == SpecError::None);
  agora::testing::FlowConfig fc;
  fc.seed = sc.seed;
  fc.mid = sc.mid;
  agora::testing::RandomFlow flow(fc);
  Rng rng(sc.seed + 1000);
  std::vector<Command> out;
  std::vector<Event> events;
  ClientCmdId own_cid = 0;
  while (out.size() < kCommands) {
    Command c;
    const std::uint64_t pick = rng.below(100);
    if (pick < 20 && !out.empty()) {
      c = out[out.size() - 1 - rng.below(std::min<std::size_t>(out.size(), 10))];
      if (rng.chance(1, 4)) {  // conflicting reuse, whatever the type
        c.qty += 1;
        c.order_id += 1;
      }
    } else if (pick < 22) {
      const auto inst = static_cast<InstrumentId>(1 + rng.below(2));
      const bool closed = ex.session(inst) == SessionState::Closed;
      c = Command::set_session(inst, 98, ++own_cid, closed ? SessionState::Continuous : SessionState::Closed);
    } else if (pick < 24) {
      c = Command::limit(1, 98, ++own_cid, static_cast<Side>(7), sc.mid, 5, static_cast<TimeInForce>(9));
      c.type = static_cast<CommandType>(77);
      c.session = static_cast<SessionState>(200);
    } else {
      c = flow.next();
    }
    out.push_back(c);
    events.clear();
    ex.process(c, events);
    for (const Event& e : events) flow.observe(e);
  }
  return out;
}

// What the snapshots and tails really contained. Zero means the test did not
// test what it claims to.
struct Coverage {
  std::uint64_t restores = 0, tail_events = 0, tail_trades = 0;
  std::uint64_t acks_across = 0, conflicts_across = 0, stale = 0;
  std::uint64_t closed_snapshots = 0, full_books = 0, book_full_rejects = 0, session_rejects = 0;
  std::uint64_t full_tables = 0, dedup_refusals = 0;
  std::uint64_t full_rings = 0, wrapped_rings = 0, partial_rings = 0, invalid_enum_rows = 0;
};

struct Snapshot {
  std::size_t point;  // commands processed before it
  ExchangeState state;
};

void count_snapshot(const Snapshot& snap, const std::vector<Command>& cmds, Coverage& cov) {
  const ExchangeState& s = snap.state;
  bool closed = false;
  for (const InstrumentState& in : s.instruments) {
    closed = closed || in.session == SessionState::Closed;
    cov.full_books += in.orders.size() == in.spec.max_resting_orders;
  }
  cov.closed_snapshots += closed;
  for (const IdempotencyRow& r : s.idempotency) cov.invalid_enum_rows += !is_valid(r.type);
  if (s.config.idempotency == IdempotencyMode::Exact) {
    cov.full_tables += s.idempotency.size() == s.config.dedup_capacity;
    return;
  }
  for (std::size_t i = 0; i < s.idempotency.size();) {
    const SourceId source = s.idempotency[i].source;
    std::size_t n = 0;
    while (i + n < s.idempotency.size() && s.idempotency[i + n].source == source) ++n;
    // A known source's first command was recorded; if it is gone, the ring wrapped.
    const auto first = std::find_if(cmds.begin(), cmds.end(), [&](const Command& c) { return c.source == source; });
    const bool wrapped = first->client_cmd_id != s.idempotency[i].client_cmd_id;
    cov.full_rings += n == s.config.retry_window;
    cov.wrapped_rings += wrapped;
    cov.partial_rings += n < s.config.retry_window;
    CHECK(!wrapped || n == s.config.retry_window);
    i += n;
  }
}

void count_tail(const Snapshot& snap, const std::vector<std::vector<Event>>& events, Coverage& cov) {
  std::set<std::pair<SourceId, ClientCmdId>> known;
  for (const IdempotencyRow& r : snap.state.idempotency) known.emplace(r.source, r.client_cmd_id);
  for (std::size_t i = snap.point; i < events.size(); ++i)
    for (const Event& e : events[i]) {
      ++cov.tail_events;
      cov.tail_trades += e.type == EventType::TradeExecuted;
      cov.acks_across += e.type == EventType::DuplicateAck && e.ref_seq <= snap.point;
      cov.conflicts_across +=
          is_reject(e, RejectReason::DuplicateConflict) && known.count({e.source, e.client_cmd_id}) != 0;
      cov.stale += is_reject(e, RejectReason::StaleClientId);
      cov.book_full_rejects += is_reject(e, RejectReason::BookCapacityExhausted);
      cov.session_rejects += is_reject(e, RejectReason::SessionClosed);
      cov.dedup_refusals += is_reject(e, RejectReason::DedupCapacityExhausted);
    }
}

template <OrderBook Book>
void check_restored(const std::string& label, const Snapshot& snap, const std::vector<Command>& cmds,
                    const std::vector<std::vector<Event>>& events, const ExchangeState& final_state) {
  Exchange<Book> ex(snap.state.config);
  const RestoreError err = ex.restore_state(snap.state);
  if (err != RestoreError::None) return FAIL(label + ": restore refused: " + std::string(to_string(err)));
  if (ex.export_state() != snap.state) return FAIL(label + ": export(restore(s)) != s");
  std::vector<Event> out;
  for (std::size_t i = snap.point; i < cmds.size(); ++i) {
    out.clear();
    ex.process(cmds[i], out);
    if (out == events[i]) continue;
    std::size_t k = 0;
    while (k < out.size() && k < events[i].size() && out[k] == events[i][k]) ++k;
    return FAIL(label + ": command " + std::to_string(i + 1) + " event " + std::to_string(k) + ": original " +
                (k < events[i].size() ? format_event_full(events[i][k]) : "(none)") + " vs restored " +
                (k < out.size() ? format_event_full(out[k]) : "(none)"));
  }
  if (ex.export_state() != final_state) FAIL(label + ": final states differ");
}

template <OrderBook Book>
void check_original(const std::string& engine, const Scenario& sc, IdempotencyMode mode,
                    const std::vector<Command>& cmds, Coverage& cov) {
  Exchange<Book> ex(sc.config(mode));
  for (const InstrumentSpec& s : sc.specs()) REQUIRE(ex.add_instrument(s) == SpecError::None);

  std::set<std::size_t> points{0, 1, cmds.size()};
  Rng rng(sc.seed + 7);
  while (points.size() < 8) points.insert(2 + rng.below(cmds.size() - 2));

  std::vector<Snapshot> snaps;
  std::vector<std::vector<Event>> events(cmds.size());
  for (std::size_t i = 0; i <= cmds.size(); ++i) {
    if (points.count(i) != 0) {
      const std::optional<ExchangeState> s = ex.export_state();
      REQUIRE(s.has_value());
      snaps.push_back({i, *s});
    }
    if (i < cmds.size()) ex.process(cmds[i], events[i]);
  }
  const ExchangeState& final_state = snaps.back().state;
  CHECK_EQ(final_state.next_ingress_seq, cmds.size() + 1);

  for (const Snapshot& snap : snaps) {
    count_snapshot(snap, cmds, cov);
    count_tail(snap, events, cov);
    for_each_engine([&]<OrderBook Target>(const char* target) {
      ++cov.restores;
      check_restored<Target>(engine + " -> " + target + ", seed " + std::to_string(sc.seed) + ", snapshot at " +
                                 std::to_string(snap.point),
                             snap, cmds, events, final_state);
    });
  }
}

}  // namespace

TEST_CASE("state: snapshot + tail equals the uninterrupted run, every engine into every engine") {
  for (const IdempotencyMode mode : kModes) {
    const bool exact = mode == IdempotencyMode::Exact;
    Coverage cov;
    for (const Scenario& sc : kScenarios) {
      const std::vector<Command> cmds = generate(sc, mode);
      for_each_engine([&]<OrderBook Book>(const char* name) { check_original<Book>(name, sc, mode, cmds, cov); });
    }
    const auto need = [&](std::uint64_t n, const char* what) {
      if (n < 8) FAIL(std::string(exact ? "Exact" : "Sequenced") + " coverage too low: " + what);
    };
    need(cov.tail_trades, "trades after the snapshot");
    need(cov.acks_across, "retries acknowledged across the snapshot");
    need(cov.conflicts_across, "conflicting reuse across the snapshot");
    need(cov.closed_snapshots, "snapshots with a closed session");
    need(cov.session_rejects, "orders refused by a closed session");
    need(cov.full_books, "snapshots of a full book");
    need(cov.book_full_rejects, "orders refused by a full book");
    need(cov.invalid_enum_rows, "remembered commands with raw invalid enums");
    need(cov.dedup_refusals, "commands refused for idempotency capacity");
    if (exact) {
      need(cov.full_tables, "snapshots of a full Exact table");
    } else {
      need(cov.stale, "stale ids");
      need(cov.full_rings, "full rings");
      need(cov.wrapped_rings, "wrapped rings");
      need(cov.partial_rings, "partly filled rings");
    }
    const auto u = [](std::uint64_t n) { return static_cast<unsigned long long>(n); };
    std::printf("  %s: restores=%llu trades=%llu acks_across=%llu conflicts_across=%llu closed=%llu full_books=%llu\n",
                exact ? "exact" : "sequenced", u(cov.restores), u(cov.tail_trades), u(cov.acks_across),
                u(cov.conflicts_across), u(cov.closed_snapshots), u(cov.full_books));
    std::printf("    full_tables=%llu refusals=%llu stale=%llu rings full=%llu wrapped=%llu partial=%llu\n",
                u(cov.full_tables), u(cov.dedup_refusals), u(cov.stale), u(cov.full_rings), u(cov.wrapped_rings),
                u(cov.partial_rings));
  }
}

// ---- 2. handwritten edge cases ----------------------------------------------

TEST_CASE("state: a ring restores correctly from every phase") {
  ExchangeConfig cfg;
  cfg.idempotency = IdempotencyMode::Sequenced;
  cfg.max_sources = 2;
  cfg.retry_window = 4;
  const auto cmd = [](ClientCmdId cid, Qty qty = 1) { return Command::limit(1, 7, cid, Side::Buy, 1000, qty); };
  for (ClientCmdId n = 0; n <= 10; ++n) {
    Exchange<RefBook> original(cfg), restored(cfg);
    original.add_instrument(narrow_spec(1, 64, 1000));
    std::vector<Event> a, b;
    for (ClientCmdId cid = 1; cid <= n; ++cid) original.process(cmd(cid), a);
    const std::optional<ExchangeState> s = original.export_state();
    REQUIRE(s.has_value());
    CHECK_EQ(s->idempotency.size(), std::min<std::size_t>(n, 4));
    REQUIRE(restored.restore_state(*s) == RestoreError::None);
    // Interleave retries of every old id with new ids, so each one is probed
    // at every distance from the edge of the window.
    for (ClientCmdId fresh = n + 1; fresh <= n + 6; ++fresh) {
      for (ClientCmdId cid = 1; cid < fresh; ++cid)
        for (const Qty qty : {1, 2}) {
          a.clear();
          b.clear();
          original.process(cmd(cid, qty), a);
          restored.process(cmd(cid, qty), b);
          CHECK(a == b);
        }
      a.clear();
      b.clear();
      original.process(cmd(fresh), a);
      restored.process(cmd(fresh), b);
      CHECK(a == b);
    }
    CHECK(original.export_state() == restored.export_state());
  }
}

TEST_CASE("state: exhausted order ids stay exhausted after a restore") {
  ExchangeConfig cfg;
  cfg.first_order_id = Exchange<RefBook>::kOrderIdLimit - 1;  // one id left
  Exchange<RefBook> original(cfg), restored(cfg);
  original.add_instrument(narrow_spec(1, 8, 1000));
  std::vector<Event> out;
  original.process(Command::limit(1, 1, 1, Side::Buy, 1000, 1), out);
  const std::optional<ExchangeState> s = original.export_state();
  REQUIRE(s.has_value());
  CHECK_EQ(s->next_order_id, Exchange<RefBook>::kOrderIdLimit);
  REQUIRE(restored.restore_state(*s) == RestoreError::None);
  out.clear();
  restored.process(Command::limit(1, 1, 2, Side::Buy, 1000, 1), out);
  REQUIRE(out.size() == 1);
  CHECK(is_reject(out[0], RejectReason::OrderIdExhausted));
}

// ---- 3. refused states --------------------------------------------------------

namespace {

// Orders 10-15 rest (instrument 1 full at 5: bids 100:{10,11} 99:{12}, asks
// 105:{13} 106:{14}; instrument 2: bid 15), instrument 3 is closed, order 16
// traded once. Both the Exact table and both rings are exactly full, so one
// extra row is always one too many.
ExchangeConfig valid_config(IdempotencyMode mode) {
  ExchangeConfig c;
  c.idempotency = mode;
  c.dedup_capacity = 8;
  c.max_sources = 2;
  c.retry_window = 4;
  c.first_order_id = 10;
  return c;
}

ExchangeState valid_state(IdempotencyMode mode) {
  Exchange<RefBook> ex(valid_config(mode));
  ex.add_instrument(narrow_spec(1, 5, 100));
  ex.add_instrument(narrow_spec(2, 5, 100));
  ex.add_instrument(narrow_spec(3, 5, 100));
  std::vector<Event> out;
  ex.process(Command::limit(1, 1, 1, Side::Buy, 100, 10), out);
  ex.process(Command::limit(1, 2, 1, Side::Buy, 100, 20), out);
  ex.process(Command::limit(1, 1, 2, Side::Buy, 99, 30), out);
  ex.process(Command::limit(1, 2, 2, Side::Sell, 105, 40), out);
  ex.process(Command::limit(1, 1, 3, Side::Sell, 106, 50), out);
  ex.process(Command::limit(2, 2, 3, Side::Buy, 100, 60), out);
  ex.process(Command::set_session(3, 1, 4, SessionState::Closed), out);
  ex.process(Command::limit(1, 2, 4, Side::Sell, 100, 5, TimeInForce::IOC), out);
  const std::optional<ExchangeState> s = ex.export_state();
  REQUIRE(s.has_value());
  REQUIRE(s->instruments.size() == 3 && s->instruments[0].orders.size() == 5 && s->idempotency.size() == 8);
  REQUIRE(s->next_exec_id == 2 && s->next_order_id == 17 && s->instruments[2].session == SessionState::Closed);
  return *s;
}

enum class In { Both, Exact, Sequenced };
struct Break {
  const char* what;
  RestoreError expected;
  std::function<void(ExchangeState&)> apply;
  In modes = In::Both;
};

const std::vector<Break>& breaks() {
  using E = RestoreError;
  using S = ExchangeState;
  static const auto orders = [](S& s) -> std::vector<OrderRow>& { return s.instruments[0].orders; };
  static const std::vector<Break> list{
      {"first order id 0", E::InvalidConfig, [](S& s) { s.config.first_order_id = 0; }},
      {"unknown mode", E::InvalidConfig, [](S& s) { s.config.idempotency = static_cast<IdempotencyMode>(9); }},
      {"other table size", E::ConfigMismatch, [](S& s) { ++s.config.dedup_capacity; }},
      {"other window", E::ConfigMismatch, [](S& s) { ++s.config.retry_window; }},
      {"other source limit", E::ConfigMismatch, [](S& s) { ++s.config.max_sources; }},
      {"other first order id", E::ConfigMismatch, [](S& s) { --s.config.first_order_id; }},
      {"ingress counter 0", E::InvalidCounter, [](S& s) { s.next_ingress_seq = 0; }},
      {"event counter 0", E::InvalidCounter, [](S& s) { s.next_event_seq = 0; }},
      {"exec counter 0", E::InvalidCounter, [](S& s) { s.next_exec_id = 0; }},
      {"order counter 0", E::InvalidCounter, [](S& s) { s.next_order_id = 0; }},
      {"order counter below first", E::OrderIdCounterTooLow, [](S& s) { s.next_order_id = 9; }},
      {"instruments swapped", E::InstrumentOrder, [](S& s) { std::swap(s.instruments[0], s.instruments[1]); }},
      {"instrument twice", E::InstrumentOrder, [](S& s) { s.instruments[1].spec.id = 1; }},
      {"last instrument invalid", E::InvalidInstrument, [](S& s) { s.instruments[2].spec.lot_size = 0; }},
      {"aggregate could overflow", E::InvalidInstrument,
       [](S& s) { s.instruments[0].spec.max_order_qty = std::numeric_limits<Qty>::max() / 4; }},
      {"session 0", E::InvalidSession, [](S& s) { s.instruments[1].session = static_cast<SessionState>(0); }},
      {"closed with orders", E::ClosedWithOrders, [](S& s) { s.instruments[0].session = SessionState::Closed; }},
      {"one order too many", E::TooManyOrders, [](S& s) { orders(s).push_back({Side::Sell, 107, 16, 1, 1}); }},
      {"side 3", E::InvalidSide, [](S& s) { orders(s)[0].side = static_cast<Side>(3); }},
      {"price above band", E::PriceOutOfBand, [](S& s) { orders(s)[4].price = 201; }},
      {"price below band", E::PriceOutOfBand, [](S& s) { orders(s)[2].price = -1; }},
      {"qty 0", E::QtyOutOfRange, [](S& s) { orders(s)[1].qty = 0; }},
      {"qty above maximum", E::QtyOutOfRange, [](S& s) { orders(s)[1].qty = 1'000'001; }},
      {"quantities that would overflow", E::QtyOutOfRange,
       [](S& s) { orders(s)[0].qty = orders(s)[1].qty = std::numeric_limits<Qty>::max(); }},
      {"order id below first", E::OrderIdOutOfRange, [](S& s) { orders(s)[0].id = 9; }},
      {"order id not issued yet", E::OrderIdOutOfRange, [](S& s) { orders(s)[4].id = 17; }},
      {"bids worst first", E::OrderRowOrder, [](S& s) { std::swap(orders(s)[0], orders(s)[2]); }},
      {"asks worst first", E::OrderRowOrder, [](S& s) { std::swap(orders(s)[3], orders(s)[4]); }},
      {"asks before bids", E::OrderRowOrder,
       [](S& s) { std::rotate(orders(s).begin(), orders(s).begin() + 3, orders(s).end()); }},
      {"queue reversed", E::QueueOrder, [](S& s) { std::swap(orders(s)[0], orders(s)[1]); }},
      {"bid equals ask", E::CrossedBook, [](S& s) { orders(s)[3].price = 100; }},
      {"bid above ask", E::CrossedBook, [](S& s) { orders(s)[3].price = 98; }},
      {"order id twice in a level", E::DuplicateOrderId, [](S& s) { orders(s)[1].id = 10; }},
      {"order id in two instruments", E::DuplicateOrderId, [](S& s) { s.instruments[1].orders[0].id = 10; }},
      {"original ingress 0", E::IngressOutOfRange, [](S& s) { s.idempotency[0].ingress_seq = 0; }},
      {"original ingress in the future", E::IngressOutOfRange, [](S& s) { s.idempotency[7].ingress_seq = 9; }},
      {"original ingress decreasing", E::IngressOrder,
       [](S& s) { std::swap(s.idempotency[0].ingress_seq, s.idempotency[1].ingress_seq); }},
      {"original ingress repeated", E::IngressOrder,
       [](S& s) { s.idempotency[1].ingress_seq = s.idempotency[0].ingress_seq; }},
      {"one key too many", E::TooManyDedupEntries,
       [](S& s) {
         s.idempotency.push_back(s.idempotency.back());
         s.idempotency.back().client_cmd_id = 99;
         s.idempotency.back().ingress_seq = s.next_ingress_seq++;
       },
       In::Exact},
      {"key twice", E::DuplicateDedupKey,
       [](S& s) {
         s.idempotency[7].source = s.idempotency[0].source;
         s.idempotency[7].client_cmd_id = s.idempotency[0].client_cmd_id;
       },
       In::Exact},
      {"one source too many", E::TooManySources,
       [](S& s) {
         s.idempotency.push_back(s.idempotency.back());
         s.idempotency.back().source = 3;
       },
       In::Sequenced},
      {"one ring entry too many", E::TooManySourceEntries,
       [](S& s) {
         s.idempotency.push_back(s.idempotency.back());
         s.idempotency.back().client_cmd_id = 99;
         s.idempotency.back().ingress_seq = s.next_ingress_seq++;
       },
       In::Sequenced},
      {"sources descending", E::SourceOrder,
       [](S& s) { std::rotate(s.idempotency.begin(), s.idempotency.begin() + 4, s.idempotency.end()); },
       In::Sequenced},
      {"two sources share an ingress", E::DuplicateIngress,
       [](S& s) {
         s.idempotency[4].ingress_seq = s.idempotency[0].ingress_seq;
       },
       In::Sequenced},
      {"ring newest first", E::ClientIdOrder,
       [](S& s) { std::reverse(s.idempotency.begin(), s.idempotency.begin() + 4); }, In::Sequenced},
      {"client id repeated", E::ClientIdOrder,
       [](S& s) { s.idempotency[1].client_cmd_id = s.idempotency[0].client_cmd_id; }, In::Sequenced},
  };
  return list;
}

template <OrderBook Book>
void expect_refused(const std::string& label, const ExchangeState& bad, RestoreError expected,
                    const ExchangeState& valid) {
  Exchange<Book> ex(valid.config);
  const std::optional<ExchangeState> before = ex.export_state();
  const RestoreError got = ex.restore_state(bad);
  if (got != expected)
    FAIL(label + ": expected " + std::string(to_string(expected)) + ", got " + std::string(to_string(got)));
  if (!ex.instruments().empty() || ex.events_emitted() != 0 || ex.export_state() != before)
    FAIL(label + ": a refused restore changed the exchange");
  if (ex.restore_state(valid) != RestoreError::None || ex.export_state() != valid)
    FAIL(label + ": the exchange no longer accepts the valid state");
}

}  // namespace

TEST_CASE("state: every restore check refuses with its own error and changes nothing") {
  std::set<RestoreError> seen;
  for (const IdempotencyMode mode : kModes) {
    const ExchangeState valid = valid_state(mode);
    for_each_engine([&]<OrderBook Book>(const char* engine) {
      const std::string prefix = std::string(engine) + (mode == IdempotencyMode::Exact ? " exact: " : " sequenced: ");
      for (const Break& b : breaks()) {
        if (b.modes == (mode == IdempotencyMode::Exact ? In::Sequenced : In::Exact)) continue;
        ExchangeState bad = valid;
        b.apply(bad);
        expect_refused<Book>(prefix + b.what, bad, b.expected, valid);
        seen.insert(b.expected);
      }
      ExchangeState wide = valid;  // valid spec, but too wide a band for some variants
      wide.instruments[2].spec.max_price = Price{1} << 30;
      if (Book::supports(wide.instruments[2].spec) != SpecError::None) {
        expect_refused<Book>(prefix + "band too wide", wide, RestoreError::UnsupportedInstrument, valid);
        seen.insert(RestoreError::UnsupportedInstrument);
      }
    });
  }
  // NotFresh and RebuildMismatch have their own tests below.
  for (int e = 1; e < static_cast<int>(RestoreError::RebuildMismatch); ++e) {
    const auto err = static_cast<RestoreError>(e);
    if (err != RestoreError::NotFresh && seen.count(err) == 0)
      FAIL("restore check never broken: " + std::string(to_string(err)));
  }
}

TEST_CASE("state: only a fresh exchange can be restored") {
  for (const IdempotencyMode mode : kModes) {
    const ExchangeState valid = valid_state(mode);
    Exchange<RefBook> registered(valid.config), used(valid.config), restored(valid.config);
    registered.add_instrument(narrow_spec(9, 5, 100));
    std::vector<Event> out;
    used.process(Command::limit(1, 1, 1, Side::Buy, 100, 1), out);  // no instruments: rejected, but processed
    REQUIRE(restored.restore_state(valid) == RestoreError::None);
    for (Exchange<RefBook>* ex : {&registered, &used, &restored}) {
      const std::optional<ExchangeState> before = ex->export_state();
      CHECK(ex->restore_state(valid) == RestoreError::NotFresh);
      CHECK(ex->export_state() == before);
    }
  }
}

namespace {
// A book with switchable defects: real books cannot fail these checks.
struct FaultyBook : RefBook {
  using RefBook::RefBook;
  static inline bool lose_quantity = false;
  static inline bool report_damage = false;

  void submit(OrderId id, SourceId src, Side side, Price limit, Qty qty, TimeInForce tif, CancelReason residual,
              EventEmitter& em) {
    RefBook::submit(id, src, side, limit, lose_quantity && qty > 1 ? qty - 1 : qty, tif, residual, em);
  }
  std::string check_invariants() const { return report_damage ? "damaged" : RefBook::check_invariants(); }
};
static_assert(OrderBook<FaultyBook>);
}  // namespace

TEST_CASE("state: a damaged book is neither exported nor accepted after a rebuild") {
  const ExchangeState valid = valid_state(IdempotencyMode::Exact);
  for (bool* defect : {&FaultyBook::lose_quantity, &FaultyBook::report_damage}) {
    Exchange<FaultyBook> ex(valid.config);
    *defect = true;
    CHECK(ex.restore_state(valid) == RestoreError::RebuildMismatch);
    *defect = false;
    CHECK(ex.instruments().empty());
    CHECK(ex.restore_state(valid) == RestoreError::None);
    CHECK(ex.export_state() == valid);
  }
  Exchange<FaultyBook> ex(valid.config);
  REQUIRE(ex.restore_state(valid) == RestoreError::None);
  FaultyBook::report_damage = true;
  const bool exported = ex.export_state().has_value();
  FaultyBook::report_damage = false;
  CHECK(!exported);
}
