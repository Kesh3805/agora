// Market data: framing, message format, reconstruction, gaps and recovery.

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "agora/core/checked.hpp"
#include "agora/core/rng.hpp"
#include "agora/feed/capture.hpp"
#include "../framework/test.hpp"
#include "../support/feed_run.hpp"

using namespace agora;
using namespace agora::feed;
using agora::testing::empty_books;
using agora::testing::FeedRun;
using agora::testing::Images;
using agora::testing::kSession;
using agora::testing::Packet;
using agora::testing::record_feed;
using agora::testing::same_books;

namespace {

MdEvent add(OrderId id, Side side, Price px, Qty qty, InstrumentId inst = 1) {
  MdEvent e;
  e.kind = MdKind::Add;
  e.instrument = inst;
  e.order = id;
  e.side = side;
  e.price = px;
  e.qty = qty;
  return e;
}
MdEvent on_order(MdKind kind, OrderId id, Qty qty = 0, InstrumentId inst = 1) {
  MdEvent e;
  e.kind = kind;
  e.instrument = inst;
  e.order = id;
  e.qty = qty;
  if (kind == MdKind::Execute) e.exec = 1;
  return e;
}
MdEvent replace(OrderId id, OrderId new_id, Price px, Qty qty) {
  MdEvent e = on_order(MdKind::Replace, id, qty);
  e.new_order = new_id;
  e.price = px;
  return e;
}
std::vector<MdEvent> one_of_each() {
  MdEvent trade = on_order(MdKind::Trade, 0, 4);
  trade.exec = 9;
  trade.price = -5;
  MdEvent status = on_order(MdKind::Status, 0);
  status.session = SessionState::Closed;
  std::vector<MdEvent> all{add(7, Side::Sell, 101, 5), on_order(MdKind::Execute, 7, 2), on_order(MdKind::Reduce, 7, 1),
                           on_order(MdKind::Delete, 7), replace(7, 8, -3, 6), trade, status};
  for (MdEvent& e : all) e.time = 1'000;
  return all;
}
Packet bytes_of(const MdEvent& e) {
  Packet b;
  encode(e, b);
  return b;
}
Packet packet_of(std::uint64_t first_seq, const std::vector<MdEvent>& events) {
  MoldWriter w(kSession, first_seq, 4096);
  for (const MdEvent& e : events) CHECK(w.add(bytes_of(e)));
  return w.take();
}
// Order ids of one side, best level first, front of each queue first.
std::string ids(const Reconstructor& r, Side side) {
  std::string s;
  const BookSnapshot b = *r.snapshot(1);
  for (const SnapshotLevel& l : side == Side::Buy ? b.bids : b.asks) {
    s += std::to_string(l.price) + ":";
    for (const SnapshotOrder& o : l.orders) s += " " + std::to_string(o.id) + "x" + std::to_string(o.qty);
    s += "; ";
  }
  return s;
}

}  // namespace

// ---- framing ---------------------------------------------------------------

TEST_CASE("mold: a packet written by hand from the document") {
  const Packet p{'S', 'E', 'S', 'S', 'I', 'O', 'N', '0', '0', '1',  // session
                 0, 0, 0, 0, 0, 0, 1, 2,                            // sequence 258
                 0, 2,                                              // two messages
                 0, 3, 'a', 'b', 'c', 0, 0};                        // "abc" and an empty one
  MoldPacket m;
  REQUIRE(parse(p, m) == MoldStatus::Ok);
  CHECK_EQ(m.first_seq, 258u);
  CHECK_EQ(m.messages(), 2u);
  auto blocks = m.blocks;
  std::span<const std::uint8_t> msg;
  REQUIRE(next_message(blocks, msg));
  CHECK(std::string(msg.begin(), msg.end()) == "abc");
  REQUIRE(next_message(blocks, msg));
  CHECK(msg.empty());
  CHECK(!next_message(blocks, msg));

  MoldWriter w({'S', 'E', 'S', 'S', 'I', 'O', 'N', '0', '0', '1'}, 258, 100);
  CHECK(w.add(std::vector<std::uint8_t>{'a', 'b', 'c'}));
  CHECK(w.add({}));
  CHECK(w.take() == p);
  CHECK_EQ(w.next_seq(), 260u);
}

TEST_CASE("mold: heartbeat and end of session carry the next sequence number") {
  MoldWriter w(kSession, 5, 100);
  CHECK(w.add(std::vector<std::uint8_t>{1}));
  bool threw = false;
  try {
    (void)w.end_of_session();
  } catch (const std::logic_error&) {
    threw = true;
  }
  CHECK(threw);
  (void)w.take();
  MoldPacket m;
  REQUIRE(parse(w.take(), m) == MoldStatus::Ok);
  CHECK(m.count == 0 && m.first_seq == 6);
  REQUIRE(parse(w.end_of_session(), m) == MoldStatus::Ok);
  CHECK(m.end_of_session() && m.first_seq == 6 && m.messages() == 0);
}

TEST_CASE("mold: every truncation and every extension is refused") {
  const Packet good = packet_of(1, one_of_each());
  MoldPacket m;
  REQUIRE(parse(good, m) == MoldStatus::Ok);
  for (std::size_t n = 0; n < good.size(); ++n) {
    const MoldStatus s = parse(std::span(good).first(n), m);
    CHECK(s == (n < kMoldHeaderBytes ? MoldStatus::ShortHeader : MoldStatus::ShortBlock));
  }
  MoldWriter w(kSession, 1, 100);
  for (Packet p : {good, w.take(), w.end_of_session()}) {
    p.push_back(0);
    CHECK(parse(p, m) == MoldStatus::TrailingBytes);
  }
}

TEST_CASE("mold: a sequence number that would wrap is refused") {
  const auto top = std::numeric_limits<std::uint64_t>::max();
  MoldPacket m;
  CHECK(parse(packet_of(top, one_of_each()), m) == MoldStatus::SeqOverflow);
  CHECK(parse(packet_of(top - 7, one_of_each()), m) == MoldStatus::Ok);
}

TEST_CASE("mold: the writer fills a packet exactly and no further") {
  MoldWriter w(kSession, 1, kMoldHeaderBytes + 10);
  const std::vector<std::uint8_t> three(3), nine(9);
  CHECK(w.add(three));
  CHECK(w.add(three));
  CHECK(!w.add({}));
  CHECK_EQ(w.take().size(), kMoldHeaderBytes + 10);
  bool threw = false;
  try {
    (void)w.add(nine);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);
}

TEST_CASE("capture: packets survive a file, and every cut or foreign header is noticed") {
  Packet file;
  begin_capture(file);
  std::set<std::size_t> ends{file.size()};
  const std::vector<Packet> packets{packet_of(1, one_of_each()), {}, {1, 2, 3}};
  for (const Packet& p : packets) {
    append_packet(p, file);
    ends.insert(file.size());
  }
  for (std::size_t n = 0; n <= file.size(); ++n) {
    CaptureReader r(std::span<const std::uint8_t>(file).first(n));
    const CaptureStatus opened = r.open();
    CHECK(opened == (n < kCaptureHeaderBytes ? CaptureStatus::CutOff : CaptureStatus::Ok));
    if (opened != CaptureStatus::Ok) continue;
    std::span<const std::uint8_t> p;
    std::size_t i = 0;
    CaptureStatus s{};
    for (; (s = r.next(p)) == CaptureStatus::Ok; ++i)
      CHECK(std::equal(p.begin(), p.end(), packets[i].begin(), packets[i].end()));
    CHECK(s == (ends.contains(n) ? CaptureStatus::End : CaptureStatus::CutOff));
  }
  for (std::size_t i = 0; i < kCaptureHeaderBytes; ++i) {
    Packet bad = file;
    bad[i] ^= 1;
    CHECK(CaptureReader(bad).open() == CaptureStatus::BadHeader);
  }
}

// ---- messages --------------------------------------------------------------

TEST_CASE("md: one message written by hand, and every kind survives a round trip") {
  const Packet expected{1,                              // Add
                        1, 0, 0, 0,                     // instrument
                        0xE8, 3, 0, 0, 0, 0, 0, 0,      // time 1000
                        7, 0, 0, 0, 0, 0, 0, 0, 2,      // order 7, sell
                        101, 0, 0, 0, 0, 0, 0, 0,       // price
                        5, 0, 0, 0, 0, 0, 0, 0};        // quantity
  CHECK(bytes_of(one_of_each()[0]) == expected);
  for (const MdEvent& e : one_of_each()) {
    const Packet b = bytes_of(e);
    CHECK(b.size() <= kMaxMdBytes);
    MdEvent back;
    CHECK(decode(b, back) == MdDecode::Ok);
    CHECK(back == e);
    for (std::size_t n = 0; n < b.size(); ++n) CHECK(decode(std::span(b).first(n), back) == MdDecode::Length);
    Packet longer = b;
    longer.push_back(0);
    CHECK(decode(longer, back) == MdDecode::Length);
  }
}

TEST_CASE("md: impossible fields and unknown kinds are refused") {
  const auto status = [](const MdEvent& e) {
    MdEvent out;
    return decode(bytes_of(e), out);
  };
  for (const MdEvent& good : one_of_each()) {
    REQUIRE(status(good) == MdDecode::Ok);
    MdEvent e = good;
    if (good.order != 0) {
      e.order = 0;
      CHECK(status(e) == MdDecode::BadField);
      e = good;
    }
    if (good.new_order != 0) {
      e.new_order = 0;
      CHECK(status(e) == MdDecode::BadField);
      e = good;
    }
    if (good.exec != 0) {
      e.exec = 0;
      CHECK(status(e) == MdDecode::BadField);
      e = good;
    }
    if (good.qty != 0) {
      for (const Qty q : {Qty{0}, Qty{-1}}) {
        e.qty = q;
        CHECK(status(e) == MdDecode::BadField);
      }
      e = good;
    }
    if (good.kind == MdKind::Add) {
      e.side = static_cast<Side>(3);
      CHECK(status(e) == MdDecode::BadField);
    }
    if (good.kind == MdKind::Status) {
      e.session = static_cast<SessionState>(0);
      CHECK(status(e) == MdDecode::BadField);
    }
  }
  MdEvent out;
  for (int k = 0; k < 256; ++k) {
    if (k >= 1 && k <= 7) continue;
    CHECK(decode(Packet(20, static_cast<std::uint8_t>(k)), out) == MdDecode::UnknownKind);
  }
}

TEST_CASE("md: random bytes decode only to what encodes back to the same bytes") {
  Rng rng(1);
  std::size_t accepted = 0;
  for (int i = 0; i < 200'000; ++i) {
    Packet b = bytes_of(one_of_each()[rng.below(7)]);
    const std::uint64_t changes = rng.below(4);
    for (std::uint64_t c = 0; c < changes; ++c) b[rng.below(b.size())] = static_cast<std::uint8_t>(rng.below(256));
    if (rng.chance(1, 10)) b.resize(rng.below(60));
    MdEvent e;
    if (decode(b, e) != MdDecode::Ok) continue;
    ++accepted;
    CHECK(bytes_of(e) == b);
  }
  CHECK(accepted > 50'000 && accepted < 200'000);
}

// ---- publishing ------------------------------------------------------------

TEST_CASE("publish: only what the public could see, in an order that can be applied") {
  Exchange<reference::RefBook> ex{ExchangeConfig{}};
  REQUIRE(ex.add_instrument(make_test_instrument(1, 8)) == SpecError::None);
  ClientCmdId cid = 0;
  const auto kinds = [&](Command c) {
    c.client_cmd_id = ++cid;
    std::vector<Event> events;
    std::vector<MdEvent> out;
    ex.process(c, events);
    publish(events, out);
    std::string s;
    for (const MdEvent& m : out) s += std::string(to_string(m.kind)) + std::to_string(m.order) + " ";
    return s;
  };
  CHECK(kinds(Command::limit(1, 1, 0, Side::Sell, 101, 5)) == "Add1 ");
  CHECK(kinds(Command::limit(1, 1, 0, Side::Sell, 102, 5)) == "Add2 ");
  CHECK(kinds(Command::limit(1, 2, 0, Side::Buy, 99, 5)) == "Add3 ");
  // An IOC whose rest is canceled was never displayed; nor was a refused FOK.
  CHECK(kinds(Command::limit(1, 2, 0, Side::Buy, 101, 7, TimeInForce::IOC)) == "Execute1 ");
  CHECK(kinds(Command::limit(1, 2, 0, Side::Buy, 102, 9, TimeInForce::FOK)) == "");
  // A replace that only rests is one message; one that trades is not.
  CHECK(kinds(Command::replace(1, 2, 0, 3, 100, 8)) == "Replace3 ");
  CHECK(kinds(Command::replace(1, 2, 0, 6, 102, 8)) == "Delete6 Execute2 Add7 ");
  CHECK(kinds(Command::cancel(1, 9, 0, 7)) == "");  // not the owner
  CHECK(kinds(Command::set_session(1, 9, 0, SessionState::Closed)) == "Status0 Delete7 ");
}

// ---- reconstruction --------------------------------------------------------

TEST_CASE("reconstructor: executions and reductions keep the place in the queue, a replace loses it") {
  Reconstructor r = empty_books();
  for (OrderId id = 1; id <= 3; ++id) CHECK(r.apply(add(id, Side::Buy, 100, 10)) == ApplyError::None);
  CHECK(r.apply(add(4, Side::Buy, 101, 1)) == ApplyError::None);
  CHECK(r.apply(on_order(MdKind::Execute, 1, 4)) == ApplyError::None);
  CHECK(r.apply(on_order(MdKind::Reduce, 2, 3)) == ApplyError::None);
  CHECK(ids(r, Side::Buy) == "101: 4x1; 100: 1x6 2x7 3x10; ");
  CHECK(r.apply(replace(1, 5, 100, 6)) == ApplyError::None);
  CHECK(ids(r, Side::Buy) == "101: 4x1; 100: 2x7 3x10 5x6; ");
  CHECK_EQ(r.snapshot(1)->bids[1].total_qty, 23);
  CHECK(r.apply(on_order(MdKind::Reduce, 2, 7)) == ApplyError::None);  // all of it: gone
  CHECK(r.apply(on_order(MdKind::Delete, 4)) == ApplyError::None);
  CHECK(ids(r, Side::Buy) == "100: 3x10 5x6; ");
  MdEvent trade = on_order(MdKind::Trade, 0, 4);
  trade.exec = 1;
  trade.price = 100;
  CHECK(r.apply(trade) == ApplyError::None);
  CHECK(ids(r, Side::Buy) == "100: 3x10 5x6; ");
  // Crossing orders are not matched: that is the venue's business.
  CHECK(r.apply(add(6, Side::Sell, 90, 5)) == ApplyError::None);
  CHECK(ids(r, Side::Sell) == "90: 6x5; ");
  CHECK_EQ(r.order_count(), 3u);
}

TEST_CASE("reconstructor: a message that contradicts the book is refused and changes nothing") {
  Reconstructor r = empty_books(3);
  CHECK(r.apply(add(1, Side::Buy, 100, 10)) == ApplyError::None);
  CHECK(r.apply(add(2, Side::Buy, 100, checked::kMax - 10)) == ApplyError::None);
  const BookSnapshot before = *r.snapshot(1);
  const auto refused = [&](const MdEvent& e, ApplyError why) {
    CHECK(r.apply(e) == why);
    CHECK(r.snapshot(1) == before && r.snapshot(2)->order_count() == 0 && r.order_count() == 2);
  };
  refused(add(3, Side::Buy, 100, 1, 9), ApplyError::UnknownInstrument);
  refused(add(1, Side::Sell, 200, 1, 2), ApplyError::DuplicateOrder);
  refused(add(3, Side::Buy, 100, 1), ApplyError::QtyOverflow);
  refused(on_order(MdKind::Execute, 1, 11), ApplyError::TooMuchQty);
  refused(on_order(MdKind::Reduce, 1, 11), ApplyError::TooMuchQty);
  refused(replace(1, 2, 101, 1), ApplyError::DuplicateOrder);
  refused(replace(1, 1, 101, 1), ApplyError::DuplicateOrder);
  for (const MdKind k : {MdKind::Execute, MdKind::Reduce, MdKind::Delete, MdKind::Replace}) {
    MdEvent e = on_order(k, 7, 1);
    e.new_order = 8;
    refused(e, ApplyError::UnknownOrder);
    e.order = 1;
    e.instrument = 2;
    refused(e, ApplyError::WrongInstrument);
  }
  CHECK(r.apply(add(3, Side::Sell, 200, 1)) == ApplyError::None);
  CHECK(r.apply(add(4, Side::Sell, 200, 1)) == ApplyError::TooManyOrders);
  CHECK(r.apply(replace(3, 4, 201, 1)) == ApplyError::None);  // at the bound, but none is added
}

TEST_CASE("reconstructor: snapshots that contradict themselves are refused") {
  Reconstructor r = empty_books(4);
  CHECK(r.apply(add(1, Side::Buy, 100, 10)) == ApplyError::None);
  const BookSnapshot before = *r.snapshot(1);
  BookSnapshot good;
  good.bids = {{101, 3, {{5, 0, 1}, {6, 0, 2}}}, {99, 4, {{7, 0, 4}}}};
  good.asks = {{102, 5, {{8, 0, 5}}}};
  const auto with = [&](auto change) {
    Images images{{1, SessionState::Closed, good}};
    change(images);
    return r.restore(images);
  };
  CHECK(with([](Images& i) { i[0].book.bids[0].total_qty = 4; }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].book.bids[1].price = 101; }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].book.bids[0].orders[0].id = 8; }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].book.bids[0].orders[0].id = 0; }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].book.asks[0] = {102, 0, {{8, 0, 0}}}; }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].book.asks.push_back({103, 0, {}}); }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].session = static_cast<SessionState>(9); }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i.push_back(i[0]); }) == ApplyError::BadSnapshot);
  CHECK(with([](Images& i) { i[0].book.asks.push_back({103, 1, {{9, 0, 1}}}); }) == ApplyError::TooManyOrders);
  CHECK(r.snapshot(1) == before);

  CHECK(with([](Images&) {}) == ApplyError::None);
  CHECK(r.snapshot(1) == good && r.session(1) == SessionState::Closed && !r.snapshot(2));
  CHECK(r.apply(on_order(MdKind::Execute, 6, 1)) == ApplyError::None);  // the index works too
  CHECK(ids(r, Side::Buy) == "101: 5x1 6x1; 99: 7x4; ");
}

TEST_CASE("feed: the rebuilt books equal the exchange's after every command") {
  std::map<MdKind, std::uint64_t> kinds;
  std::uint64_t compared = 0;
  for (std::uint64_t seed = 1; seed <= 24; ++seed) {
    // One message per packet, so that every command boundary is visible.
    const FeedRun run = record_feed(seed, 2000, kMoldHeaderBytes + 2 + kMaxMdBytes);
    FeedHandler h(kSession, 1, empty_books());
    for (const Packet& p : run.packets) {
      h.on_packet(p);
      if (h.state() == FeedState::Invalid || h.state() == FeedState::Gapped) FAIL(h.why());
      const auto t = run.truth.find(h.last_seq());
      if (t == run.truth.end()) continue;
      ++compared;
      if (!same_books(h.books(), t->second))
        FAIL("seed " + std::to_string(seed) + ": books differ after message " + std::to_string(h.last_seq()));
    }
    CHECK(h.state() == FeedState::Ended);
    CHECK_EQ(h.last_seq(), run.messages);
    CHECK(h.coverage() == (std::vector<FeedHandler::Range>{{1, run.messages}}));
    for (const auto& [k, n] : run.kinds) kinds[k] += n;
  }
  // The venue has no partial cancel and no undisplayed trades; those two are tested by hand above.
  for (const MdKind k : {MdKind::Add, MdKind::Execute, MdKind::Delete, MdKind::Replace, MdKind::Status})
    CHECK(kinds[k] > 0);
  std::printf("  feed: %llu comparisons with the exchange, %llu adds, %llu executions, %llu replaces\n",
              static_cast<unsigned long long>(compared), static_cast<unsigned long long>(kinds[MdKind::Add]),
              static_cast<unsigned long long>(kinds[MdKind::Execute]),
              static_cast<unsigned long long>(kinds[MdKind::Replace]));
}

TEST_CASE("reconstructor: kinds from other sources; AGORA-MD refuses to write them") {
  Reconstructor r(10);
  MdEvent list = on_order(MdKind::List, 0);
  list.session = SessionState::Closed;
  CHECK(r.apply(add(1, Side::Buy, 100, 5)) == ApplyError::UnknownInstrument);
  CHECK(r.apply(list) == ApplyError::None && r.session(1) == SessionState::Closed);
  CHECK(r.apply(add(1, Side::Buy, 100, 5)) == ApplyError::None);
  list.session = SessionState::Continuous;
  CHECK(r.apply(list) == ApplyError::None);  // listed again: nothing changes
  CHECK(r.session(1) == SessionState::Closed && ids(r, Side::Buy) == "100: 1x5; ");
  MdEvent at = on_order(MdKind::ExecuteAt, 1, 2);
  at.price = 99;
  CHECK(r.apply(at) == ApplyError::None && ids(r, Side::Buy) == "100: 1x3; ");
  MdEvent hidden = on_order(MdKind::Execute, 1, 2);
  hidden.printable = false;
  for (const MdEvent& e : {list, at, hidden}) {
    bool threw = false;
    try {
      (void)bytes_of(e);
    } catch (const std::invalid_argument&) {
      threw = true;
    }
    CHECK(threw);
  }
}

// ---- gaps and recovery -----------------------------------------------------

TEST_CASE("handler: a lost packet stops the books, and the missing messages resume them") {
  const Packet a = packet_of(1, {add(1, Side::Buy, 100, 5), add(2, Side::Buy, 100, 5)});
  const Packet b = packet_of(3, {on_order(MdKind::Delete, 1)});
  const Packet c = packet_of(4, {add(3, Side::Sell, 105, 5)});
  FeedHandler h(kSession, 1, empty_books());
  CHECK(h.on_packet(a) == FeedState::Live);
  CHECK(h.on_packet(c) == FeedState::Gapped);
  CHECK(h.last_seq() == 2 && h.highest_seen() == 4 && h.books().order_count() == 2);
  CHECK(h.on_packet(a) == FeedState::Gapped);  // old news does not close the gap
  CHECK(h.on_packet(b) == FeedState::Gapped);  // 4 was not kept
  CHECK_EQ(h.last_seq(), 3u);
  CHECK(h.on_packet(c) == FeedState::Live);
  CHECK(ids(h.books(), Side::Buy) == "100: 2x5; " && ids(h.books(), Side::Sell) == "105: 3x5; ");
  CHECK(h.counts().gaps == 1 && h.counts().messages == 4 && h.counts().repeated == 2);
  // A packet that overlaps what is known delivers only its new part.
  CHECK(h.on_packet(packet_of(4, {add(3, Side::Sell, 105, 5), on_order(MdKind::Delete, 3)})) == FeedState::Live);
  CHECK(h.last_seq() == 5 && h.books().order_count() == 1);
}

TEST_CASE("handler: loss at the very end is noticed by a heartbeat or the end of the session") {
  MoldWriter w(kSession, 3, 100);
  for (const Packet& last : {w.take(), w.end_of_session()}) {
    FeedHandler h(kSession, 1, empty_books());
    CHECK(h.on_packet(packet_of(1, {add(1, Side::Buy, 100, 5)})) == FeedState::Live);
    CHECK(h.on_packet(last) == FeedState::Gapped);
    const bool ended = last == w.end_of_session();
    CHECK(h.on_packet(packet_of(2, {add(2, Side::Buy, 100, 5)})) == (ended ? FeedState::Ended : FeedState::Live));
  }
}

TEST_CASE("handler: nothing is believed after an impossible message until a restart") {
  const Packet first = packet_of(1, {add(1, Side::Buy, 100, 5)});
  Packet unknown = packet_of(2, {add(2, Side::Buy, 100, 5), add(3, Side::Buy, 100, 5)});
  unknown[kMoldHeaderBytes + 2] = 200;  // the kind of message 2
  const Packet impossible = packet_of(2, {on_order(MdKind::Delete, 9), add(3, Side::Buy, 100, 5)});
  for (const Packet& bad : {unknown, impossible}) {
    FeedHandler h(kSession, 1, empty_books());
    CHECK(h.on_packet(first) == FeedState::Live);
    CHECK(h.on_packet(bad) == FeedState::Invalid);
    CHECK(!h.why().empty());
    CHECK(h.on_packet(packet_of(4, {add(4, Side::Buy, 100, 5)})) == FeedState::Invalid);
    CHECK(h.last_seq() == 1 && h.books().order_count() == 1);

    BookSnapshot image;
    image.bids = {{100, 10, {{1, 0, 5}, {3, 0, 5}}}};
    Images images{{1, SessionState::Continuous, image}, {2, SessionState::Continuous, {}}};
    CHECK(!h.restart(0, images));  // older than what was applied
    images[0].book.bids[0].total_qty = 9;
    CHECK(!h.restart(3, images));
    CHECK(h.state() == FeedState::Invalid && h.last_seq() == 1 && h.books().order_count() == 1);
    images[0].book.bids[0].total_qty = 10;
    CHECK(h.restart(3, images));
    CHECK(h.state() == FeedState::Gapped);  // message 4 exists
    CHECK(h.on_packet(packet_of(4, {add(4, Side::Buy, 100, 5)})) == FeedState::Live);
    CHECK(ids(h.books(), Side::Buy) == "100: 1x5 3x5 4x5; ");
    CHECK(h.coverage() == (std::vector<FeedHandler::Range>{{1, 1}, {4, 4}}));  // 2 and 3 were never applied
  }
}

TEST_CASE("handler: foreign, malformed and late packets") {
  FeedHandler h(kSession, 1, empty_books());
  MoldSession other = kSession;
  other[0] = 'X';
  MoldWriter w(other, 50, 100);
  CHECK(h.on_packet(w.take()) == FeedState::Live);
  Packet broken = packet_of(1, {add(1, Side::Buy, 100, 5)});
  broken.pop_back();
  CHECK(h.on_packet(broken) == FeedState::Live);  // dropped; the next packet shows the gap
  CHECK(h.counts().other_session == 1 && h.counts().malformed_packets == 1 && h.last_seq() == 0);
  CHECK(h.on_packet(packet_of(2, {add(2, Side::Buy, 100, 5)})) == FeedState::Gapped);

  FeedHandler e(kSession, 1, empty_books());
  MoldWriter done(kSession, 1, 100);
  CHECK(e.on_packet(done.end_of_session()) == FeedState::Ended);
  CHECK(e.on_packet(done.end_of_session()) == FeedState::Ended);
  CHECK(e.on_packet(packet_of(1, {add(1, Side::Buy, 100, 5)})) == FeedState::Invalid);
  bool threw = false;
  try {
    FeedHandler zero(kSession, 0, empty_books());
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);
}

TEST_CASE("feed: a channel that loses, repeats and reorders never yields a wrong book") {
  std::uint64_t gaps = 0, refilled = 0, restarted = 0, holes = 0, compared = 0;
  for (std::uint64_t seed = 1; seed <= 60; ++seed) {
    const FeedRun run = record_feed(seed, 600);
    Rng rng(seed);
    std::vector<Packet> sent;
    for (const Packet& p : run.packets) {
      if (rng.chance(1, 20)) continue;
      sent.push_back(p);
      if (rng.chance(1, 20)) sent.push_back(p);
      if (sent.size() > 1 && rng.chance(1, 20)) std::swap(sent.back(), sent[sent.size() - 2]);
    }
    sent.push_back(run.packets.back());  // the end is repeated until it arrives

    FeedHandler h(kSession, 1, empty_books());
    const auto check = [&] {
      if (h.state() == FeedState::Invalid) FAIL("seed " + std::to_string(seed) + ": " + h.why());
      // Live promises that nothing is known to be missing, and Gapped that something is.
      CHECK((h.state() == FeedState::Gapped) == (h.highest_seen() > h.last_seq()));
      const auto t = run.truth.find(h.last_seq());
      if (t == run.truth.end()) return;
      ++compared;
      if (!same_books(h.books(), t->second)) FAIL("seed " + std::to_string(seed) + ": wrong book");
    };
    std::uint64_t unknown = 0;
    for (const Packet& p : sent) {
      h.on_packet(p);
      check();
      if (h.state() != FeedState::Gapped || !rng.chance(1, 3)) continue;
      if (rng.chance(1, 2)) {  // the sender still has the packets
        for (const Packet& again : run.packets) {
          MoldPacket m;
          REQUIRE(parse(again, m) == MoldStatus::Ok);
          if (m.first_seq + m.messages() <= h.highest_seen() + 1) h.on_packet(again);
        }
        ++refilled;
      } else {  // it does not: start again from a snapshot, sometimes one ahead of us
        auto t = run.truth.lower_bound(h.last_seq() + 1);
        for (std::uint64_t skip = rng.below(4); skip > 0 && t != run.truth.end() && std::next(t) != run.truth.end(); --skip) ++t;
        if (t == run.truth.end()) continue;
        unknown += t->first - h.last_seq();
        CHECK(h.restart(t->first, t->second));
        ++restarted;
      }
      check();
    }
    for (const Packet& p : run.packets) h.on_packet(p);
    check();
    CHECK(h.state() == FeedState::Ended);
    CHECK_EQ(h.last_seq(), run.messages);
    CHECK_EQ(h.counts().messages + unknown, run.messages);
    std::uint64_t covered = 0;
    for (const auto& r : h.coverage()) covered += r.last - r.first + 1;
    CHECK_EQ(covered, h.counts().messages);
    gaps += h.counts().gaps;
    holes += h.coverage().size() - 1;
  }
  CHECK(gaps > 100 && refilled > 50 && restarted > 50 && holes > 50);
  std::printf("  feed: %llu gaps, %llu refilled, %llu restarts, %llu holes in coverage, %llu comparisons, 0 wrong\n",
              static_cast<unsigned long long>(gaps), static_cast<unsigned long long>(refilled),
              static_cast<unsigned long long>(restarted), static_cast<unsigned long long>(holes),
              static_cast<unsigned long long>(compared));
}

TEST_CASE("feed: damaged and random packets never break the handler") {
  // No claim about the books here: without a checksum, a flipped bit can make
  // another possible message. What must hold is that state and counts stay sane.
  std::map<FeedState, int> ends;
  for (std::uint64_t seed = 1; seed <= 200; ++seed) {
    const FeedRun run = record_feed(seed % 10 + 1, 150);
    Rng rng(seed);
    FeedHandler h(kSession, 1, empty_books());
    for (Packet p : run.packets) {
      if (rng.chance(1, 10)) p[rng.below(p.size())] ^= static_cast<std::uint8_t>(1u << rng.below(8));
      if (rng.chance(1, 50)) p.resize(rng.below(p.size() + 1));
      if (rng.chance(1, 50)) {
        p.assign(rng.below(100), 0);
        for (auto& b : p) b = static_cast<std::uint8_t>(rng.below(256));
      }
      const std::uint64_t before = h.last_seq();
      h.on_packet(p);
      CHECK(h.last_seq() >= before);
      CHECK(h.state() != FeedState::Live || h.highest_seen() <= h.last_seq());
      for (const InstrumentId id : {1u, 2u}) {
        const BookSnapshot s = *h.books().snapshot(id);
        for (const auto* side : {&s.bids, &s.asks})
          for (const SnapshotLevel& l : *side) {
            Qty sum = 0;
            for (const SnapshotOrder& o : l.orders) sum += o.qty;
            CHECK(sum == l.total_qty && sum > 0);
          }
      }
    }
    ++ends[h.state()];
  }
  CHECK(ends[FeedState::Invalid] > 0 && ends[FeedState::Gapped] > 0);
}
