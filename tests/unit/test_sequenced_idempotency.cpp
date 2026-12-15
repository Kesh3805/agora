// Sequenced idempotency mode (contract §3a, ADR-0009).
//   1. Handwritten traces for every rule.
//   2. Model-based property test: random streams with in-window retries,
//      stale retries, out-of-order ids, conflicting reuse and new sources,
//      classified per command against a naive complete-history model.
//   3. Equivalence: Sequenced == Exact, byte for byte, on qualifying streams.

#include <map>
#include <set>

#include "agora/core/canonical.hpp"
#include "agora/core/rng.hpp"
#include "agora/reference/ref_book.hpp"
#include "../framework/test.hpp"
#include "../support/harness.hpp"
#include "../support/random_flow.hpp"

using namespace agora;
using agora::testing::Harness;
using H = Harness<reference::RefBook>;

namespace {
ExchangeConfig sequenced(std::size_t max_sources, std::size_t window) {
  ExchangeConfig c;
  c.idempotency = IdempotencyMode::Sequenced;
  c.max_sources = max_sources;
  c.retry_window = window;
  return c;
}
Command buy(SourceId src, ClientCmdId cid, Qty qty = 10) { return Command::limit(1, src, cid, Side::Buy, 100, qty); }
Command cancel_unknown(SourceId src, ClientCmdId cid) { return Command::cancel(1, src, cid, 999'999); }
}  // namespace

TEST_CASE("sequenced: in-window retry is acknowledged, conflicting reuse rejected") {
  H h({make_test_instrument(1)}, sequenced(4, 3));
  EXPECT_TRACE(h.run(buy(1, 1)), {"ACCEPT o1 BUY 10@100", "REST o1 BUY 10@100"});
  EXPECT_TRACE(h.run(buy(1, 1)), {"DUPACK ingress=1"});
  EXPECT_TRACE(h.run(buy(1, 1, 11)), {"REJECT DuplicateConflict"});
  EXPECT_CLEAN(h);
}

TEST_CASE("sequenced: retry older than the window is refused, never re-executed") {
  H h({make_test_instrument(1)}, sequenced(4, 3));
  for (ClientCmdId cid = 1; cid <= 4; ++cid) h.run(buy(1, cid));  // ring now holds 2, 3, 4
  EXPECT_TRACE(h.run(buy(1, 1)), {"REJECT StaleClientId"});
  EXPECT_TRACE(h.run(buy(1, 2)), {"DUPACK ingress=2"});
  EXPECT_TRACE(h.run(buy(1, 4)), {"DUPACK ingress=4"});
  CHECK_EQ(h.ex.book(1)->resting_count(), 4u);  // nothing executed twice
  EXPECT_CLEAN(h);
}

TEST_CASE("sequenced: out-of-order lower id is stale and not recorded; gaps are allowed") {
  H h({make_test_instrument(1)}, sequenced(4, 8));
  h.run(buy(1, 10));
  EXPECT_TRACE(h.run(buy(1, 5)), {"REJECT StaleClientId"});
  EXPECT_TRACE(h.run(buy(1, 5)), {"REJECT StaleClientId"});  // still not recorded
  EXPECT_TRACE(h.run(buy(1, 1000)), {"ACCEPT o2 BUY 10@100", "REST o2 BUY 10@100"});
  EXPECT_TRACE(h.run(buy(1, 10)), {"DUPACK ingress=1"});  // gap 10 -> 1000 did not lose 10
  EXPECT_CLEAN(h);
}

TEST_CASE("sequenced: first id may be 0; sources are independent") {
  H h({make_test_instrument(1)}, sequenced(4, 4));
  h.run(buy(1, 0));
  EXPECT_TRACE(h.run(buy(1, 0)), {"DUPACK ingress=1"});
  EXPECT_TRACE(h.run(buy(2, 0)), {"ACCEPT o2 BUY 10@100", "REST o2 BUY 10@100"});  // other source, same id
  EXPECT_CLEAN(h);
}

TEST_CASE("sequenced: unknown source beyond max_sources is refused and not recorded") {
  H h({make_test_instrument(1)}, sequenced(2, 4));
  h.run(buy(1, 1));
  h.run(buy(2, 1));
  EXPECT_TRACE(h.run(buy(3, 1)), {"REJECT DedupCapacityExhausted"});
  EXPECT_TRACE(h.run(buy(3, 1)), {"REJECT DedupCapacityExhausted"});
  EXPECT_TRACE(h.run(buy(1, 2)), {"ACCEPT o3 BUY 10@100", "REST o3 BUY 10@100"});
  CHECK_EQ(h.ex.sources_known(), 2u);
  EXPECT_CLEAN(h);
}

TEST_CASE("sequenced: no lifetime command limit (Exact mode hits its cliff on the same stream)") {
  ExchangeConfig exact;
  exact.dedup_capacity = 1000;
  Exchange<reference::RefBook> ex_exact(exact), ex_seq(sequenced(1, 4));
  ex_exact.add_instrument(make_test_instrument(1));
  ex_seq.add_instrument(make_test_instrument(1));
  std::vector<Event> out;
  std::size_t exact_cap = 0, seq_cap = 0;
  for (ClientCmdId cid = 1; cid <= 100'000; ++cid) {
    out.clear();
    ex_exact.process(cancel_unknown(1, cid), out);
    exact_cap += out[0].type == EventType::OrderRejected &&
                 static_cast<RejectReason>(out[0].reason) == RejectReason::DedupCapacityExhausted;
    out.clear();
    ex_seq.process(cancel_unknown(1, cid), out);
    seq_cap += out[0].type == EventType::OrderRejected &&
               static_cast<RejectReason>(out[0].reason) != RejectReason::UnknownOrder;
  }
  CHECK_EQ(exact_cap, 99'000u);  // documented cliff of Exact mode
  CHECK_EQ(seq_cap, 0u);
}

TEST_CASE("sequenced: invalid configurations are refused at construction") {
  for (auto [s, w] : {std::pair<std::size_t, std::size_t>{0, 4}, {4, 0}, {1u << 16, 1u << 16}}) {
    bool threw = false;
    try {
      Exchange<reference::RefBook> ex(sequenced(s, w));
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    CHECK(threw);
  }
}

TEST_CASE("exchange: first_order_id 0 is refused, because id 0 means no order") {
  ExchangeConfig c;
  c.first_order_id = 0;
  bool threw = false;
  try {
    Exchange<reference::RefBook> ex(c);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);
}

// ---- model-based property test ---------------------------------------------

namespace {
struct Model {
  std::size_t max_sources, window;
  struct Src {
    ClientCmdId high = 0;
    std::vector<ClientCmdId> recorded;           // complete history, in order
    std::map<ClientCmdId, std::pair<Command, Seq>> payload;
  };
  std::map<SourceId, Src> src;

  enum class Kind { New, DupAck, Conflict, Stale, Capacity };
  struct Verdict {
    Kind kind;
    Seq ref = 0;
  };
  // Naive restatement of contract §3a using complete history.
  Verdict classify(const Command& c, Seq ingress) {
    auto it = src.find(c.source);
    if (it == src.end()) {
      if (src.size() >= max_sources) return {Kind::Capacity};
      record(src[c.source], c, ingress);
      return {Kind::New};
    }
    Src& s = it->second;
    if (c.client_cmd_id > s.high) {
      record(s, c, ingress);
      return {Kind::New};
    }
    const std::size_t n = s.recorded.size();
    const std::size_t first = n > window ? n - window : 0;
    for (std::size_t i = first; i < n; ++i)
      if (s.recorded[i] == c.client_cmd_id) {
        const auto& [prior, ref] = s.payload.at(c.client_cmd_id);
        return same_payload(prior, c) ? Verdict{Kind::DupAck, ref} : Verdict{Kind::Conflict};
      }
    return {Kind::Stale};
  }
  static void record(Src& s, const Command& c, Seq ingress) {
    s.high = c.client_cmd_id;
    s.recorded.push_back(c.client_cmd_id);
    s.payload[c.client_cmd_id] = {c, ingress};
  }
};

bool is_reject(const Event& e, RejectReason r) {
  return e.type == EventType::OrderRejected && static_cast<RejectReason>(e.reason) == r;
}
}  // namespace

TEST_CASE("sequenced: random streams classified exactly as the naive model says") {
  std::map<Model::Kind, std::uint64_t> seen;
  for (std::uint64_t seed = 1; seed <= 24; ++seed) {
    const std::size_t window = 1 + seed % 9, max_sources = 3 + seed % 4;
    H h({make_test_instrument(1)}, sequenced(max_sources, window));
    Model model{max_sources, window, {}};
    Rng rng(seed);
    std::map<SourceId, ClientCmdId> next_id;
    std::vector<Command> history;
    for (Seq ingress = 1; ingress <= 4000; ++ingress) {
      Command c;
      const SourceId s = static_cast<SourceId>(1 + rng.below(max_sources + 1));  // one source too many: capacity path
      const std::uint64_t pick = rng.below(100);
      if (pick < 55 || history.empty()) {
        const ClientCmdId step = 1 + rng.below(3);  // gaps
        next_id[s] += step;
        c = rng.chance(1, 2) ? buy(s, next_id[s], rng.between(1, 20)) : cancel_unknown(s, next_id[s]);
      } else if (pick < 80) {
        c = history[history.size() - 1 - rng.below(std::min<std::size_t>(history.size(), 3 * window))];
      } else if (pick < 92) {
        c = history[history.size() - 1 - rng.below(std::min<std::size_t>(history.size(), 3 * window))];
        c.qty += 1;  // conflicting payload if it is a NewOrder
      } else {
        c = buy(s, next_id[s] > 2 ? next_id[s] - (1 + rng.below(2)) : 0);  // out of order / maybe unseen
      }
      history.push_back(c);
      const Model::Verdict v = model.classify(c, ingress);
      ++seen[v.kind];
      h.run(c);
      const Event& e = h.last.front();
      bool ok = false;
      switch (v.kind) {
        case Model::Kind::New:
          ok = e.type != EventType::DuplicateAck && !is_reject(e, RejectReason::DuplicateConflict) &&
               !is_reject(e, RejectReason::StaleClientId) && !is_reject(e, RejectReason::DedupCapacityExhausted);
          break;
        case Model::Kind::DupAck: ok = e.type == EventType::DuplicateAck && e.ref_seq == v.ref; break;
        case Model::Kind::Conflict: ok = is_reject(e, RejectReason::DuplicateConflict); break;
        case Model::Kind::Stale: ok = is_reject(e, RejectReason::StaleClientId); break;
        case Model::Kind::Capacity: ok = is_reject(e, RejectReason::DedupCapacityExhausted); break;
      }
      if (!ok) {
        FAIL("seed " + std::to_string(seed) + " ingress " + std::to_string(ingress) + ": model kind " +
             std::to_string(static_cast<int>(v.kind)) + ", engine emitted " + format_event(e));
        return;
      }
    }
    EXPECT_CLEAN(h);
  }
  for (Model::Kind k : {Model::Kind::New, Model::Kind::DupAck, Model::Kind::Conflict, Model::Kind::Stale,
                        Model::Kind::Capacity})
    if (seen[k] < 50) FAIL("category under-exercised: " + std::to_string(static_cast<int>(k)));
  std::printf("  sequenced model: new=%llu dupack=%llu conflict=%llu stale=%llu capacity=%llu\n",
              static_cast<unsigned long long>(seen[Model::Kind::New]),
              static_cast<unsigned long long>(seen[Model::Kind::DupAck]),
              static_cast<unsigned long long>(seen[Model::Kind::Conflict]),
              static_cast<unsigned long long>(seen[Model::Kind::Stale]),
              static_cast<unsigned long long>(seen[Model::Kind::Capacity]));
}

TEST_CASE("sequenced: byte-identical to Exact mode on qualifying streams") {
  std::uint64_t compared = 0, retries = 0;
  for (std::uint64_t seed = 1; seed <= 16; ++seed) {
    const std::size_t window = 32;
    ExchangeConfig exact;
    exact.dedup_capacity = 1 << 20;
    const std::vector<InstrumentSpec> specs{make_test_instrument(1), make_test_instrument(2)};
    H he(specs, exact), hs(specs, sequenced(1024, window));
    agora::testing::RandomFlow flow(agora::testing::FlowConfig{seed, {1, 2}, 1000, 4});
    Model model{1024, window, {}};  // decides which commands qualify
    for (int i = 0; i < 3000; ++i) {
      const Command c = flow.next();
      const Model::Verdict v = model.classify(c, 0);
      if (v.kind == Model::Kind::Stale) continue;  // non-qualifying: Exact would answer differently
      retries += v.kind == Model::Kind::DupAck || v.kind == Model::Kind::Conflict;
      he.run(c);
      hs.run(c);
      ++compared;
      for (const Event& e : he.last) flow.observe(e);
      if (he.last != hs.last) {
        FAIL("seed " + std::to_string(seed) + " command " + std::to_string(i) + ": exact " +
             format_event(he.last.front()) + " vs sequenced " + format_event(hs.last.front()));
        return;
      }
    }
    CHECK_EQ(canonical::hash_events(he.all), canonical::hash_events(hs.all));
    EXPECT_CLEAN(hs);
  }
  CHECK(retries > 100);
  std::printf("  sequenced == exact on %llu commands (%llu in-window retries/conflicts)\n",
              static_cast<unsigned long long>(compared), static_cast<unsigned long long>(retries));
}
