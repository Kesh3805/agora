// Property tests: many seeded random command flows through the reference
// exchange. After every command the book's invariants are checked and the
// independent EventAuditor checks lifecycle and conservation; periodically
// and at the end the auditor's derived open-order set is compared with the
// book's canonical snapshot (levels, FIFO order, quantities).
//
// On failure the flow is shrunk (greedy delta debugging) to a minimal command
// list that is printed so it can be pasted into tests/regression/.
//
// Scale with environment variables:
//   AGORA_PROP_SEEDS (default 64), AGORA_PROP_COMMANDS (default 3000)

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <sstream>

#include "agora/core/canonical.hpp"
#include "agora/reference/ref_book.hpp"
#include "../support/harness.hpp"
#include "../support/random_flow.hpp"

using namespace agora;
using agora::testing::FlowConfig;
using agora::testing::Harness;
using agora::testing::RandomFlow;
using Ref = reference::RefBook;

namespace {

std::uint64_t env_or(const char* name, std::uint64_t def) {
  const char* v = std::getenv(name);
  if (!v || !*v) return def;
  return std::strtoull(v, nullptr, 10);
}

std::vector<InstrumentSpec> specs_for_seed(std::uint64_t seed) {
  // Every fourth seed uses tiny books so capacity rejection paths run often.
  const std::uint32_t cap = seed % 4 == 0 ? 8 : 4096;
  return {make_test_instrument(1, cap), make_test_instrument(2, cap)};
}

ExchangeConfig config_for_seed(std::uint64_t seed) {
  ExchangeConfig c;
  if (seed % 7 == 0) c.dedup_capacity = 2500;  // exercise idempotency-table exhaustion
  return c;
}

std::vector<Command> generate(std::uint64_t seed, std::size_t n) {
  // Generation must observe the events the commands produce, so it runs an
  // exchange alongside; the resulting command list is then replayable.
  Harness<Ref> h(specs_for_seed(seed), config_for_seed(seed));
  RandomFlow flow(FlowConfig{seed, {1, 2}, 1000, 4});
  std::vector<Command> cmds;
  cmds.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    cmds.push_back(flow.next());
    try {
      h.run(cmds.back());
    } catch (const std::exception&) {
      break;  // a broken engine threw: keep the prefix so check_flow reproduces and shrinks it
    }
    for (const Event& e : h.last) flow.observe(e);
  }
  return cmds;
}

// Runs a command list; returns a failure description or nullopt.
std::optional<std::string> check_flow(std::uint64_t seed, const std::vector<Command>& cmds,
                                      std::size_t snapshot_every = 64) {
  Harness<Ref> h(specs_for_seed(seed), config_for_seed(seed));
  try {
    for (std::size_t i = 0; i < cmds.size(); ++i) {
      h.run(cmds[i]);
      if (!h.problems.empty() || !h.auditor.ok())
        return "after command " + std::to_string(i) + ":\n" + h.diagnostics();
      if (snapshot_every && i % snapshot_every == 0) {
        for (InstrumentId id : h.ex.instruments()) h.auditor.verify_snapshot(id, h.ex.book(id)->snapshot());
        if (!h.auditor.ok()) return "snapshot check after command " + std::to_string(i) + ":\n" + h.diagnostics();
      }
    }
  } catch (const std::exception& ex) {
    return std::string("exception: ") + ex.what();
  }
  if (!h.verify()) return "final verification:\n" + h.diagnostics();
  return std::nullopt;
}

std::vector<Command> shrink(std::uint64_t seed, std::vector<Command> cmds) {
  for (std::size_t chunk = cmds.size() / 2; chunk >= 1; chunk /= 2) {
    std::size_t i = 0;
    while (i < cmds.size()) {
      std::vector<Command> trial;
      trial.reserve(cmds.size());
      for (std::size_t j = 0; j < cmds.size(); ++j)
        if (j < i || j >= i + chunk) trial.push_back(cmds[j]);
      if (check_flow(seed, trial, 1))
        cmds = std::move(trial);
      else
        i += chunk;
    }
  }
  return cmds;
}

std::string dump(const std::vector<Command>& cmds) {
  std::ostringstream os;
  for (const Command& c : cmds)
    os << "  {type=" << int(c.type) << " inst=" << c.instrument << " src=" << c.source << " cid=" << c.client_cmd_id
       << " side=" << int(c.side) << " otype=" << int(c.order_type) << " tif=" << int(c.tif) << " px=" << c.price
       << " qty=" << c.qty << " oid=" << c.order_id << " sess=" << int(c.session) << "}\n";
  return os.str();
}

std::vector<Event> run_events(std::uint64_t seed, const std::vector<Command>& cmds) {
  Harness<Ref> h(specs_for_seed(seed), config_for_seed(seed));
  try {
    for (const Command& c : cmds) h.run(c);
  } catch (const std::exception&) {
    // only reachable with a broken engine; callers compare streams
  }
  return h.all;
}

}  // namespace

TEST_CASE("property: random flows preserve invariants, lifecycle and conservation") {
  const std::uint64_t seeds = env_or("AGORA_PROP_SEEDS", 64);
  const std::size_t n = env_or("AGORA_PROP_COMMANDS", 3000);
  std::uint64_t total_events = 0, total_trades = 0, total_rejects = 0;
  std::vector<std::uint64_t> by_reason(32, 0);
  for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
    const auto cmds = generate(seed, n);
    if (auto err = check_flow(seed, cmds)) {
      const auto small = shrink(seed, cmds);
      FAIL("seed " + std::to_string(seed) + " failed: " + *err + "\nshrunk to " + std::to_string(small.size()) +
           " command(s):\n" + dump(small) + "failure on shrunk flow: " + check_flow(seed, small, 1).value_or("?"));
      return;
    }
    for (const Event& e : run_events(seed, cmds)) {
      ++total_events;
      if (e.type == EventType::TradeExecuted) ++total_trades;
      if (e.type == EventType::OrderRejected) {
        ++total_rejects;
        ++by_reason[e.reason];
      }
    }
  }
  std::printf("  reject breakdown:");
  for (std::size_t r = 0; r < by_reason.size(); ++r)
    if (by_reason[r]) std::printf(" %s=%llu", std::string(to_string(static_cast<RejectReason>(r))).c_str(),
                                  static_cast<unsigned long long>(by_reason[r]));
  std::printf("\n");
  std::printf("  property: %llu seeds x %zu commands -> %llu events, %llu trades, %llu rejects\n",
              static_cast<unsigned long long>(seeds), n, static_cast<unsigned long long>(total_events),
              static_cast<unsigned long long>(total_trades), static_cast<unsigned long long>(total_rejects));
  CHECK(total_trades > 0);
  CHECK(total_rejects > 0);
}

TEST_CASE("property: every reject reason and cancel reason is exercised by the flow") {
  std::vector<bool> reject_seen(32, false), cancel_seen(8, false);
  for (std::uint64_t seed = 1; seed <= 16; ++seed)
    for (const Event& e : run_events(seed, generate(seed, 3000))) {
      if (e.type == EventType::OrderRejected) reject_seen[e.reason] = true;
      if (e.type == EventType::OrderCanceled) cancel_seen[e.reason] = true;
    }
  // Reasons the random flow is designed to hit. (InvalidCommandType,
  // InvalidOrderType, OrderIdExhausted are covered by handwritten tests.)
  const RejectReason expected[] = {
      RejectReason::UnknownInstrument, RejectReason::InvalidSide,      RejectReason::InvalidTif,
      RejectReason::SessionClosed,     RejectReason::InvalidPrice,     RejectReason::InvalidQty,
      RejectReason::NoLiquidity,       RejectReason::UnknownOrder,     RejectReason::NotOwner,
      RejectReason::DuplicateConflict, RejectReason::BookCapacityExhausted,
      RejectReason::DedupCapacityExhausted, RejectReason::InvalidSessionState};
  for (RejectReason r : expected)
    if (!reject_seen[static_cast<std::size_t>(r)]) FAIL("reject reason never exercised: " + std::string(to_string(r)));
  for (CancelReason r : {CancelReason::UserRequested, CancelReason::IocResidual, CancelReason::FokUnfillable,
                         CancelReason::MarketResidual, CancelReason::SessionEnd})
    if (!cancel_seen[static_cast<std::size_t>(r)]) FAIL("cancel reason never exercised: " + std::string(to_string(r)));
}

TEST_CASE("determinism: identical seed and commands give identical event streams") {
  for (std::uint64_t seed : {3ull, 17ull, 4242ull}) {
    const auto a = run_events(seed, generate(seed, 2000));
    const auto b = run_events(seed, generate(seed, 2000));
    CHECK_EQ(canonical::first_divergence(a, b), -1);
    CHECK_EQ(canonical::hash_events(a), canonical::hash_events(b));
  }
  const auto x = run_events(1, generate(1, 500));
  const auto y = run_events(2, generate(2, 500));
  CHECK(canonical::hash_events(x) != canonical::hash_events(y));
}

TEST_CASE("determinism: pinned golden stream hash (cross-build / cross-platform regression)") {
  // This value was produced by this code base itself (Windows x86-64, MinGW
  // GCC 16.2, Debug and Release). It is NOT evidence of correctness — only a
  // tripwire: if another compiler, platform or optimisation level yields a
  // different hash, locate the first divergent event before changing it.
  const auto events = run_events(2026, generate(2026, 5000));
  const std::uint64_t h = canonical::hash_events(events);
  std::printf("  golden: seed 2026 x 5000 commands -> %zu events, hash 0x%016llx\n", events.size(),
              static_cast<unsigned long long>(h));
  constexpr std::uint64_t kGolden = 0x084ce0dac06cbdf9ull;  // pinned 2026-12-15, Debug == Release
  if (kGolden != 0) CHECK_EQ(h, kGolden);
}
