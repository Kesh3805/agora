#pragma once
// A random exchange run published as a feed, with the true books alongside.

#include <cstdint>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

#include "agora/feed/handler.hpp"
#include "agora/reference/ref_book.hpp"
#include "agora/venue/exchange.hpp"
#include "random_flow.hpp"

namespace agora::testing {

using Images = std::vector<feed::Reconstructor::InstrumentImage>;
using Packet = std::vector<std::uint8_t>;

inline constexpr feed::MoldSession kSession{'A', 'G', 'O', 'R', 'A', '-', 'T', 'E', 'S', 'T'};

// What the public could know of the exchange's books.
inline Images public_images(const Exchange<reference::RefBook>& ex) {
  Images out;
  for (const InstrumentId id : ex.instruments()) {
    BookSnapshot s = ex.book(id)->snapshot();
    for (auto* side : {&s.bids, &s.asks})
      for (SnapshotLevel& l : *side)
        for (SnapshotOrder& o : l.orders) o.source = 0;
    out.push_back({id, *ex.session(id), std::move(s)});
  }
  return out;
}

inline bool same_books(const feed::Reconstructor& r, const Images& truth) {
  for (const auto& t : truth)
    if (r.snapshot(t.instrument) != t.book || r.session(t.instrument) != t.session) return false;
  return true;
}

struct FeedRun {
  std::vector<Packet> packets;  // the last one ends the session
  std::uint64_t messages = 0;
  // The true books after message n, for every n that completes a command. 0: the start.
  std::map<std::uint64_t, Images> truth;
  std::map<feed::MdKind, std::uint64_t> kinds;
};

inline feed::Reconstructor empty_books(std::size_t max_orders = 256) {
  feed::Reconstructor r(max_orders);
  r.add_instrument(1, SessionState::Continuous);
  r.add_instrument(2, SessionState::Continuous);
  return r;
}

inline FeedRun record_feed(std::uint64_t seed, std::size_t commands, std::size_t max_packet = 200) {
  Exchange<reference::RefBook> ex{ExchangeConfig{}};
  for (const InstrumentId id : {1u, 2u})
    if (ex.add_instrument(make_test_instrument(id, 64)) != SpecError::None) throw std::runtime_error("record_feed");
  FlowConfig cfg;
  cfg.seed = seed;
  RandomFlow flow(cfg);
  Rng rng(seed ^ 0xFEEDu);
  feed::MoldWriter writer(kSession, 1, max_packet);
  FeedRun run;
  run.truth[0] = public_images(ex);
  std::vector<Event> events;
  std::vector<feed::MdEvent> public_events;
  Packet bytes;
  for (std::size_t i = 0; i < commands; ++i) {
    events.clear();
    public_events.clear();
    ex.process(flow.next(), events);
    for (const Event& e : events) flow.observe(e);
    feed::publish(events, public_events);
    for (const feed::MdEvent& m : public_events) {
      bytes.clear();
      feed::encode(m, bytes);
      if (!writer.add(bytes)) {
        run.packets.push_back(writer.take());
        if (!writer.add(bytes)) throw std::runtime_error("record_feed: empty packet refused a message");
      }
      ++run.messages;
      ++run.kinds[m.kind];
    }
    if (!public_events.empty()) run.truth[run.messages] = public_images(ex);
    if (rng.chance(1, 8)) run.packets.push_back(writer.take());  // sometimes a heartbeat
  }
  run.packets.push_back(writer.take());
  run.packets.push_back(writer.end_of_session());
  return run;
}

}  // namespace agora::testing
