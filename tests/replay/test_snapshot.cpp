// Snapshot files: encoding, snapshot plus tail on every engine, fallback when
// a snapshot is unusable, and crashes while one is written.

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/reference/ref_book.hpp"
#include "agora/replay/journaled_exchange.hpp"
#include "../framework/test.hpp"
#include "../support/journal_run.hpp"
#include "../support/sim_directory.hpp"

using namespace agora;
using namespace agora::replay;
using agora::testing::Recorded;
using agora::testing::RunSpec;
using agora::testing::SimCrash;
using agora::testing::SimDirectory;
using Book = book::PoolSparseBook;
using Journaled = JournaledExchange<Book>;

namespace {

const WriterOptions kSmallChunks{6'000};
const BatchLimits kBatch{5, 1u << 20};

Recorded plan_for(std::uint64_t seed, std::size_t n, IdempotencyMode mode, DurabilityMode durability) {
  RunSpec s;
  s.seed = seed;
  s.commands = n;
  s.mode = mode;
  s.retry_window = 8;  // rings wrap
  Recorded r = testing::record_run<Book>(s);
  r.meta.durability = durability;
  return r;
}

// State after each number of commands, 0 to all.
template <class B>
std::vector<ExchangeState> states(const Recorded& plan) {
  Exchange<B> ex(plan.meta.config);
  REQUIRE(register_instruments(plan.meta, ex) == SpecError::None);
  std::vector<ExchangeState> out{*ex.export_state()};
  std::vector<Event> ev;
  for (const Transaction& t : plan.txns) {
    ex.process(t.command, ev);
    const auto s = ex.export_state();
    REQUIRE(s.has_value());
    out.push_back(*s);
  }
  return out;
}

// Restores into engine B and runs the rest. Empty if every event agrees.
template <class B>
std::string tail_on(const Recorded& plan, const ExchangeState& from) {
  Exchange<B> ex(plan.meta.config);
  if (const RestoreError e = ex.restore_state(from); e != RestoreError::None) return std::string(to_string(e));
  std::vector<Event> got;
  for (std::size_t i = static_cast<std::size_t>(from.next_ingress_seq - 1); i < plan.txns.size(); ++i) {
    got.clear();
    ex.process(plan.txns[i].command, got);
    if (got != plan.txns[i].events) return "events differ at command " + std::to_string(i + 1);
  }
  return ex.export_state() == plan.final_state ? "" : "final state differs";
}

ReadStatus decode_status(std::span<const std::uint8_t> b) {
  JournalMeta m;
  ExchangeState s;
  std::string why;
  return decode_snapshot(b, m, s, why);
}

// Runs the plan with a snapshot after every 15 commands.
void run_with_snapshots(SimDirectory& d, const Recorded& plan, Seq& acked, JournalError& err, bool close = true) {
  const auto x = Journaled::create(&d, plan.meta, err, kSmallChunks, kBatch);
  if (!x) return;
  std::vector<Event> out;
  const auto note = [&] {
    if (!out.empty()) acked = out.back().ingress_seq;
  };
  for (std::size_t i = 0; i < plan.txns.size() && err == JournalError::None; ++i) {
    err = x->submit(plan.txns[i].command, out);
    note();
    if (err == JournalError::None && (i + 1) % 15 == 0) err = x->snapshot(out);
    note();
  }
  if (err == JournalError::None && close) err = x->close(out);
  note();
}

}  // namespace

TEST_CASE("snapshot: restoring at any point and running the tail gives the same events on every engine") {
  std::uint64_t points = 0;
  for (const IdempotencyMode mode : {IdempotencyMode::Exact, IdempotencyMode::Sequenced})
    for (std::uint64_t seed = 1; seed <= 3; ++seed) {
      const Recorded plan = plan_for(seed, 400, mode, DurabilityMode::Memory);
      const auto at = states<Book>(plan);
      const auto ref = states<reference::RefBook>(plan);
      Rng rng(seed);
      std::vector<std::size_t> where{0, 1, 400};
      for (int i = 0; i < 12; ++i) where.push_back(static_cast<std::size_t>(rng.below(401)));
      for (const std::size_t n : where) {
        const Bytes b = encode_snapshot(plan.meta, at[n]);
        CHECK(b == encode_snapshot(plan.meta, ref[n]));  // engine leaves no trace
        JournalMeta m;
        ExchangeState s;
        std::string why;
        REQUIRE(decode_snapshot(b, m, s, why) == ReadStatus::Ok);
        CHECK(s == at[n]);
        CHECK(encode_meta(m) == encode_meta(plan.meta));
        for (const std::string& e : {tail_on<reference::RefBook>(plan, s), tail_on<book::PoolSparseBook>(plan, s),
                                     tail_on<book::PoolDenseBook>(plan, s), tail_on<book::PoolHashedBook>(plan, s)})
          if (!e.empty()) {
            FAIL("seed " + std::to_string(seed) + ", snapshot at " + std::to_string(n) + ": " + e);
            return;
          }
        ++points;
      }
    }
  std::printf("  snapshot + tail: %llu snapshot points, each on 4 engines\n", static_cast<unsigned long long>(points));
}

TEST_CASE("snapshot: every flipped bit and every truncation is refused") {
  const Recorded plan = plan_for(1, 60, IdempotencyMode::Sequenced, DurabilityMode::Memory);
  const Bytes b = encode_snapshot(plan.meta, plan.final_state);
  for (std::size_t i = 0; i < b.size() * 8; ++i) {
    Bytes x = b;
    x[i / 8] = static_cast<std::uint8_t>(x[i / 8] ^ (1u << (i % 8)));
    if (decode_status(x) == ReadStatus::Ok) {
      FAIL("accepted with bit " + std::to_string(i) + " flipped");
      return;
    }
  }
  for (std::size_t n = 0; n < b.size(); ++n)
    if (decode_status(std::span(b).first(n)) != ReadStatus::CutOff) {
      FAIL("cut at " + std::to_string(n) + " not reported as cut off");
      return;
    }
  Bytes longer(b.size() + 1);
  std::copy(b.begin(), b.end(), longer.begin());
  CHECK(decode_status(longer) == ReadStatus::Invalid);
  CHECK(decode_status(plan.bytes) == ReadStatus::Invalid);  // a journal chunk is no snapshot
}

TEST_CASE("snapshot: rows beyond one record split and rejoin") {
  Recorded plan = plan_for(1, 1, IdempotencyMode::Exact, DurabilityMode::Memory);
  ExchangeState big = plan.final_state;
  const std::size_t per_record = ((1u << 20) - 12) / 53;
  for (const std::size_t n : {per_record, per_record + 1, 2 * per_record + 7}) {
    big.idempotency.assign(n, IdempotencyRow{});
    for (std::size_t i = 0; i < n; ++i) big.idempotency[i].client_cmd_id = i;
    JournalMeta m;
    ExchangeState s;
    std::string why;
    REQUIRE(decode_snapshot(encode_snapshot(plan.meta, big), m, s, why) == ReadStatus::Ok);
    CHECK(s == big);
  }
  big.config.retry_window += 1;
  bool threw = false;
  try {
    (void)encode_snapshot(plan.meta, big);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  CHECK(threw);
}

TEST_CASE("snapshot: recovery uses the newest, falls back when it is bad, and never trusts it over the journal") {
  const Recorded plan = plan_for(1, 50, IdempotencyMode::Sequenced, DurabilityMode::BatchFsync);
  SimDirectory d;
  Seq acked = 0;
  JournalError err{};
  run_with_snapshots(d, plan, acked, err);
  REQUIRE(err == JournalError::None);
  const auto files = d.contents();
  const std::string s15 = snapshot_name(15), s30 = snapshot_name(30), s45 = snapshot_name(45);
  REQUIRE(files.count(s15) == 1 && files.count(s30) == 1 && files.count(s45) == 1);

  RecoverOptions opt;
  opt.use_snapshot = true;
  RecoverReport r;
  const auto open = [&](const std::map<std::string, Bytes>& m) {
    SimDirectory x;
    x.set_contents(m);
    const auto j = Journaled::open(x, r, opt, kSmallChunks, kBatch);
    return j != nullptr && j->exchange().export_state() == plan.final_state;
  };
  CHECK(open(files));
  CHECK_EQ(r.snapshot, 45u);
  CHECK(r.snapshots_refused.empty());

  auto m = files;
  m[s45][100] ^= 1;
  CHECK(open(m));
  CHECK_EQ(r.snapshot, 30u);
  CHECK(r.snapshots_refused.find(s45) != std::string::npos);

  m[s30] = files.at(s15);  // intact, but not what its name says
  m[s15].clear();
  CHECK(open(m));
  CHECK_EQ(r.snapshot, 0u);  // full replay

  // Sound encoding, impossible state: restore_state() must catch it.
  JournalMeta meta;
  ExchangeState state;
  std::string why;
  REQUIRE(decode_snapshot(files.at(s45), meta, state, why) == ReadStatus::Ok);
  state.next_order_id = 0;
  m = files;
  m[s45] = encode_snapshot(meta, state);
  CHECK(open(m));
  CHECK_EQ(r.snapshot, 30u);

  // A wrong but possible state: replaying the tail must expose it.
  REQUIRE(decode_snapshot(files.at(s45), meta, state, why) == ReadStatus::Ok);
  state.next_event_seq += 1;
  m[s45] = encode_snapshot(meta, state);
  CHECK(!open(m));
  CHECK(r.error == JournalError::Diverged);

  // The journal is shorter than its snapshot: records are missing.
  m = files;
  while (m.rbegin()->first != s15) m.erase(m.rbegin()->first);
  m[snapshot_name(51)] = Bytes{};  // even if unreadable
  CHECK(!open(m));
  CHECK(r.error == JournalError::MissingCommitted);
  opt.use_snapshot = false;
  CHECK(!open(m));
  CHECK(r.error == JournalError::MissingCommitted);

  // Repeating a snapshot is harmless; replacing a different one is refused.
  CHECK(write_snapshot(d, plan.meta, states<Book>(plan)[45]) == JournalError::None);
  CHECK(d.contents() == files);
  SimDirectory other;
  other.set_contents({{s45, Bytes{1}}});
  CHECK(write_snapshot(other, plan.meta, states<Book>(plan)[45]) == JournalError::Exists);
  // A snapshot without chunks: the journal was lost. Neither recover nor restart.
  CHECK(inspect(other).error == JournalError::Corrupt);
  CHECK(Journaled::create(&other, plan.meta, err) == nullptr);
  CHECK(err == JournalError::Exists);
}

TEST_CASE("snapshot: crash at every file operation of a run that takes snapshots") {
  std::uint64_t cases = 0, used = 0;
  for (const DurabilityMode mode : {DurabilityMode::Buffered, DurabilityMode::BatchFsync}) {
    const Recorded plan = plan_for(2, 40, IdempotencyMode::Exact, mode);
    const auto at = states<Book>(plan);
    SimDirectory whole;
    Seq ignore = 0;
    JournalError err{};
    run_with_snapshots(whole, plan, ignore, err);
    REQUIRE(err == JournalError::None);
    for (std::uint64_t op = 0; op < whole.ops; ++op) {
      SimDirectory d(op + 1);
      d.crash_at = op;
      Seq acked = 0;
      try {
        run_with_snapshots(d, plan, acked, err);
      } catch (const SimCrash&) {
      }
      for (std::uint64_t image = 0; image < 6; ++image) {
        const auto loss = image == 0 ? SimDirectory::Loss::ProcessOnly : SimDirectory::Loss::Power;
        for (const bool use : {true, false}) {
          const auto after = d.after_crash(loss, op * 100 + image);
          RecoverOptions opt;
          opt.use_snapshot = use;
          opt.require_ingress = mode == DurabilityMode::BatchFsync || image == 0 ? acked : 0;
          RecoverReport r;
          auto x = Journaled::open(*after, r, opt, kSmallChunks, kBatch);
          if (!x && r.error == JournalError::NoJournal && acked == 0) continue;
          if (!x && r.error == JournalError::UnprovenDamage) {
            opt.discard_unproven = true;
            x = Journaled::open(*after, r, opt, kSmallChunks, kBatch);
          }
          if (!x || x->exchange().export_state() != at[static_cast<std::size_t>(r.last_ingress)] ||
              !r.snapshots_refused.empty()) {
            FAIL("crash at operation " + std::to_string(op) + ", image " + std::to_string(image) + ": " +
                 std::string(to_string(r.error)) + " " + r.detail + r.snapshots_refused);
            return;
          }
          ++cases;
          used += r.snapshot > 0;
        }
      }
    }
  }
  std::printf("  crashes with snapshots: %llu recovered, %llu of them from a snapshot\n",
              static_cast<unsigned long long>(cases), static_cast<unsigned long long>(used));
  CHECK(used > 0);
}

TEST_CASE("snapshot: a failed snapshot leaves the journal usable") {
  const Recorded plan = plan_for(1, 20, IdempotencyMode::Exact, DurabilityMode::BatchFsync);
  for (std::uint64_t skip = 0; skip < 4; ++skip) {  // list, create, append, sync of the snapshot file
    SimDirectory d;
    JournalError err{};
    const auto x = Journaled::create(&d, plan.meta, err, {}, kBatch);
    REQUIRE(x != nullptr);
    std::vector<Event> out;
    for (std::size_t i = 0; i < 10; ++i) REQUIRE(x->submit(plan.txns[i].command, out) == JournalError::None);
    d.fail_at = d.ops + 1 + skip;  // ops + 0 is the journal's own sync
    CHECK(x->snapshot(out) == JournalError::Io);
    d.fail_at = SimDirectory::kNever;
    CHECK(x->snapshot(out) == JournalError::None);
    for (std::size_t i = 10; i < 20; ++i) CHECK(x->submit(plan.txns[i].command, out) == JournalError::None);
    CHECK(x->close(out) == JournalError::None);
    CHECK_EQ(out.back().ingress_seq, 20u);
    RecoverReport r;
    RecoverOptions opt;
    opt.use_snapshot = true;
    const auto y = Journaled::open(d, r, opt);
    REQUIRE(y != nullptr);
    CHECK_EQ(r.snapshot, 10u);
    CHECK(y->exchange().export_state() == plan.final_state);
  }
}
