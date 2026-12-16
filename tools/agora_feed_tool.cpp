// Makes and checks synthetic market data files. Used by scripts/dataset.py.
//
//   agora_feed_tool generate <workload> <seed> <depth> <ops> <new file>
//   agora_feed_tool check <file>
//
// Both print the same JSON facts. `generate` first rebuilds the books from its
// own packets and refuses to write a file that does not match the exchange.

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../benchmarks/workload.hpp"
#include "agora/core/canonical.hpp"
#include "agora/feed/capture.hpp"
#include "agora/feed/handler.hpp"

using namespace agora;
using namespace agora::feed;

namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr MoldSession kSyntheticSession{'A', 'G', 'O', 'R', 'A', '-', 'S', 'Y', 'N', ' '};
constexpr std::size_t kMaxPacket = 1400;       // fits an Ethernet frame
constexpr std::size_t kMaxOrders = 2'000'000;  // refuse a file that would need more
constexpr InstrumentId kInstrument = 1;

std::uint64_t number(std::string_view s) {
  std::uint64_t v = 0;
  const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (ec != std::errc{} || end != s.data() + s.size()) throw std::runtime_error("not a number: " + std::string(s));
  return v;
}

Reconstructor empty_books() {
  Reconstructor r(kMaxOrders);
  r.add_instrument(kInstrument, SessionState::Continuous);
  return r;
}

struct Facts {
  FeedCounts counts;
  FeedState state{};
  std::uint64_t last_seq = 0;
  std::vector<FeedHandler::Range> coverage;
  std::map<MdKind, std::uint64_t> kinds;
  std::uint64_t final_orders = 0;
};

// Every packet through the handler. Kinds are counted as sent, whether applied or not.
Facts examine(const Bytes& file) {
  CaptureReader in(file);
  if (const CaptureStatus s = in.open(); s != CaptureStatus::Ok)
    throw std::runtime_error("capture header: " + std::string(to_string(s)));
  FeedHandler h(kSyntheticSession, 1, empty_books());
  Facts f;
  std::span<const std::uint8_t> packet;
  CaptureStatus s{};
  while ((s = in.next(packet)) == CaptureStatus::Ok) {
    h.on_packet(packet);
    MoldPacket p;
    if (parse(packet, p) != MoldStatus::Ok) continue;
    std::span<const std::uint8_t> m;
    MdEvent e;
    for (auto blocks = p.blocks; next_message(blocks, m);)
      if (decode(m, e) == MdDecode::Ok) ++f.kinds[e.kind];
  }
  if (s != CaptureStatus::End) throw std::runtime_error("capture: " + std::string(to_string(s)));
  f.counts = h.counts();
  f.state = h.state();
  f.last_seq = h.last_seq();
  f.coverage = h.coverage();
  f.final_orders = h.books().order_count();
  return f;
}

void print(const Facts& f) {
  const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
  std::printf("{\"payload\": \"MoldUDP64 1.00 / AGORA-MD %u\", \"capture_version\": %u, \"state\": \"%s\",\n",
              unsigned{kMdFormatVersion}, unsigned{kCaptureVersion}, std::string(to_string(f.state)).c_str());
  std::printf(" \"packets\": %llu, \"malformed_packets\": %llu, \"messages_applied\": %llu, \"gaps\": %llu,\n",
              u(f.counts.packets), u(f.counts.malformed_packets), u(f.counts.messages), u(f.counts.gaps));
  std::printf(" \"last_seq\": %llu, \"final_orders\": %llu, \"coverage\": [", u(f.last_seq), u(f.final_orders));
  for (std::size_t i = 0; i < f.coverage.size(); ++i)
    std::printf("%s[%llu, %llu]", i ? ", " : "", u(f.coverage[i].first), u(f.coverage[i].last));
  std::printf("], \"kinds\": {");
  const char* sep = "";
  for (const auto& [k, n] : f.kinds) {
    std::printf("%s\"%s\": %llu", sep, std::string(to_string(k)).c_str(), u(n));
    sep = ", ";
  }
  std::printf("}}\n");
}

Bytes generate(std::string_view workload, std::uint64_t seed, std::uint64_t depth, std::uint64_t ops) {
  if (depth > 1'000'000 || ops > 10'000'000) throw std::runtime_error("depth or ops too large");
  bench::WorkloadDef def;
  bool found = false;
  for (const bench::WorkloadDef& d : bench::all_workloads())
    if (d.name == workload) {
      def = d;
      found = true;
    }
  if (!found) throw std::runtime_error("unknown workload");
  if (!def.crossing_pairs) def.depth = depth;
  def.ops = ops;
  const bench::Workload w = bench::Generator(def, seed).build();

  Exchange<reference::RefBook> ex(w.cfg);
  if (ex.add_instrument(w.spec) != SpecError::None) throw std::runtime_error("instrument refused");
  FeedHandler check(kSyntheticSession, 1, empty_books());
  MoldWriter writer(kSyntheticSession, 1, kMaxPacket);
  Bytes file, bytes;
  begin_capture(file);
  const auto send = [&](const Bytes& packet) {
    append_packet(packet, file);
    check.on_packet(packet);
  };
  const auto compare = [&] {
    BookSnapshot truth = ex.book(kInstrument)->snapshot();
    for (auto* side : {&truth.bids, &truth.asks})
      for (SnapshotLevel& l : *side)
        for (SnapshotOrder& o : l.orders) o.source = 0;
    if (check.books().snapshot(kInstrument) != truth) throw std::runtime_error("the rebuilt book is not the exchange's");
  };
  std::vector<Event> events;
  std::vector<MdEvent> out;
  const auto run = [&](const Command& c) {
    events.clear();
    out.clear();
    ex.process(c, events);
    publish(events, out);
    for (const MdEvent& m : out) {
      bytes.clear();
      encode(m, bytes);
      if (writer.add(bytes)) continue;
      send(writer.take());
      if (!writer.add(bytes)) throw std::runtime_error("message refused by an empty packet");
    }
  };
  for (const Command& c : w.commands) run(c);
  send(writer.take());
  compare();  // while the book is full
  run(Command::set_session(kInstrument, 99, w.commands.size() + 1, SessionState::Closed));
  send(writer.take());
  send(writer.end_of_session());
  compare();
  if (check.state() != FeedState::Ended) throw std::runtime_error("the feed did not end cleanly");
  return file;
}

Bytes read_file(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open the file");
  return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
  const std::string_view mode = argc > 1 ? argv[1] : "";
  try {
    if (mode == "generate" && argc == 7) {
      if (std::filesystem::exists(argv[6])) throw std::runtime_error("the file exists already");
      const Bytes file = generate(argv[2], number(argv[3]), number(argv[4]), number(argv[5]));
      const Facts facts = examine(file);
      std::ofstream out(argv[6], std::ios::binary);
      out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
      out.close();
      if (!out) throw std::runtime_error("cannot write the file");
      print(facts);
      return 0;
    }
    if (mode == "check" && argc == 3) {
      print(examine(read_file(argv[2])));
      return 0;
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
  std::fprintf(stderr, "usage: agora_feed_tool generate <workload> <seed> <depth> <ops> <new file>\n"
                       "       agora_feed_tool check <file>\n");
  return 2;
}
