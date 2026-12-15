// Handwritten expected traces for V1 matching semantics, compiled once per
// engine (see test_traces_*.cpp): every book variant must produce exactly
// these events. Requires AGORA_TEST_BOOK (type) and AGORA_TEST_LABEL ("[x] ").
// Contract: docs/domain/command-event-contract.md. These are the independent,
// human-derived specification the engines are checked against: an
// optimized engine agreeing with the reference proves nothing if both are
// wrong in the same way (PRD FR-EX-03).
//
// Default test instrument: prices [1, 1'000'000] ticks, max qty 1'000'000,
// market collar 50 ticks, capacity 65'536.

#include <limits>

#include "../support/harness.hpp"

using namespace agora;
using H = agora::testing::Harness<AGORA_TEST_BOOK>;
using agora::Side;
using agora::TimeInForce;

TEST_CASE(AGORA_TEST_LABEL "match: resting on an empty book") {
  H h;
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 10)), {"ACCEPT o1 BUY 10@100", "REST o1 BUY 10@100"});
  CHECK_EQ(*h.ex.book(1)->best_bid(), 100);
  CHECK(!h.ex.book(1)->best_ask());
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "match: price priority first, then maker-price execution") {
  H h;
  h.run(h.limit(1, Side::Sell, 101, 5));  // o1
  h.run(h.limit(2, Side::Sell, 100, 5));  // o2 (better price, arrived later)
  EXPECT_TRACE(h.run(h.limit(3, Side::Buy, 105, 7)),
               {"ACCEPT o3 BUY 7@105",
                "TRADE x1 taker=o3 maker=o2 BUY 5@100 taker_left=2 maker_left=0", "FILL o2",
                "TRADE x2 taker=o3 maker=o1 BUY 2@101 taker_left=0 maker_left=3", "FILL o3"});
  const auto snap = h.ex.book(1)->snapshot();
  REQUIRE(snap.asks.size() == 1);
  CHECK_EQ(snap.asks[0].price, 101);
  CHECK_EQ(snap.asks[0].total_qty, 3);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "match: FIFO within a level; partially filled maker keeps its place") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 10));  // o1
  h.run(h.limit(2, Side::Sell, 100, 10));  // o2
  EXPECT_TRACE(h.run(h.limit(3, Side::Buy, 100, 3)),
               {"ACCEPT o3 BUY 3@100", "TRADE x1 taker=o3 maker=o1 BUY 3@100 taker_left=0 maker_left=7",
                "FILL o3"});
  EXPECT_TRACE(h.run(h.limit(3, Side::Buy, 100, 8)),
               {"ACCEPT o4 BUY 8@100", "TRADE x2 taker=o4 maker=o1 BUY 7@100 taker_left=1 maker_left=0",
                "FILL o1", "TRADE x3 taker=o4 maker=o2 BUY 1@100 taker_left=0 maker_left=9", "FILL o4"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "match: three-level sweep, residual rests at the limit (owner trace exercise)") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 3));  // o1
  h.run(h.limit(1, Side::Sell, 101, 4));  // o2
  h.run(h.limit(2, Side::Sell, 102, 5));  // o3
  EXPECT_TRACE(h.run(h.limit(3, Side::Buy, 102, 15)),
               {"ACCEPT o4 BUY 15@102",
                "TRADE x1 taker=o4 maker=o1 BUY 3@100 taker_left=12 maker_left=0", "FILL o1",
                "TRADE x2 taker=o4 maker=o2 BUY 4@101 taker_left=8 maker_left=0", "FILL o2",
                "TRADE x3 taker=o4 maker=o3 BUY 5@102 taker_left=3 maker_left=0", "FILL o3",
                "REST o4 BUY 3@102"});
  const auto snap = h.ex.book(1)->snapshot();
  CHECK(snap.asks.empty());
  REQUIRE(snap.bids.size() == 1);
  CHECK_EQ(snap.bids[0].orders[0].qty, 3);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "match: incoming sell consumes bids from the highest price") {
  H h;
  h.run(h.limit(1, Side::Buy, 99, 5));   // o1
  h.run(h.limit(1, Side::Buy, 100, 5));  // o2
  EXPECT_TRACE(h.run(h.limit(2, Side::Sell, 98, 7)),
               {"ACCEPT o3 SELL 7@98",
                "TRADE x1 taker=o3 maker=o2 SELL 5@100 taker_left=2 maker_left=0", "FILL o2",
                "TRADE x2 taker=o3 maker=o1 SELL 2@99 taker_left=0 maker_left=3", "FILL o3"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "match: non-crossing orders rest on both sides; book never crossed") {
  H h;
  h.run(h.limit(1, Side::Buy, 99, 5));
  EXPECT_TRACE(h.run(h.limit(2, Side::Sell, 100, 5)), {"ACCEPT o2 SELL 5@100", "REST o2 SELL 5@100"});
  CHECK_EQ(*h.ex.book(1)->best_bid(), 99);
  CHECK_EQ(*h.ex.book(1)->best_ask(), 100);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "tif: IOC executes what it can and cancels the residual") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 5));  // o1
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 100, 8, TimeInForce::IOC)),
               {"ACCEPT o2 BUY 8@100", "TRADE x1 taker=o2 maker=o1 BUY 5@100 taker_left=3 maker_left=0",
                "FILL o1", "CANCEL o2 BUY 3@100 IocResidual"});
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 99, 5, TimeInForce::IOC)),
               {"ACCEPT o3 BUY 5@99", "CANCEL o3 BUY 5@99 IocResidual"});
  CHECK_EQ(h.ex.book(1)->resting_count(), 0u);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "tif: FOK is all-or-nothing and respects its limit") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 5));  // o1
  h.run(h.limit(1, Side::Sell, 101, 5));  // o2
  const auto before = h.ex.book(1)->snapshot();
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 101, 11, TimeInForce::FOK)),
               {"ACCEPT o3 BUY 11@101", "CANCEL o3 BUY 11@101 FokUnfillable"});
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 100, 6, TimeInForce::FOK)),
               {"ACCEPT o4 BUY 6@100", "CANCEL o4 BUY 6@100 FokUnfillable"});
  CHECK(h.ex.book(1)->snapshot() == before);  // nothing executed, nothing moved
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 101, 10, TimeInForce::FOK)),
               {"ACCEPT o5 BUY 10@101", "TRADE x1 taker=o5 maker=o1 BUY 5@100 taker_left=5 maker_left=0",
                "FILL o1", "TRADE x2 taker=o5 maker=o2 BUY 5@101 taker_left=0 maker_left=0", "FILL o2",
                "FILL o5"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "market: bounded by collar, residual canceled, explicit rejections") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 5));  // o1
  h.run(h.limit(1, Side::Sell, 200, 5));  // o2, beyond 100 + collar 50
  EXPECT_TRACE(h.run(h.market(2, Side::Buy, 8)),
               {"ACCEPT o3 BUY 8@150", "TRADE x1 taker=o3 maker=o1 BUY 5@100 taker_left=3 maker_left=0",
                "FILL o1", "CANCEL o3 BUY 3@150 MarketResidual"});
  EXPECT_TRACE(h.run(h.market(2, Side::Sell, 1)), {"REJECT NoLiquidity"});
  Command gtc_market = h.market(2, Side::Buy, 1);
  gtc_market.tif = TimeInForce::GTC;
  EXPECT_TRACE(h.run(gtc_market), {"REJECT UnsupportedCombination"});
  Command priced_market = h.market(2, Side::Buy, 1);
  priced_market.price = 120;
  EXPECT_TRACE(h.run(priced_market), {"REJECT InvalidPrice"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "market: collar is bounded by the price band, including near int64 limits") {
  InstrumentSpec band = make_test_instrument(1);
  band.max_price = 1000;
  H h({band});
  h.run(h.limit(1, Side::Sell, 990, 5));
  EXPECT_TRACE(h.run(h.market(2, Side::Buy, 1)),
               {"ACCEPT o2 BUY 1@1000", "TRADE x1 taker=o2 maker=o1 BUY 1@990 taker_left=0 maker_left=4", "FILL o2"});
  h.run(h.limit(1, Side::Buy, 10, 5));  // o3; sell collar would go below min_price=1
  EXPECT_TRACE(h.run(h.market(2, Side::Sell, 1)),
               {"ACCEPT o4 SELL 1@1", "TRADE x2 taker=o4 maker=o3 SELL 1@10 taker_left=0 maker_left=4", "FILL o4"});
  EXPECT_CLEAN(h);

  InstrumentSpec extreme = make_test_instrument(1, 4);
  extreme.max_order_qty = 1;
  extreme.max_price = std::numeric_limits<std::int64_t>::max() - 1;
  extreme.min_price = extreme.max_price - 100;
  H x({extreme});
  x.run(x.limit(1, Side::Sell, extreme.max_price - 10, 1));
  // best + collar would overflow int64; checked add fails and the band bound applies.
  const auto t = x.run(x.market(2, Side::Buy, 1));
  REQUIRE(t.size() == 4);  // ACCEPT, TRADE, FILL maker, FILL taker
  CHECK_EQ(x.last[0].price, extreme.max_price);
  CHECK(x.last[1].type == EventType::TradeExecuted);
  EXPECT_CLEAN(x);
}

TEST_CASE(AGORA_TEST_LABEL "prices: negative prices are valid when the band allows them") {
  InstrumentSpec neg = make_test_instrument(1);
  neg.min_price = -1000;
  neg.max_price = 1000;
  H h({neg});
  h.run(h.limit(1, Side::Buy, -5, 3));
  EXPECT_TRACE(h.run(h.limit(2, Side::Sell, -10, 3)),
               {"ACCEPT o2 SELL 3@-10", "TRADE x1 taker=o2 maker=o1 SELL 3@-5 taker_left=0 maker_left=0", "FILL o1",
                "FILL o2"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "cancel: owner only, explicit result, no resurrection") {
  H h;
  h.run(h.limit(1, Side::Buy, 100, 10));  // o1
  EXPECT_TRACE(h.run(h.cancel(2, 1)), {"REJECT NotOwner o1"});
  EXPECT_TRACE(h.run(h.cancel(1, 1)), {"CANCEL o1 BUY 10@100 UserRequested"});
  EXPECT_TRACE(h.run(h.cancel(1, 1)), {"REJECT UnknownOrder o1"});
  EXPECT_TRACE(h.run(h.cancel(1, 0)), {"REJECT UnknownOrder"});
  h.run(h.limit(1, Side::Sell, 100, 1));  // o2
  h.run(h.limit(2, Side::Buy, 100, 1));   // o3 fills o2
  EXPECT_TRACE(h.run(h.cancel(1, 2)), {"REJECT UnknownOrder o2"});
  CHECK_EQ(h.ex.book(1)->resting_count(), 0u);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "cancel: orders are scoped to their instrument") {
  H h({make_test_instrument(1), make_test_instrument(2)});
  h.run(h.limit(1, Side::Buy, 100, 10, TimeInForce::GTC, 1));  // o1 on instrument 1
  EXPECT_TRACE(h.run(h.cancel(1, 1, 2)), {"REJECT UnknownOrder o1"});
  // Same price on another instrument never matches.
  EXPECT_TRACE(h.run(h.limit(2, Side::Sell, 100, 10, TimeInForce::GTC, 2)),
               {"ACCEPT o2 SELL 10@100", "REST o2 SELL 10@100"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "replace: loses time priority and receives a new identity") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 5));  // o1
  h.run(h.limit(2, Side::Sell, 100, 5));  // o2
  EXPECT_TRACE(h.run(h.replace(1, 1, 100, 5)),
               {"REPLACE o1->o3 SELL old_left=5 new=5@100", "REST o3 SELL 5@100"});
  const auto snap = h.ex.book(1)->snapshot();
  REQUIRE(snap.asks.size() == 1 && snap.asks[0].orders.size() == 2);
  CHECK_EQ(snap.asks[0].orders[0].id, 2u);
  CHECK_EQ(snap.asks[0].orders[1].id, 3u);
  EXPECT_TRACE(h.run(h.limit(3, Side::Buy, 100, 5)),
               {"ACCEPT o4 BUY 5@100", "TRADE x1 taker=o4 maker=o2 BUY 5@100 taker_left=0 maker_left=0", "FILL o2",
                "FILL o4"});
  EXPECT_TRACE(h.run(h.cancel(1, 1)), {"REJECT UnknownOrder o1"});  // old identity is terminal
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "replace: of a partially filled order sets a new total open quantity") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 10));  // o1
  h.run(h.limit(2, Side::Buy, 100, 4));    // o2 executes 4 of o1
  EXPECT_TRACE(h.run(h.replace(1, 1, 100, 8)),
               {"REPLACE o1->o3 SELL old_left=6 new=8@100", "REST o3 SELL 8@100"});
  EXPECT_CLEAN(h);  // auditor: o1 accepted 10 = executed 4 + replaced-out 6
}

TEST_CASE(AGORA_TEST_LABEL "replace: a crossing replacement trades immediately") {
  H h;
  h.run(h.limit(1, Side::Buy, 99, 5));    // o1
  h.run(h.limit(2, Side::Sell, 101, 5));  // o2
  EXPECT_TRACE(h.run(h.replace(2, 2, 99, 3)),
               {"REPLACE o2->o3 SELL old_left=5 new=3@99",
                "TRADE x1 taker=o3 maker=o1 SELL 3@99 taker_left=0 maker_left=2", "FILL o3"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "replace: validation order and ownership") {
  H h;
  h.run(h.limit(1, Side::Buy, 100, 5));  // o1
  EXPECT_TRACE(h.run(h.replace(1, 999, 0, 5)), {"REJECT InvalidPrice o999"});  // fields checked before lookup
  EXPECT_TRACE(h.run(h.replace(1, 1, 100, 0)), {"REJECT InvalidQty o1"});
  EXPECT_TRACE(h.run(h.replace(1, 999, 100, 5)), {"REJECT UnknownOrder o999"});
  EXPECT_TRACE(h.run(h.replace(2, 1, 100, 5)), {"REJECT NotOwner o1"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "validation: malformed fields are rejected without consuming identities") {
  H h;
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 0, 1)), {"REJECT InvalidPrice"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 1'000'001, 1)), {"REJECT InvalidPrice"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 0)), {"REJECT InvalidQty"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, -5)), {"REJECT InvalidQty"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1'000'001)), {"REJECT InvalidQty"});
  EXPECT_TRACE(h.run(h.limit(1, static_cast<Side>(7), 100, 1)), {"REJECT InvalidSide"});
  Command bad_type = h.limit(1, Side::Buy, 100, 1);
  bad_type.order_type = static_cast<OrderType>(9);
  EXPECT_TRACE(h.run(bad_type), {"REJECT InvalidOrderType"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1, static_cast<TimeInForce>(0))), {"REJECT InvalidTif"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1, TimeInForce::GTC, 42)), {"REJECT UnknownInstrument"});
  Command bad_cmd = h.limit(1, Side::Buy, 100, 1);
  bad_cmd.type = static_cast<CommandType>(77);
  EXPECT_TRACE(h.run(bad_cmd), {"REJECT InvalidCommandType"});
  // Rejections consumed no order ids: the next accepted order is o1.
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1)), {"ACCEPT o1 BUY 1@100", "REST o1 BUY 1@100"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "idempotency: exact retry is acknowledged, conflicting reuse is rejected") {
  H h;
  const Command c = h.limit(1, Side::Buy, 100, 10);
  EXPECT_TRACE(h.run(c), {"ACCEPT o1 BUY 10@100", "REST o1 BUY 10@100"});
  Command retry = c;
  retry.time = 5'000;  // retries legitimately arrive later
  EXPECT_TRACE(h.run(retry), {"DUPACK ingress=1"});
  CHECK_EQ(h.ex.book(1)->resting_count(), 1u);
  Command conflict = c;
  conflict.qty = 11;
  EXPECT_TRACE(h.run(conflict), {"REJECT DuplicateConflict"});
  Command other_source = c;
  other_source.source = 2;  // the key is (source, client id)
  EXPECT_TRACE(h.run(other_source), {"ACCEPT o2 BUY 10@100", "REST o2 BUY 10@100"});
  // A rejected command also consumes its id; retrying it returns the original outcome by reference.
  const Command bad = h.limit(1, Side::Buy, 0, 1);
  h.run(bad);
  const Seq bad_ingress = h.ex.commands_processed();
  h.run(bad);
  CHECK(h.last.size() == 1 && h.last[0].type == EventType::DuplicateAck && h.last[0].ref_seq == bad_ingress);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "idempotency: bounded table refuses new keys explicitly") {
  ExchangeConfig cfg;
  cfg.dedup_capacity = 2;
  H h({make_test_instrument(1)}, cfg);
  const Command a = h.limit(1, Side::Buy, 100, 1);
  h.run(a);
  h.run(h.limit(1, Side::Buy, 99, 1));
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 98, 1)), {"REJECT DedupCapacityExhausted"});
  EXPECT_TRACE(h.run(a), {"DUPACK ingress=1"});  // known keys still deduplicate
  CHECK_EQ(h.ex.book(1)->resting_count(), 2u);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "capacity: full book refuses GTC admission atomically; IOC/FOK/replace still work") {
  H h({make_test_instrument(1, 2)});
  h.run(h.limit(1, Side::Buy, 100, 5));  // o1
  h.run(h.limit(1, Side::Buy, 99, 5));   // o2
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 98, 1)), {"REJECT BookCapacityExhausted"});
  // Conservative policy: a GTC is refused even if it would have fully filled.
  EXPECT_TRACE(h.run(h.limit(2, Side::Sell, 100, 1)), {"REJECT BookCapacityExhausted"});
  EXPECT_TRACE(h.run(h.limit(2, Side::Sell, 100, 1, TimeInForce::IOC)),
               {"ACCEPT o3 SELL 1@100", "TRADE x1 taker=o3 maker=o1 SELL 1@100 taker_left=0 maker_left=4", "FILL o3"});
  EXPECT_TRACE(h.run(h.replace(1, 2, 97, 5)), {"REPLACE o2->o4 BUY old_left=5 new=5@97", "REST o4 BUY 5@97"});
  h.run(h.cancel(1, 4));
  EXPECT_TRACE(h.run(h.limit(2, Side::Buy, 98, 1)), {"ACCEPT o5 BUY 1@98", "REST o5 BUY 1@98"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "session: close expires resting orders in id order; closed venue refuses new risk") {
  H h;
  h.run(h.limit(1, Side::Buy, 100, 1));   // o1
  h.run(h.limit(2, Side::Sell, 105, 2));  // o2
  h.run(h.limit(1, Side::Buy, 101, 3));   // o3
  EXPECT_TRACE(h.run(h.session(SessionState::Closed)),
               {"SESSION Closed", "CANCEL o1 BUY 1@100 SessionEnd", "CANCEL o2 SELL 2@105 SessionEnd",
                "CANCEL o3 BUY 3@101 SessionEnd"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1)), {"REJECT SessionClosed"});
  EXPECT_TRACE(h.run(h.replace(1, 1, 100, 1)), {"REJECT SessionClosed o1"});
  EXPECT_TRACE(h.run(h.cancel(1, 1)), {"REJECT UnknownOrder o1"});
  EXPECT_TRACE(h.run(h.session(SessionState::Closed)), {"REJECT InvalidSessionState"});
  EXPECT_TRACE(h.run(h.session(static_cast<SessionState>(9))), {"REJECT InvalidSessionState"});
  EXPECT_TRACE(h.run(h.session(SessionState::Continuous)), {"SESSION Continuous"});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1)), {"ACCEPT o4 BUY 1@100", "REST o4 BUY 1@100"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "identity: order id space exhaustion is an explicit rejection") {
  ExchangeConfig cfg;
  cfg.first_order_id = std::numeric_limits<OrderId>::max() - 2;
  H h({make_test_instrument(1)}, cfg);
  h.run(h.limit(1, Side::Buy, 100, 1));
  CHECK_EQ(h.last[0].order_id, std::numeric_limits<OrderId>::max() - 2);
  h.run(h.limit(1, Side::Buy, 100, 1));
  CHECK_EQ(h.last[0].order_id, std::numeric_limits<OrderId>::max() - 1);
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1)), {"REJECT OrderIdExhausted"});
  EXPECT_TRACE(h.run(h.replace(1, std::numeric_limits<OrderId>::max() - 1, 100, 2)),
               {"REJECT OrderIdExhausted o18446744073709551614"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "self-trade: V1 has no self-trade prevention; same-source orders match") {
  H h;
  h.run(h.limit(1, Side::Sell, 100, 5));
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 5)),
               {"ACCEPT o2 BUY 5@100", "TRADE x1 taker=o2 maker=o1 BUY 5@100 taker_left=0 maker_left=0", "FILL o1",
                "FILL o2"});
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "envelope: sequences contiguous, causation and logical time propagated") {
  H h;
  h.run(Command::limit(1, 1, 10, Side::Sell, 100, 5, TimeInForce::GTC, 1'000));
  h.run(Command::limit(1, 2, 10, Side::Buy, 0, 5, TimeInForce::GTC, 2'000));  // rejected: still sequenced
  h.run(Command::limit(1, 2, 11, Side::Buy, 100, 5, TimeInForce::GTC, 3'000));
  REQUIRE(h.all.size() == 2 + 1 + 4);
  for (std::size_t i = 0; i < h.all.size(); ++i) CHECK_EQ(h.all[i].event_seq, i + 1);
  CHECK_EQ(h.all[2].ingress_seq, 2u);
  CHECK_EQ(h.all[2].time, 2'000);
  CHECK_EQ(h.all[4].ingress_seq, 3u);
  CHECK_EQ(h.all[4].source, 2u);
  CHECK_EQ(h.all[4].client_cmd_id, 11u);
  CHECK_EQ(h.all[4].other_source, 1u);  // maker's source on the trade
  CHECK_EQ(h.all[4].exec_id, 1u);
  CHECK_EQ(h.all[4].time, 3'000);
  EXPECT_CLEAN(h);
}

TEST_CASE(AGORA_TEST_LABEL "instrument: registration rejects duplicates and invalid specs") {
  Exchange<AGORA_TEST_BOOK> ex;
  CHECK(ex.add_instrument(make_test_instrument(1)) == SpecError::None);
  CHECK(ex.add_instrument(make_test_instrument(1)) == SpecError::DuplicateInstrument);
  InstrumentSpec bad = make_test_instrument(2);
  bad.max_order_qty = 0;
  CHECK(ex.add_instrument(bad) == SpecError::BadMaxQty);
  CHECK(ex.book(2) == nullptr);
}

TEST_CASE(AGORA_TEST_LABEL "session: an instrument may start Closed") {
  InstrumentSpec s = make_test_instrument(1);
  s.initial_session = SessionState::Closed;
  H h({s});
  EXPECT_TRACE(h.run(h.limit(1, Side::Buy, 100, 1)), {"REJECT SessionClosed"});
  EXPECT_CLEAN(h);
}
