// Nasdaq TotalView-ITCH 5.0: layouts, symbols, halts and reconstruction.

#include <set>
#include <string>
#include <vector>

#include "agora/core/rng.hpp"
#include "agora/feed/itch.hpp"
#include "../framework/test.hpp"
#include "../support/feed_run.hpp"
#include "../support/itch_build.hpp"

using namespace agora;
using namespace agora::feed;
using namespace agora::testing;

namespace {

// "41 'B' 'AGORA   '" -> bytes: hexadecimal pairs, and text between quotes.
Packet bytes(std::string_view s) {
  Packet b;
  const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == ' ') continue;
    if (s[i] == '\'') {
      while (s[++i] != '\'') b.push_back(static_cast<std::uint8_t>(s[i]));
    } else {
      b.push_back(static_cast<std::uint8_t>(digit(s[i]) * 16 + digit(s[i + 1])));
      ++i;
    }
  }
  return b;
}

// After the type in every fixture: locate 1 (or 0), tracking 2, time 0x010203040506.
#define AT1 " 0001 0002 010203040506 "
#define AT0 " 0000 0002 010203040506 "
constexpr std::uint64_t kTime = 0x010203040506;

// One message of every type in the document, written field by field from its
// tables, in the order of its sections. Invented values, not market data.
struct Fixture {
  char type;
  std::string_view text;
};
constexpr Fixture kFixtures[] = {
    {'S', "'S'" AT0 "'O'"},
    {'R', "'R'" AT1 "'AGORA   ' 'Q' 'N' 00000064 'N' 'C' 'C ' 'P' 'N' 'N' '1' 'N' 00000000 'N'"},
    {'H', "'H'" AT1 "'AGORA   ' 'T' ' ' '    '"},
    {'Y', "'Y'" AT1 "'AGORA   ' '0'"},
    {'L', "'L'" AT1 "'TEST' 'AGORA   ' 'Y' 'N' 'A'"},
    {'V', "'V'" AT0 "0000000000000003 0000000000000002 0000000000000001"},
    {'W', "'W'" AT0 "'1'"},
    {'K', "'K'" AT0 "'AGORA   ' 00008ca0 'A' 000186a0"},
    {'J', "'J'" AT1 "'AGORA   ' 000186a0 00019a28 00017318 00000001"},
    {'h', "'h'" AT1 "'AGORA   ' 'Q' 'T'"},
    {'A', "'A'" AT1 "0000000000000007 'B' 00000064 'AGORA   ' 000186a0"},
    {'F', "'F'" AT1 "0000000000000008 'S' 000000c8 'AGORA   ' 00018704 'TEST'"},
    {'E', "'E'" AT1 "0000000000000007 0000000a 0000000000000021"},
    {'C', "'C'" AT1 "0000000000000008 00000014 0000000000000022 'N' 000186a0"},
    {'X', "'X'" AT1 "0000000000000007 0000001e"},
    {'D', "'D'" AT1 "0000000000000007"},
    {'U', "'U'" AT1 "0000000000000008 0000000000000009 0000012c 00018768"},
    {'P', "'P'" AT1 "0000000000000000 'B' 00000032 'AGORA   ' 000186a1 0000000000000023"},
    {'Q', "'Q'" AT1 "0000000000000014 'AGORA   ' 000186a0 0000000000000024 'O'"},
    {'B', "'B'" AT1 "0000000000000023"},
    {'I', "'I'" AT1 "0000000000000064 0000000000000000 'N' 'AGORA   ' 000186a0 000186a0 000186a0 'O' 'L'"},
    {'N', "'N'" AT1 "'AGORA   ' 'A'"},
    {'O', "'O'" AT1 "'AGORA   ' 'N' 00013880 0002bf20 000186a0 0000000000000001 00015f90 0001adb0"},
};

Packet fixture(char type) {
  for (const Fixture& f : kFixtures)
    if (f.type == type) return bytes(f.text);
  FAIL("no such fixture");
  return {};
}
ItchMessage parsed(char type) {
  ItchMessage m;
  CHECK(parse_itch(fixture(type), m).status == MdDecode::Ok);
  CHECK(m.type == type && m.tracking == 2 && m.time == kTime);
  return m;
}
std::string str(const ItchSymbol& s) { return {s.begin(), s.end()}; }

Packet with(Packet b, std::size_t at, const std::vector<int>& v) {
  for (const int x : v) b.at(at++) = static_cast<std::uint8_t>(x);
  return b;
}

}  // namespace

// ---- layouts ---------------------------------------------------------------

TEST_CASE("itch: every message type in the document, written by hand") {
  CHECK(parsed('S').code == 'O');
  CHECK(parsed('R').locate == 1 && str(parsed('R').stock) == "AGORA   ");
  CHECK(str(parsed('H').stock) == "AGORA   " && parsed('H').code == 'T');
  CHECK(parsed('h').market == 'Q' && parsed('h').code == 'T');
  const ItchMessage a = parsed('A');
  CHECK(a.locate == 1 && a.order == 7 && a.side == 'B' && a.shares == 100 && a.price == 100'000);
  CHECK(str(a.stock) == "AGORA   " && a.mpid == ItchMpid{});
  const ItchMessage f = parsed('F');
  CHECK(f.order == 8 && f.side == 'S' && f.shares == 200 && f.price == 100'100);
  CHECK(f.mpid == (ItchMpid{'T', 'E', 'S', 'T'}));
  const ItchMessage e = parsed('E');
  CHECK(e.order == 7 && e.shares == 10 && e.match == 0x21 && e.price == 0);
  const ItchMessage c = parsed('C');
  CHECK(c.order == 8 && c.shares == 20 && c.match == 0x22 && c.printable == 'N' && c.price == 100'000);
  CHECK(parsed('X').order == 7 && parsed('X').shares == 30);
  CHECK(parsed('D').order == 7);
  const ItchMessage u = parsed('U');
  CHECK(u.order == 8 && u.new_order == 9 && u.shares == 300 && u.price == 100'200);
  const ItchMessage p = parsed('P');
  CHECK(p.order == 0 && p.side == 'B' && p.shares == 50 && p.price == 100'001 && p.match == 0x23);
  const ItchMessage q = parsed('Q');
  CHECK(q.shares == 20 && q.price == 100'000 && q.match == 0x24 && q.code == 'O');
  CHECK(parsed('B').match == 0x23);
  for (const char t : {'Y', 'L', 'V', 'W', 'K', 'J', 'I', 'N', 'O'}) {
    ItchMessage only_header;
    only_header.type = t;
    only_header.locate = t == 'V' || t == 'W' || t == 'K' ? 0 : 1;
    only_header.tracking = 2;
    only_header.time = kTime;
    CHECK(parsed(t) == only_header && !itch_fully_decoded(t));
  }
  // There are no others.
  std::set<char> known;
  for (const Fixture& f1 : kFixtures) known.insert(f1.type);
  CHECK(known.size() == std::size(kFixtures));
  for (int t = 0; t < 256; ++t) {
    const char type = static_cast<char>(t);
    CHECK((itch_length(type) > 0) == known.contains(type));
    if (known.contains(type)) continue;
    ItchMessage m;
    CHECK(parse_itch(Packet(40, static_cast<std::uint8_t>(t)), m) == (DecodeResult{MdDecode::UnknownKind, 0}));
  }
}

TEST_CASE("itch: every truncation and extension is refused and says where") {
  ItchMessage m;
  CHECK(parse_itch({}, m) == (DecodeResult{MdDecode::Length, 0}));
  for (const Fixture& f : kFixtures) {
    Packet b = bytes(f.text);
    CHECK_EQ(b.size(), itch_length(f.type));
    for (std::size_t n = 1; n < b.size(); ++n)
      CHECK(parse_itch(std::span<const std::uint8_t>(b).first(n), m) == (DecodeResult{MdDecode::Length, n}));
    const std::size_t length = b.size();
    b.push_back(' ');
    CHECK(parse_itch(b, m) == (DecodeResult{MdDecode::Length, length}));
  }
  CHECK(m == ItchMessage{});
}

TEST_CASE("itch: fields the document does not allow are refused with their offset") {
  struct Bad {
    char type;
    std::size_t field, at;  // the offset reported, the first byte changed
    std::vector<int> bytes;
  };
  const std::vector<int> zero4{0, 0, 0, 0}, dear{0x77, 0x35, 0x94, 0x01};
  const std::vector<Bad> all{
      {'A', 5, 5, {0x4E, 0x94, 0x91, 0x4F, 0, 0}},  // midnight of the next day
      {'Y', 5, 5, {0xFF}},                          // also where only the header is read
      {'S', 1, 2, {1}},     {'S', 11, 11, {'X'}},   {'R', 1, 2, {0}},       {'R', 11, 11, {' '}},
      {'R', 11, 17, {'X'}},  // text after the padding
      {'R', 11, 12, {0}},   {'R', 11, 12, {0x7F}},  {'H', 11, 11, {' '}},   {'H', 19, 19, {'V'}},
      {'h', 11, 11, {9}},   {'h', 19, 19, {'N'}},   {'h', 20, 20, {'P'}},   {'A', 11, 18, {0}},
      {'A', 19, 19, {'b'}}, {'A', 20, 20, zero4},   {'A', 24, 24, {' '}},   {'A', 32, 32, dear},
      {'F', 36, 36, {' '}}, {'E', 11, 18, {0}},     {'E', 19, 19, zero4},   {'C', 31, 31, {' '}},
      {'C', 32, 32, dear},  {'X', 11, 18, {0}},     {'X', 19, 19, zero4},   {'D', 11, 18, {0}},
      {'U', 11, 18, {0}},   {'U', 19, 26, {0}},     {'U', 27, 27, zero4},   {'U', 31, 31, dear},
      {'P', 19, 19, {'N'}}, {'P', 20, 20, zero4},   {'P', 24, 24, {' '}},   {'P', 32, 32, dear},
      {'Q', 11, 11, {0x80}}, {'Q', 19, 19, {' '}},  {'Q', 27, 27, dear},    {'Q', 39, 39, {'A'}},
  };
  for (const Bad& x : all) {
    ItchMessage m;
    const DecodeResult r = parse_itch(with(fixture(x.type), x.at, x.bytes), m);
    if (r != DecodeResult{MdDecode::BadField, x.field})
      FAIL(std::string(1, x.type) + " at " + std::to_string(x.at) + ": " + std::string(to_string(r.status)));
    CHECK(m == ItchMessage{});
  }
  // The last allowed values.
  ItchMessage m;
  CHECK(parse_itch(with(fixture('A'), 32, {0x77, 0x35, 0x94, 0x00}), m).status == MdDecode::Ok);
  CHECK(m.price == kItchMaxPrice);
  CHECK(parse_itch(with(fixture('A'), 5, {0x4E, 0x94, 0x91, 0x4E, 0xFF, 0xFF}), m).status == MdDecode::Ok);
  CHECK(m.time == kItchNsPerDay - 1);
  CHECK(parse_itch(with(fixture('A'), 20, {0xFF, 0xFF, 0xFF, 0xFF}), m).status == MdDecode::Ok);
  CHECK(m.shares == 0xFFFFFFFF);
}

// ---- meaning ---------------------------------------------------------------

TEST_CASE("itch: from messages to book events") {
  ItchDecoder d;
  MdEvent e;
  const auto next = [&](const Packet& b) {
    e = {};
    return d.decode(b, e).status;
  };
  CHECK(next(fixture('S')) == MdDecode::NoEffect);
  CHECK(next(fixture('R')) == MdDecode::Ok && e.kind == MdKind::List && e.session == SessionState::Closed);
  CHECK(d.symbol(1) == "AGORA" && d.symbol(2).empty() && d.locate("AGORA") == 1 && d.locate("AGOR") == 0);
  CHECK(next(fixture('F')) == MdDecode::Ok && e.kind == MdKind::Add && e.side == Side::Sell && e.order == 8);
  CHECK(e.instrument == 1 && e.price == 100'100 && e.qty == 200 && e.time == static_cast<LogicalTimeNs>(kTime));
  CHECK(next(fixture('E')) == MdDecode::Ok && e.kind == MdKind::Execute && e.exec == 0x21 && e.printable);
  CHECK(next(fixture('C')) == MdDecode::Ok && e.kind == MdKind::ExecuteAt && e.price == 100'000 && !e.printable);
  CHECK(next(with(fixture('C'), 31, {'Y'})) == MdDecode::Ok && e.printable);
  CHECK(next(fixture('X')) == MdDecode::Ok && e.kind == MdKind::Reduce && e.qty == 30);
  CHECK(next(fixture('D')) == MdDecode::Ok && e.kind == MdKind::Delete);
  CHECK(next(fixture('U')) == MdDecode::Ok && e.kind == MdKind::Replace && e.order == 8 && e.new_order == 9);
  CHECK(next(with(fixture('P'), 18, {5})) == MdDecode::Ok && e.kind == MdKind::Trade && e.order == 0 && e.qty == 50);
  CHECK(next(fixture('Q')) == MdDecode::Ok && e.kind == MdKind::Trade && e.qty == 20);
  CHECK(next(with(fixture('Q'), 18, {0})) == MdDecode::NoEffect);  // no cross took place
  for (const char t : {'Y', 'L', 'V', 'W', 'K', 'J', 'B', 'I', 'N', 'O'}) CHECK(next(fixture(t)) == MdDecode::NoEffect);
  CHECK(next(itch_system('C')) == MdDecode::NoEffect);
  CHECK(next(fixture('Y')) == MdDecode::BadField);  // C is always the last
}

TEST_CASE("itch: a symbol and its number belong together all day") {
  ItchDecoder d;
  MdEvent e;
  CHECK(d.decode(fixture('A'), e).status == MdDecode::BadField);  // not in the directory
  CHECK(d.decode(itch_directory(1), e).status == MdDecode::Ok);
  CHECK(d.decode(itch_directory(2), e).status == MdDecode::Ok);
  CHECK(d.decode(itch_directory(1), e).status == MdDecode::Ok);  // said again
  CHECK(d.decode(with(itch_directory(1), 1, {0, 3}), e) == (DecodeResult{MdDecode::BadField, 1}));
  CHECK(d.decode(with(itch_directory(1), 1, {0, 2}), e) == (DecodeResult{MdDecode::BadField, 11}));
  CHECK(d.decode(with(fixture('A'), 1, {0, 2}), e) == (DecodeResult{MdDecode::BadField, 1}));
  CHECK(d.decode(with(fixture('H'), 1, {0, 2}), e) == (DecodeResult{MdDecode::BadField, 1}));
  CHECK(d.decode(fixture('A'), e).status == MdDecode::Ok);
  CHECK(d.symbol(2) == "SYNTH.A" && d.symbol(3).empty());
}

TEST_CASE("itch: trading needs both the market-wide and the Nasdaq state") {
  ItchDecoder d;
  MdEvent e;
  CHECK(d.decode(fixture('R'), e).status == MdDecode::Ok);
  const auto after = [&](const Packet& b) {
    e = {};
    const MdDecode s = d.decode(b, e).status;
    return s == MdDecode::NoEffect ? '-' : e.kind == MdKind::Status && e.session == SessionState::Continuous ? 'T' : 'H';
  };
  const auto halt = [](char market, char action) { return with(fixture('h'), 19, {market, action}); };
  CHECK(after(itch_action(1, 'Q')) == 'H');  // quotation only
  CHECK(after(itch_action(1, 'T')) == 'T');
  CHECK(after(halt('B', 'H')) == '-');       // another market
  CHECK(after(halt('Q', 'H')) == 'H');
  CHECK(after(itch_action(1, 'P')) == 'H');
  CHECK(after(halt('Q', 'T')) == 'H');       // still paused everywhere
  CHECK(after(itch_action(1, 'T')) == 'T');
  CHECK(after(halt('Q', 'H')) == 'H');
  CHECK(after(itch_action(1, 'T')) == 'H');  // still halted on Nasdaq
  CHECK(after(halt('Q', 'T')) == 'T');
}

// ---- a whole day -----------------------------------------------------------

namespace {
struct Day {
  std::vector<Packet> packets;
  std::uint64_t before = 0;  // messages before the first of the run
  std::uint64_t last = 0;
};
// A recorded run, said in ITCH, one message per packet. Some executions become
// type C, some adds type F, and messages without effect are mixed in if asked.
Day itch_day(const FeedRun& run, std::uint64_t seed) {
  Day day;
  Rng rng(seed);
  MoldWriter w(kSession, 1, 100);
  const auto send = [&](const Packet& m) {
    CHECK(w.add(m));
    day.packets.push_back(w.take());
  };
  send(itch_system('O'));
  for (const InstrumentId id : {1u, 2u}) send(itch_directory(id));
  send(itch_system('S'));
  for (const InstrumentId id : {1u, 2u}) send(itch_action(id, 'T'));
  day.before = w.next_seq() - 1;
  for (const Packet& packet : run.packets) {
    MoldPacket p;
    CHECK(parse(packet, p) == MoldStatus::Ok);
    std::span<const std::uint8_t> m;
    for (auto blocks = p.blocks; next_message(blocks, m);) {
      MdEvent e;
      CHECK(decode(m, e) == MdDecode::Ok);
      if (e.kind == MdKind::Execute && rng.chance(1, 3)) {
        e.kind = MdKind::ExecuteAt;
        e.price = 12345;
        e.printable = rng.chance(1, 2);
      }
      Packet b = itch_of(e);
      if (b[0] == 'A' && rng.chance(1, 3)) {
        b[0] = 'F';
        for (const char c : {'T', 'E', 'S', 'T'}) b.push_back(static_cast<std::uint8_t>(c));
      }
      send(b);
    }
  }
  send(itch_system('E'));
  send(itch_system('C'));
  day.last = w.next_seq() - 1;
  day.packets.push_back(w.end_of_session());
  return day;
}
}  // namespace

TEST_CASE("itch: books rebuilt from ITCH equal the exchange's after every command") {
  std::uint64_t compared = 0;
  for (std::uint64_t seed = 1; seed <= 24; ++seed) {
    const FeedRun run = record_feed(seed, 2000);
    const Day day = itch_day(run, seed);
    ItchDecoder d;
    FeedHandler h(kSession, 1, Reconstructor(256), d);  // the feed itself says which instruments exist
    for (const Packet& p : day.packets) {
      h.on_packet(p);
      if (h.state() == FeedState::Invalid || h.state() == FeedState::Gapped) FAIL(h.why());
      if (h.last_seq() < day.before) continue;
      const auto t = run.truth.find(h.last_seq() - day.before);
      if (t == run.truth.end()) continue;
      ++compared;
      if (!same_books(h.books(), t->second))
        FAIL("seed " + std::to_string(seed) + ": books differ after message " + std::to_string(h.last_seq()));
    }
    CHECK(h.state() == FeedState::Ended && h.last_seq() == day.last && h.counts().no_effect == 4);
  }
  CHECK(compared > 1000);
  std::printf("  itch: %llu comparisons with the exchange\n", static_cast<unsigned long long>(compared));
}

TEST_CASE("itch: a gap stops the books; only the missing messages help") {
  const FeedRun run = record_feed(3, 200);
  const Day day = itch_day(run, 3);
  for (std::size_t lost = 0; lost + 1 < day.packets.size(); lost += 7) {
    ItchDecoder d;
    FeedHandler h(kSession, 1, Reconstructor(256), d);
    for (std::size_t i = 0; i < day.packets.size(); ++i)
      if (i != lost) h.on_packet(day.packets[i]);
    CHECK(h.state() == FeedState::Gapped && h.last_seq() == lost);
    CHECK(!h.restart(day.last, run.truth.rbegin()->second));  // the halts and symbols would be missing
    CHECK(h.state() == FeedState::Gapped && h.last_seq() == lost);
    for (std::size_t i = lost; i < day.packets.size(); ++i) h.on_packet(day.packets[i]);
    CHECK(h.state() == FeedState::Ended && same_books(h.books(), run.truth.rbegin()->second));
  }
}

TEST_CASE("itch: an unusable message says where and why") {
  ItchDecoder d;
  FeedHandler h(kSession, 1, Reconstructor(10), d);
  MoldWriter w(kSession, 1, 200);
  CHECK(w.add(fixture('R')) && w.add(with(fixture('A'), 19, {'?'})));
  CHECK(h.on_packet(w.take()) == FeedState::Invalid);
  CHECK(h.why() == "message 2 cannot be decoded: BadField at offset 19" && h.last_seq() == 1);
}

TEST_CASE("itch: changed and random bytes are refused or make sense") {
  std::uint64_t accepted = 0, refused = 0;
  const auto look = [&](const Packet& b) {
    ItchMessage m;
    m.order = 77;
    const DecodeResult r = parse_itch(b, m);
    if (r.status != MdDecode::Ok) {
      ++refused;
      CHECK(r.offset <= b.size() && m.order == 77 && m.type == 0);
      return;
    }
    ++accepted;
    CHECK(b.size() == itch_length(m.type) && m.time < kItchNsPerDay && m.price <= kItchMaxPrice);
    ItchDecoder d;
    MdEvent e;
    CHECK(d.decode(fixture('R'), e).status == MdDecode::Ok);
    e = {};
    if (d.decode(b, e).status != MdDecode::Ok) {
      CHECK(e == MdEvent{});
      return;
    }
    CHECK(e.qty >= 0 && e.price >= 0 && e.time >= 0);
    // What it was understood to mean, said again, means the same.
    if (e.kind == MdKind::List || e.kind == MdKind::Status || m.type == 'Q' || e.instrument != 1) return;
    ItchDecoder d2;
    MdEvent again;
    CHECK(d2.decode(fixture('R'), again).status == MdDecode::Ok);
    again = {};
    CHECK(d2.decode(itch_of(e), again).status == MdDecode::Ok && again == e);
  };
  for (const Fixture& f : kFixtures) {
    const Packet good = bytes(f.text);
    for (std::size_t i = 0; i < good.size(); ++i)
      for (int v = 0; v < 256; ++v) look(with(good, i, {v}));
  }
  Rng rng(2026);
  for (int n = 0; n < 200'000; ++n) {
    Packet b = bytes(kFixtures[rng.below(std::size(kFixtures))].text);
    const bool noise = rng.chance(1, 4);
    for (std::size_t i = noise ? 1 : 0; i < b.size(); ++i)
      if (noise || rng.chance(1, 12)) b[i] = static_cast<std::uint8_t>(rng.below(256));
    if (rng.chance(1, 10)) b.resize(rng.below(60));
    look(b);
  }
  CHECK(accepted > 10'000 && refused > 10'000);
  std::printf("  itch: %llu damaged messages accepted as possible, %llu refused\n",
              static_cast<unsigned long long>(accepted), static_cast<unsigned long long>(refused));
}
