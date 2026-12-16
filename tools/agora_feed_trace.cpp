// Shows what a feed says, and what a receiver may believe when packets get
// lost, repeated or damaged. Walked through in OWNER_GUIDE.md, lesson 4.
//
//   agora_feed_trace [arrivals...]        default: 1 2 4 3 4 5 5 6 E
//
// An arrival is a packet number, or E for the end-of-session packet. A letter
// after the number damages that copy: k flips a bit in the kind of its first
// message, q flips the lowest bit of that message's quantity, s cuts its last byte.

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "agora/core/event.hpp"
#include "agora/feed/handler.hpp"
#include "agora/reference/ref_book.hpp"
#include "agora/venue/exchange.hpp"

using namespace agora;
using namespace agora::feed;

namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr MoldSession kSession{'L', 'E', 'S', 'S', 'O', 'N', '-', '4', ' ', ' '};
unsigned long long u(std::uint64_t v) { return v; }

std::string text(const MdEvent& e) {
  const std::string o = "o" + std::to_string(e.order), q = std::to_string(e.qty), p = std::to_string(e.price);
  switch (e.kind) {
    case MdKind::Add: return "ADD " + o + (e.side == Side::Buy ? " BUY " : " SELL ") + q + "@" + p;
    case MdKind::Execute: return "EXECUTE " + o + " " + q + " (x" + std::to_string(e.exec) + ")";
    case MdKind::Delete: return "DELETE " + o;
    case MdKind::Replace: return "REPLACE " + o + " -> o" + std::to_string(e.new_order) + " " + q + "@" + p;
    default: return std::string(to_string(e.kind));
  }
}

std::string text(const BookSnapshot& b) {
  std::string s;
  for (const auto* side : {&b.bids, &b.asks}) {
    s += side == &b.bids ? "bids" : "  asks";
    if (side->empty()) s += " -";
    for (const SnapshotLevel& l : *side) {
      s += " " + std::to_string(l.price) + ":";
      for (const SnapshotOrder& o : l.orders) s += " o" + std::to_string(o.id) + "x" + std::to_string(o.qty);
      s += ";";
    }
  }
  return s;
}

struct Day {
  std::vector<Bytes> packets;  // the last one ends the session
  std::map<std::uint64_t, BookSnapshot> truth;  // the exchange's book after message n
};

Day trade() {
  Exchange<reference::RefBook> ex{ExchangeConfig{}};
  if (ex.add_instrument(make_test_instrument(1)) != SpecError::None) throw std::runtime_error("instrument refused");
  const std::vector<std::pair<const char*, Command>> commands{
      {"src1 sells 5 @ 101", Command::limit(1, 1, 1, Side::Sell, 101, 5)},
      {"src2 sells 4 @ 101", Command::limit(1, 2, 1, Side::Sell, 101, 4)},
      {"src3 bids 3 @ 99", Command::limit(1, 3, 1, Side::Buy, 99, 3)},
      {"src4 buys 7 @ 101", Command::limit(1, 4, 1, Side::Buy, 101, 7)},
      {"src5 buys 2 @ 100, immediate or cancel", Command::limit(1, 5, 1, Side::Buy, 100, 2, TimeInForce::IOC)},
      {"src2 moves its order to 2 @ 102", Command::replace(1, 2, 2, 2, 102, 2)},
      {"src3 moves its bid to 3 @ 102", Command::replace(1, 3, 2, 3, 102, 3)},
  };
  Day d;
  MoldWriter w(kSession, 1, 1400);
  std::vector<Event> events;
  std::vector<MdEvent> out;
  d.truth[0] = {};
  for (const auto& [what, command] : commands) {
    events.clear();
    out.clear();
    ex.process(command, events);
    publish(events, out);
    std::printf("%s\n", what);
    if (out.empty()) std::printf("    nothing is published\n");
    for (const MdEvent& m : out) {
      Bytes b;
      encode(m, b);
      std::printf("    message %llu: %s\n", u(w.next_seq()), text(m).c_str());
      if (!w.add(b)) throw std::runtime_error("message does not fit");
    }
    if (out.empty()) continue;
    BookSnapshot s = ex.book(1)->snapshot();
    for (auto* side : {&s.bids, &s.asks})
      for (SnapshotLevel& l : *side)
        for (SnapshotOrder& o : l.orders) o.source = 0;
    d.truth[w.next_seq() - 1] = s;
    d.packets.push_back(w.take());
  }
  d.packets.push_back(w.end_of_session());
  return d;
}

void damage(Bytes& packet, char how) {
  constexpr std::size_t first = kMoldHeaderBytes + 2;  // after the length of the first message
  if (how == 's') {
    packet.pop_back();
    return;
  }
  if (packet.size() <= first) throw std::runtime_error("that packet has no message to damage");
  if (how == 'k') {
    packet[first] ^= 0x80;
    return;
  }
  MoldPacket p;
  std::span<const std::uint8_t> m;
  MdEvent e;
  if (how != 'q' || parse(packet, p) != MoldStatus::Ok || !next_message(p.blocks, m) || decode(m, e) != MdDecode::Ok || e.qty == 0)
    throw std::runtime_error("that packet cannot be damaged this way");
  e.qty ^= 1;
  Bytes b;
  encode(e, b);
  std::copy(b.begin(), b.end(), packet.begin() + first);
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::vector<std::string> arrivals(argv + 1, argv + argc);
    if (arrivals.empty()) arrivals = {"1", "2", "4", "3", "4", "5", "5", "6", "E"};

    std::printf("=== 1. What happens, and what the public is told ===\n");
    const Day day = trade();

    std::printf("\n=== 2. The packets ===\n");
    for (std::size_t i = 0; i < day.packets.size(); ++i) {
      MoldPacket p;
      if (parse(day.packets[i], p) != MoldStatus::Ok) throw std::runtime_error("a bad packet of our own");
      if (p.end_of_session()) std::printf("  E: next sequence number %llu, end of session, %zu bytes\n", u(p.first_seq), day.packets[i].size());
      else std::printf("  %zu: first sequence number %llu, %u message(s), %zu bytes\n", i + 1, u(p.first_seq), unsigned{p.count}, day.packets[i].size());
    }
    std::printf("  packet 1, byte by byte:");
    for (std::size_t i = 0; i < day.packets[0].size(); ++i) std::printf("%s%02x", i % 16 ? " " : "\n    ", unsigned{day.packets[0][i]});

    std::printf("\n\n=== 3. What arrives, and what the receiver may believe ===\n");
    Reconstructor books(1000);
    books.add_instrument(1, SessionState::Continuous);
    FeedHandler h(kSession, 1, std::move(books));
    bool damaged = false, wrong = false;
    for (const std::string& a : arrivals) {
      std::size_t n = day.packets.size();
      const char* digits = a.data();
      const char* end = a.data() + a.size();
      if (a[0] == 'E') ++digits;
      else if (const auto r = std::from_chars(digits, end, n); r.ec == std::errc{}) digits = r.ptr;
      else n = 0;
      if (n < 1 || n > day.packets.size() || end - digits > 1) throw std::runtime_error("not an arrival: " + a);
      Bytes packet = day.packets[n - 1];
      if (digits != end) {
        damage(packet, *digits);
        damaged = true;
      }
      const FeedState s = h.on_packet(packet);
      // Between two messages of one command there is no book of the exchange to compare with.
      const auto t = day.truth.find(h.last_seq());
      const bool same = t == day.truth.end() || *h.books().snapshot(1) == t->second;
      wrong = wrong || !same;
      std::printf("%-3s %-7s applied up to %llu of %llu known   %s%s\n", a.c_str(), std::string(to_string(s)).c_str(), u(h.last_seq()),
                  u(h.highest_seen()), text(*h.books().snapshot(1)).c_str(), same ? "" : "   <- NOT the exchange's book");
      if (s == FeedState::Invalid) std::printf("            %s\n", h.why().c_str());
    }
    const FeedCounts& c = h.counts();
    std::printf("packets %llu, malformed %llu, messages applied %llu, repeated %llu, gaps %llu\n", u(c.packets), u(c.malformed_packets),
                u(c.messages), u(c.repeated), u(c.gaps));
    return wrong && !damaged ? 1 : 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 2;
  }
}
