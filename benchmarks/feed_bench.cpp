// What reading a market data feed costs, one thread, from memory.
//
//   agora_feed_bench --workload w1-10k [--seed 1001] [--order-seed 1] [--ops N]
//
// The public messages of a frozen workload (workload.hpp) are packed into
// MoldUDP64 packets of at most 1400 bytes, once as AGORA-MD and once as ITCH
// 5.0. The prefill is applied untimed. Then, per format, in a shuffled order
// and each on fresh state:
//
//   frame   check the packets and walk their messages; nothing is decoded
//   decode  frame + decode every message; no books
//   apply   events decoded beforehand -> books (PRD "normalized apply")
//   full    FeedHandler: frame + decode + sequence checks + books (PRD "decode+apply")
//   packet  like full, with one timer pair per packet, for percentiles
//
// One JSON line per measurement. `valid` is false unless the decoded events are
// the published ones and the final books equal the exchange's. Not included:
// network, disk, system calls, a strategy, more than one instrument.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "../tests/support/itch_build.hpp"
#include "agora/feed/handler.hpp"
#include "agora/feed/itch.hpp"
#include "workload.hpp"

namespace {
std::size_t g_allocs = 0;  // single-threaded program
}
[[gnu::noinline]] void* operator new(std::size_t n) {
  ++g_allocs;
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

using namespace agora;
using namespace agora::feed;
using Clock = std::chrono::steady_clock;
using Bytes = std::vector<std::uint8_t>;
constexpr MoldSession kSession{'A', 'G', 'O', 'R', 'A', '-', 'B', 'E', 'N', 'C'};

std::uint64_t fold(std::uint64_t h, std::uint64_t x) { return (h ^ x) * 0x100000001b3ull + 0x632BE59BD9B4E019ull; }
std::uint64_t fold(std::uint64_t h, const MdEvent& e) {
  return fold(h, static_cast<std::uint64_t>(e.kind) ^ e.order << 8 ^ e.new_order << 20 ^
                     static_cast<std::uint64_t>(e.price) * 0x9E3779B97F4A7C15ull ^ static_cast<std::uint64_t>(e.qty) * 31 ^
                     static_cast<std::uint64_t>(e.side) << 56 ^ e.exec * 131 ^ static_cast<std::uint64_t>(e.time) << 4);
}

// Packets back to back in one buffer, the way a capture file would be.
struct Stream {
  Bytes bytes;
  std::vector<std::pair<std::size_t, std::size_t>> packets;  // offset, length
  std::size_t prefill = 0;                                   // leading packets, untimed
  std::uint64_t messages = 0, message_bytes = 0;             // timed
  std::span<const std::uint8_t> packet(std::size_t i) const {
    return std::span<const std::uint8_t>(bytes).subspan(packets[i].first, packets[i].second);
  }
};

struct Input {
  bench::Workload w;
  std::vector<MdEvent> prefill, events;
  BookSnapshot truth;
  std::uint64_t checksum = 0;  // over `events`
};

Input make_input(const bench::WorkloadDef& def, std::uint64_t seed) {
  Input in;
  in.w = bench::Generator(def, seed).build();
  Exchange<reference::RefBook> ex(in.w.cfg);
  if (ex.add_instrument(in.w.spec) != SpecError::None) throw std::runtime_error("instrument refused");
  std::vector<Event> events;
  for (std::size_t i = 0; i < in.w.commands.size(); ++i) {
    events.clear();
    ex.process(in.w.commands[i], events);
    publish(events, i < in.w.prefill ? in.prefill : in.events);
  }
  in.truth = ex.book(1)->snapshot();
  for (auto* side : {&in.truth.bids, &in.truth.asks})
    for (SnapshotLevel& l : *side)
      for (SnapshotOrder& o : l.orders) o.source = 0;
  for (const MdEvent& e : in.events) in.checksum = fold(in.checksum, e);
  return in;
}

Stream make_stream(const Input& in, bool itch) {
  Stream s;
  MoldWriter w(kSession, 1, 1400);
  const auto close = [&] {
    const Bytes p = w.take();
    s.packets.emplace_back(s.bytes.size(), p.size());
    s.bytes.insert(s.bytes.end(), p.begin(), p.end());
  };
  const auto put = [&](const Bytes& m) {
    if (w.add(m)) return;
    close();
    if (!w.add(m)) throw std::runtime_error("message does not fit");
  };
  const auto say = [&](const MdEvent& e) {
    if (itch) return testing::itch_of(e);
    Bytes b;
    encode(e, b);
    return b;
  };
  if (itch)
    for (const Bytes& b : {testing::itch_system('O'), testing::itch_directory(1), testing::itch_action(1, 'T')}) put(b);
  for (const MdEvent& e : in.prefill) put(say(e));
  close();
  s.prefill = s.packets.size();
  for (const MdEvent& e : in.events) {
    const Bytes b = say(e);
    put(b);
    ++s.messages;
    s.message_bytes += b.size();
  }
  close();
  return s;
}

std::unique_ptr<Decoder> make_decoder(bool itch) {
  if (itch) return std::make_unique<ItchDecoder>();
  return std::make_unique<AgoraMdDecoder>();
}
Reconstructor make_books(bool itch) {
  Reconstructor r(10'000'000);
  if (!itch) r.add_instrument(1, SessionState::Continuous);  // ITCH says it itself
  return r;
}

struct Result {
  double seconds = 0;
  std::size_t allocs = 0;
  bool valid = false;
  std::vector<std::int64_t> packet_ns;
};

Result frame(const Stream& s) {
  Result r;
  std::uint64_t messages = 0, bytes = 0;
  const std::size_t allocs = g_allocs;
  const auto t0 = Clock::now();
  for (std::size_t i = s.prefill; i < s.packets.size(); ++i) {
    MoldPacket p;
    if (parse(s.packet(i), p) != MoldStatus::Ok) return r;
    std::span<const std::uint8_t> m;
    for (auto blocks = p.blocks; next_message(blocks, m); ++messages) bytes += m.size();
  }
  r.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
  r.allocs = g_allocs - allocs;
  r.valid = messages == s.messages && bytes == s.message_bytes;
  return r;
}

Result decode_all(const Stream& s, const Input& in, bool itch) {
  Result r;
  const auto decoder = make_decoder(itch);
  std::uint64_t sum = 0, messages = 0;
  std::size_t allocs = 0;
  Clock::time_point t0;
  for (std::size_t i = 0; i < s.packets.size(); ++i) {
    if (i == s.prefill) {
      sum = messages = 0;
      allocs = g_allocs;
      t0 = Clock::now();
    }
    MoldPacket p;
    if (parse(s.packet(i), p) != MoldStatus::Ok) return r;
    std::span<const std::uint8_t> m;
    for (auto blocks = p.blocks; next_message(blocks, m); ++messages) {
      MdEvent e;
      const MdDecode d = decoder->decode(m, e).status;
      if (d != MdDecode::Ok && d != MdDecode::NoEffect) return r;
      sum = fold(sum, e);
    }
  }
  r.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
  r.allocs = g_allocs - allocs;
  r.valid = messages == s.messages && sum == in.checksum;
  return r;
}

Result apply_all(const Input& in) {
  Result r;
  Reconstructor books = make_books(false);
  for (const MdEvent& e : in.prefill)
    if (books.apply(e) != ApplyError::None) return r;
  const std::size_t allocs = g_allocs;
  const auto t0 = Clock::now();
  for (const MdEvent& e : in.events)
    if (books.apply(e) != ApplyError::None) return r;
  r.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
  r.allocs = g_allocs - allocs;
  r.valid = books.snapshot(1) == in.truth;
  return r;
}

Result full(const Stream& s, const Input& in, bool itch, bool per_packet) {
  Result r;
  const auto decoder = make_decoder(itch);
  FeedHandler h(kSession, 1, make_books(itch), *decoder);
  for (std::size_t i = 0; i < s.prefill; ++i) h.on_packet(s.packet(i));
  const std::uint64_t before = h.counts().messages;
  if (per_packet) r.packet_ns.resize(s.packets.size() - s.prefill);
  const std::size_t allocs = g_allocs;
  const auto t0 = Clock::now();
  if (per_packet) {
    for (std::size_t i = s.prefill; i < s.packets.size(); ++i) {
      const auto a = Clock::now();
      h.on_packet(s.packet(i));
      r.packet_ns[i - s.prefill] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - a).count();
    }
  } else {
    for (std::size_t i = s.prefill; i < s.packets.size(); ++i) h.on_packet(s.packet(i));
  }
  r.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
  r.allocs = g_allocs - allocs;
  r.valid = h.state() == FeedState::Live && h.counts().messages - before == s.messages && h.books().snapshot(1) == in.truth;
  return r;
}

}  // namespace

int main(int argc, char** argv) {
  std::string workload = "w1-10k";
  std::uint64_t seed = 1001, order_seed = 1, ops = 0;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string k = argv[i];
    if (k == "--workload") workload = argv[i + 1];
    else if (k == "--seed") seed = std::strtoull(argv[i + 1], nullptr, 10);
    else if (k == "--order-seed") order_seed = std::strtoull(argv[i + 1], nullptr, 10);
    else if (k == "--ops") ops = std::strtoull(argv[i + 1], nullptr, 10);
    else {
      std::fprintf(stderr, "unknown argument %s\n", k.c_str());
      return 2;
    }
  }
  const auto defs = bench::all_workloads();
  const auto def = std::find_if(defs.begin(), defs.end(), [&](const auto& d) { return d.name == workload; });
  if (def == defs.end()) {
    std::fprintf(stderr, "unknown workload\n");
    return 2;
  }
  bench::WorkloadDef d = *def;
  if (ops) d.ops = ops;  // for a quick check; not the frozen workload any more
  const Input in = make_input(d, seed);
  const Stream streams[2] = {make_stream(in, false), make_stream(in, true)};
  std::uint64_t kinds[8] = {};
  for (const MdEvent& e : in.events) ++kinds[static_cast<std::size_t>(e.kind) % 8];

  struct Job {
    const char* stage;
    bool itch;
  };
  std::vector<Job> jobs{{"frame", false}, {"decode", false}, {"apply", false},  {"full", false}, {"packet", false},
                        {"frame", true},  {"decode", true},  {"full", true},    {"packet", true}};
  Rng rng(order_seed);
  for (std::size_t i = jobs.size(); i > 1; --i) std::swap(jobs[i - 1], jobs[rng.below(i)]);

  bool all_valid = true;
  for (const Job& j : jobs) {
    const std::string stage = j.stage;
    const Stream& s = streams[j.itch];
    Result r = stage == "frame"    ? frame(s)
               : stage == "decode" ? decode_all(s, in, j.itch)
               : stage == "apply"  ? apply_all(in)
                                   : full(s, in, j.itch, stage == "packet");
    all_valid = all_valid && r.valid;
    const auto n = static_cast<double>(s.messages);
    std::printf("{\"workload\":\"%s\",\"workload_version\":%d,\"seed\":%llu,\"commands\":%zu,\"stage\":\"%s\",\"format\":\"%s\",",
                workload.c_str(), bench::kWorkloadVersion, static_cast<unsigned long long>(seed), d.ops, j.stage,
                stage == "apply" ? "none" : j.itch ? "itch" : "agora-md");
    std::printf("\"messages\":%llu,\"packets\":%zu,\"message_bytes\":%llu,\"seconds\":%.6f,\"messages_per_s\":%.1f,\"allocs_per_message\":%.4f,",
                static_cast<unsigned long long>(s.messages), s.packets.size() - s.prefill,
                static_cast<unsigned long long>(s.message_bytes), r.seconds, r.seconds > 0 ? n / r.seconds : 0.0,
                static_cast<double>(r.allocs) / n);
    if (!r.packet_ns.empty()) {
      std::sort(r.packet_ns.begin(), r.packet_ns.end());
      const auto pct = [&](double p) {
        return static_cast<long long>(r.packet_ns[static_cast<std::size_t>(p * static_cast<double>(r.packet_ns.size() - 1))]);
      };
      std::printf("\"packet_ns\":{\"p50\":%lld,\"p99\":%lld,\"p999\":%lld,\"max\":%lld},", pct(.5), pct(.99), pct(.999), pct(1));
    }
    std::printf("\"mix\":{\"add\":%llu,\"execute\":%llu,\"delete\":%llu,\"replace\":%llu},", static_cast<unsigned long long>(kinds[1]),
                static_cast<unsigned long long>(kinds[2]), static_cast<unsigned long long>(kinds[4]),
                static_cast<unsigned long long>(kinds[5]));
    std::printf("\"valid\":%s,\"build\":\"%s, %s %s, %s\"}\n", r.valid ? "true" : "false", AGORA_BUILD_TYPE, AGORA_COMPILER_ID,
                AGORA_COMPILER_VERSION, AGORA_CXX_FLAGS);
  }
  return all_valid ? 0 : 1;
}
