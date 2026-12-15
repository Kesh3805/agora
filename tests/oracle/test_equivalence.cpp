// Oracle equivalence (PRD FR-EX-03, M2 gate): every optimized book must
// produce exactly the reference book's canonical events and snapshots for the
// same commands.
//
// The engines run in lockstep. After every command the event vectors are
// compared field-for-field (not by hash); every 32 commands, and at the end,
// full canonical snapshots of every instrument are compared. Each optimized
// engine additionally runs its own invariant check and the independent
// EventAuditor after every command (via Harness). On divergence the command
// stream is shrunk to a minimal reproduction.
//
// Scale: AGORA_EQ_SEEDS (default 64), AGORA_EQ_COMMANDS (default 4000).

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <sstream>

#include "agora/book/pool_book.hpp"
#include "agora/core/canonical.hpp"
#include "agora/reference/ref_book.hpp"
#include "../support/harness.hpp"
#include "../support/random_flow.hpp"

using namespace agora;
using agora::testing::FlowConfig;
using agora::testing::Harness;
using agora::testing::RandomFlow;
using Ref = reference::RefBook;
using Sparse = book::PoolSparseBook;
using Dense = book::PoolDenseBook;
using Hashed = book::PoolHashedBook;

namespace {

std::uint64_t env_or(const char* name, std::uint64_t def) {
  const char* v = std::getenv(name);
  return (v && *v) ? std::strtoull(v, nullptr, 10) : def;
}

// Where prices sit inside the band decides which bitmap words and summary
// levels a book uses. Mids are placed just past 64^1..64^3 offsets so flow
// crosses word and summary boundaries; price_scale sets how many levels exist.
struct Profile {
  const char* name;
  Price min_price, max_price, mid, price_scale;
  Qty max_order_qty, qty_scale;
};
constexpr Profile kProfiles[] = {
    {"one word", 0, 0, 1000, 1, 0, 1},  // 0 = keep the test instrument's own bounds
    {"word edge", 1, 100'000, 1025, 4, 0, 1},
    {"summary edge", 1, 100'000, 4097, 60, 0, 1},
    {"negative band", -5'000, 5'000, -8, 100, 0, 1},
    {"wide band, large quantities", 1, 1 << 21, 262'145, 3'000, 1'000'000'000'000, 30'000'000'000},
};
const Profile& profile_for_seed(std::uint64_t seed) { return kProfiles[seed % std::size(kProfiles)]; }

// Varies capacity (pool exhaustion / slot reuse) and band width (dense
// bitmap sizes, band edges) across seeds.
std::vector<InstrumentSpec> specs_for_seed(std::uint64_t seed) {
  std::vector<InstrumentSpec> specs;
  for (InstrumentId id : {InstrumentId{1}, InstrumentId{2}}) {
    InstrumentSpec s = make_test_instrument(id, seed % 4 == 0 ? 8 : (seed % 4 == 1 ? 64 : 4096));
    const Profile& p = profile_for_seed(seed);
    if (p.min_price != 0) {
      s.min_price = p.min_price;
      s.max_price = p.max_price;
    }
    s.market_collar_ticks *= p.price_scale;
    if (p.max_order_qty != 0) s.max_order_qty = p.max_order_qty;
    if (seed % 3 == 0) {  // narrow band: prices near mid hit both band edges
      s.min_price = p.mid - 5 * p.price_scale;
      s.max_price = p.mid + 4 * p.price_scale;
      s.market_collar_ticks = 3 * p.price_scale;
    }
    specs.push_back(s);
  }
  return specs;
}

ExchangeConfig config_for_seed(std::uint64_t seed) {
  ExchangeConfig c;
  if (seed % 7 == 0) c.dedup_capacity = 1500;
  if (seed % 4 == 3) c.idempotency = IdempotencyMode::Sequenced;  // pool books under both modes
  return c;
}

struct Engines {
  explicit Engines(std::uint64_t seed)
      : ref(specs_for_seed(seed), config_for_seed(seed)),
        sparse(specs_for_seed(seed), config_for_seed(seed)),
        dense(specs_for_seed(seed), config_for_seed(seed)),
        hashed(specs_for_seed(seed), config_for_seed(seed)) {}
  Harness<Ref> ref;
  Harness<Sparse> sparse;
  Harness<Dense> dense;
  Harness<Hashed> hashed;
};

template <class H>
std::optional<std::string> compare_step(const char* name, const Harness<Ref>& ref, H& other) {
  if (ref.last != other.last) {
    const auto i = canonical::first_divergence(ref.last, other.last);
    std::ostringstream os;
    os << name << " diverges at event " << i << " of this command\n";
    const auto show = [&](const char* who, const std::vector<Event>& v) {
      os << "    " << who << ":\n";
      for (const Event& e : v) os << "      " << format_event_full(e) << "\n";
    };
    show("reference", ref.last);
    show(name, other.last);
    return os.str();
  }
  if (!other.problems.empty() || !other.auditor.ok()) return std::string(name) + " self-check:\n" + other.diagnostics();
  return std::nullopt;
}

template <class H>
std::optional<std::string> compare_snapshots(const char* name, const Harness<Ref>& ref, const H& other) {
  for (InstrumentId id : ref.ex.instruments())
    if (!(ref.ex.book(id)->snapshot() == other.ex.book(id)->snapshot()))
      return std::string(name) + " snapshot differs on instrument " + std::to_string(id) + "\n  reference:\n" +
             format_ladder(ref.ex.book(id)->snapshot()) + "  " + name + ":\n" + format_ladder(other.ex.book(id)->snapshot());
  return std::nullopt;
}

// Runs a fixed command list through all engines. Returns the first failure.
std::optional<std::string> check(std::uint64_t seed, const std::vector<Command>& cmds, std::size_t snap_every = 32) {
  Engines e(seed);
  try {
    for (std::size_t i = 0; i < cmds.size(); ++i) {
      e.ref.run(cmds[i]);
      e.sparse.run(cmds[i]);
      e.dense.run(cmds[i]);
      e.hashed.run(cmds[i]);
      const std::string at = "command " + std::to_string(i) + ": ";
      if (auto d = compare_step("pool_sparse", e.ref, e.sparse)) return at + *d;
      if (auto d = compare_step("pool_dense", e.ref, e.dense)) return at + *d;
      if (auto d = compare_step("pool_hashed", e.ref, e.hashed)) return at + *d;
      if (i % snap_every == 0) {
        if (auto d = compare_snapshots("pool_sparse", e.ref, e.sparse)) return at + *d;
        if (auto d = compare_snapshots("pool_dense", e.ref, e.dense)) return at + *d;
        if (auto d = compare_snapshots("pool_hashed", e.ref, e.hashed)) return at + *d;
      }
    }
  } catch (const std::exception& ex) {
    return std::string("exception: ") + ex.what();
  }
  if (auto d = compare_snapshots("pool_sparse", e.ref, e.sparse)) return "final: " + *d;
  if (auto d = compare_snapshots("pool_dense", e.ref, e.dense)) return "final: " + *d;
  if (auto d = compare_snapshots("pool_hashed", e.ref, e.hashed)) return "final: " + *d;
  if (!e.ref.verify()) return "reference final verification:\n" + e.ref.diagnostics();
  if (!e.sparse.verify()) return "pool_sparse final verification:\n" + e.sparse.diagnostics();
  if (!e.dense.verify()) return "pool_dense final verification:\n" + e.dense.diagnostics();
  if (!e.hashed.verify()) return "pool_hashed final verification:\n" + e.hashed.diagnostics();
  return std::nullopt;
}

// The generator observes the REFERENCE engine's events only.
std::vector<Command> generate(std::uint64_t seed, std::size_t n) {
  Harness<Ref> h(specs_for_seed(seed), config_for_seed(seed));
  const Profile& p = profile_for_seed(seed);
  RandomFlow flow(FlowConfig{seed, {1, 2}, p.mid, 4, p.price_scale, p.qty_scale});
  std::vector<Command> cmds;
  for (std::size_t i = 0; i < n; ++i) {
    cmds.push_back(flow.next());
    try {
      h.run(cmds.back());
    } catch (const std::exception&) {
      break;
    }
    for (const Event& ev : h.last) flow.observe(ev);
  }
  return cmds;
}

std::vector<Command> shrink(std::uint64_t seed, std::vector<Command> cmds) {
  for (std::size_t chunk = cmds.size() / 2; chunk >= 1; chunk /= 2) {
    std::size_t i = 0;
    while (i < cmds.size()) {
      std::vector<Command> trial;
      for (std::size_t j = 0; j < cmds.size(); ++j)
        if (j < i || j >= i + chunk) trial.push_back(cmds[j]);
      if (check(seed, trial, 1))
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

}  // namespace

TEST_CASE("equivalence: pool_sparse, pool_dense and pool_hashed match the reference event-for-event") {
  const std::uint64_t seeds = env_or("AGORA_EQ_SEEDS", 64);
  const std::size_t n = env_or("AGORA_EQ_COMMANDS", 4000);
  std::uint64_t events = 0, trades = 0, commands = 0;
  std::uint64_t trades_by_profile[std::size(kProfiles)] = {};
  for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
    const auto cmds = generate(seed, n);
    if (auto err = check(seed, cmds)) {
      const auto small = shrink(seed, cmds);
      FAIL("seed " + std::to_string(seed) + ": " + *err + "\nshrunk to " + std::to_string(small.size()) +
           " command(s):\n" + dump(small) + "failure on shrunk stream: " + check(seed, small, 1).value_or("?"));
      return;
    }
    commands += cmds.size();
    Harness<Ref> h(specs_for_seed(seed), config_for_seed(seed));
    for (const Command& c : cmds) h.run(c);
    for (const Event& e : h.all) {
      ++events;
      trades += e.type == EventType::TradeExecuted;
      trades_by_profile[seed % std::size(kProfiles)] += e.type == EventType::TradeExecuted;
    }
  }
  std::printf("  equivalence: %llu seeds, %llu commands, %llu events (%llu trades) identical across 4 engines\n",
              static_cast<unsigned long long>(seeds), static_cast<unsigned long long>(commands),
              static_cast<unsigned long long>(events), static_cast<unsigned long long>(trades));
  // A profile that never trades would prove little while looking covered.
  for (std::size_t i = 0; i < std::size(kProfiles); ++i) {
    std::printf("    %-28s %llu trades\n", kProfiles[i].name, static_cast<unsigned long long>(trades_by_profile[i]));
    if (seeds >= std::size(kProfiles) && n >= 1000) CHECK(trades_by_profile[i] > 0);
  }
}

TEST_CASE("equivalence: golden stream hash is identical for every engine") {
  const auto cmds = generate(2026, 5000);
  Engines e(2026);
  for (const Command& c : cmds) {
    e.ref.run(c);
    e.sparse.run(c);
    e.dense.run(c);
    e.hashed.run(c);
  }
  const auto h_ref = canonical::hash_events(e.ref.all);
  CHECK_EQ(h_ref, canonical::hash_events(e.sparse.all));
  CHECK_EQ(h_ref, canonical::hash_events(e.dense.all));
  CHECK_EQ(canonical::first_divergence(e.ref.all, e.sparse.all), -1);
  CHECK_EQ(canonical::first_divergence(e.ref.all, e.dense.all), -1);
  CHECK_EQ(h_ref, canonical::hash_events(e.hashed.all));
  CHECK_EQ(canonical::first_divergence(e.ref.all, e.hashed.all), -1);
}
