// Crash, error, corruption and truncation tests for the journal.
//
// The property behind all of them: after a crash, recovery either yields
// exactly the first n submitted commands, with n at least the number
// acknowledged, or refuses and says so. It never yields anything else.

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/core/crc32c.hpp"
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
using Loss = SimDirectory::Loss;
using Book = book::PoolSparseBook;  // small: the tests below build thousands of exchanges
using Journaled = JournaledExchange<Book>;

namespace {

const WriterOptions kSmallChunks{6'000};  // several chunks in a short run
const BatchLimits kBatch{5, 1u << 20};

Recorded planned(std::uint64_t seed, std::size_t n, DurabilityMode mode) {
  RunSpec s;
  s.seed = seed;
  s.commands = n;
  s.mode = seed % 2 == 0 ? IdempotencyMode::Sequenced : IdempotencyMode::Exact;
  Recorded r = testing::record_run<Book>(s);
  r.meta.durability = mode;
  return r;
}

struct Progress {
  std::size_t submitted = 0;
  Seq acked = 0;  // highest command whose events were released
  JournalError error = JournalError::None;
  std::vector<Event> released;
};

// Runs commands [from, end) and closes. Throws SimCrash if told to.
void drive(Journaled& x, const Recorded& plan, std::size_t from, Progress& p) {
  const auto note = [&] {
    if (!p.released.empty()) p.acked = p.released.back().ingress_seq;
  };
  for (std::size_t i = from; i < plan.txns.size(); ++i) {
    p.submitted = i + 1;
    p.error = x.submit(plan.txns[i].command, p.released);
    note();
    if (p.error != JournalError::None) return;
  }
  p.error = x.close(p.released);
  note();
}

void run_all(SimDirectory& d, const Recorded& plan, Progress& p) {
  const auto x = Journaled::create(&d, plan.meta, p.error, kSmallChunks, kBatch);
  if (x) drive(*x, plan, 0, p);
}

// Empty if the journal in `d` holds exactly the first `n` planned transactions.
std::string compare(SimDirectory& d, const RecoverReport& r, const Recorded& plan) {
  JournalSource src(d, r.chunks);
  Transaction t;
  std::size_t n = 0;
  ReadStatus s{};
  while ((s = src.next(t)) == ReadStatus::Ok) {
    if (n >= plan.txns.size() || t.ingress_seq != n + 1 || !(t.command == plan.txns[n].command) ||
        t.events != plan.txns[n].events)
      return "transaction " + std::to_string(n + 1) + " is not the one submitted";
    ++n;
  }
  if (s != ReadStatus::End) return "recovered journal does not read cleanly";
  return n == r.last_ingress ? "" : "last_ingress disagrees with the content";
}

struct Tally {
  std::uint64_t recovered = 0, refused = 0, cut = 0, unacked_kept = 0, none_yet = 0;
};

// Checks one post-crash directory. Empty if the property holds.
std::string check_after(SimDirectory& d, const Recorded& plan, const Progress& p, bool acks_hold, Tally& tally) {
  RecoverOptions opt;
  const Seq floor = acks_hold ? p.acked : 0;
  opt.require_ingress = floor;
  RecoverReport r = recover(d, opt);
  if (r.error == JournalError::NoJournal && p.submitted == 0) {
    ++tally.none_yet;
    return "";
  }
  if (r.error == JournalError::UnprovenDamage) {
    ++tally.refused;
    const auto before = d.contents();
    if (inspect(d, opt).error != JournalError::UnprovenDamage || d.contents() != before) return "refusal changed files";
    opt.discard_unproven = true;
    r = recover(d, opt);
  }
  if (r.error != JournalError::None) return std::string(to_string(r.error)) + ": " + r.detail;
  tally.cut += r.cut_bytes > 0;
  if (r.last_ingress < floor) return "an acknowledged command is missing";
  if (r.last_ingress > p.submitted) return "more commands than were submitted";
  tally.unacked_kept += r.last_ingress > p.acked;
  if (std::string e = compare(d, r, plan); !e.empty()) return e;

  // Carry on from there: finish the plan and require the planned final state.
  RecoverReport again;
  const auto x = Journaled::open(d, again, {}, kSmallChunks, kBatch);
  if (!x) return "reopen: " + std::string(to_string(again.error)) + ": " + again.detail;
  if (again.cut_bytes != 0 || again.last_ingress != r.last_ingress) return "a second recovery found something new";
  Progress rest;
  drive(*x, plan, static_cast<std::size_t>(again.last_ingress), rest);
  if (rest.error != JournalError::None) return "continuing: " + std::string(to_string(rest.error));
  const auto state = x->exchange().export_state();
  if (!state || !(*state == plan.final_state)) return "final state differs after recovery";
  const RecoverReport fin = inspect(d);
  if (fin.error != JournalError::None || fin.last_ingress != plan.txns.size()) return "final journal is not complete";
  ++tally.recovered;
  return compare(d, fin, plan);
}

void print(const char* name, const Tally& t) {
  std::printf("  %s: %llu recovered and continued, %llu first refused as unproven, %llu tails cut, "
              "%llu kept unacknowledged commands, %llu before the journal existed\n",
              name, static_cast<unsigned long long>(t.recovered), static_cast<unsigned long long>(t.refused),
              static_cast<unsigned long long>(t.cut), static_cast<unsigned long long>(t.unacked_kept),
              static_cast<unsigned long long>(t.none_yet));
}

// A finished multi-chunk journal, and one whose last chunk is still open.
std::unique_ptr<SimDirectory> finished(const Recorded& plan, bool close) {
  auto d = std::make_unique<SimDirectory>();
  JournalError err{};
  const auto x = Journaled::create(d.get(), plan.meta, err, kSmallChunks, kBatch);
  if (!x) throw std::runtime_error("finished: create failed");
  std::vector<Event> out;
  for (const Transaction& t : plan.txns)
    if (x->submit(t.command, out) != JournalError::None) throw std::runtime_error("finished: submit failed");
  if ((close ? x->close(out) : x->commit(out)) != JournalError::None) throw std::runtime_error("finished: end failed");
  return d;
}

}  // namespace

TEST_CASE("recovery: a journal written without faults reopens complete, in every mode") {
  for (const DurabilityMode mode : {DurabilityMode::Buffered, DurabilityMode::BatchFsync})
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
      const Recorded plan = planned(seed, 120, mode);
      SimDirectory d;
      Progress p;
      run_all(d, plan, p);
      REQUIRE(p.error == JournalError::None);
      CHECK_EQ(p.acked, 120u);
      const RecoverReport r = inspect(d);
      REQUIRE(r.error == JournalError::None);
      CHECK(r.closed && r.cut_bytes == 0);
      CHECK(r.chunks >= 3);
      CHECK(compare(d, r, plan).empty());
    }
  // Memory mode: same results, no files, events at once.
  const Recorded plan = planned(1, 120, DurabilityMode::Memory);
  JournalError err{};
  const auto x = Journaled::create(nullptr, plan.meta, err);
  REQUIRE(x != nullptr);
  Progress p;
  std::vector<Event> first;
  CHECK(x->submit(plan.txns[0].command, first) == JournalError::None);
  CHECK(first == plan.txns[0].events);
  drive(*x, plan, 1, p);
  CHECK(x->exchange().export_state() == plan.final_state);
}

TEST_CASE("recovery: events are held back until the sync that covers them") {
  const Recorded plan = planned(1, 12, DurabilityMode::BatchFsync);
  SimDirectory d;
  JournalError err{};
  const auto x = Journaled::create(&d, plan.meta, err, {}, kBatch);
  REQUIRE(x != nullptr);
  std::vector<Event> out;
  for (std::size_t i = 0; i < 4; ++i) CHECK(x->submit(plan.txns[i].command, out) == JournalError::None);
  CHECK(out.empty());
  CHECK(x->submit(plan.txns[4].command, out) == JournalError::None);  // fifth: the batch is full
  REQUIRE(!out.empty());
  CHECK_EQ(out.back().ingress_seq, 5u);
  out.clear();
  d.fail_at = d.ops + 1;  // the sync of the next commit (its write is ops + 0)
  CHECK(x->submit(plan.txns[5].command, out) == JournalError::None);
  CHECK(x->commit(out) == JournalError::Io);
  CHECK(out.empty());
  CHECK(x->submit(plan.txns[6].command, out) == JournalError::Stopped);
  CHECK(x->commit(out) == JournalError::Stopped);
  CHECK(out.empty());
}

TEST_CASE("recovery: crash at every file operation, then continue") {
  Tally power, process;
  for (std::uint64_t seed = 1; seed <= 2; ++seed) {
    const Recorded plan = planned(seed, 60, DurabilityMode::BatchFsync);
    SimDirectory whole;
    Progress all;
    run_all(whole, plan, all);
    for (std::uint64_t at = 0; at < whole.ops; ++at) {
      SimDirectory d(at + 1);
      d.crash_at = at;
      Progress p;
      try {
        run_all(d, plan, p);
        FAIL("operation " + std::to_string(at) + " did not crash");
      } catch (const SimCrash&) {
      }
      for (std::uint64_t image = 0; image < 9; ++image) {
        const Loss loss = image == 0 ? Loss::ProcessOnly : Loss::Power;
        const auto after = d.after_crash(loss, at * 100 + image);
        const std::string e = check_after(*after, plan, p, true, image == 0 ? process : power);
        if (!e.empty()) {
          FAIL("seed " + std::to_string(seed) + ", crash at operation " + std::to_string(at) + ", image " +
               std::to_string(image) + ", " + std::to_string(p.acked) + " acknowledged: " + e);
          return;
        }
      }
    }
  }
  print("process crash", process);
  print("power loss", power);
  CHECK_EQ(process.refused, 0u);  // without lost sectors, every tail is an ordinary cut
  CHECK(power.refused > 0 && power.cut > 0 && power.unacked_kept > 0 && power.none_yet > 0);
}

TEST_CASE("recovery: buffered mode survives a process crash and promises nothing for power loss") {
  Tally t;
  const Recorded plan = planned(3, 60, DurabilityMode::Buffered);
  SimDirectory whole;
  Progress all;
  run_all(whole, plan, all);
  for (std::uint64_t at = 0; at < whole.ops; ++at) {
    SimDirectory d(at + 1);
    d.crash_at = at;
    Progress p;
    try {
      run_all(d, plan, p);
    } catch (const SimCrash&) {
    }
    for (std::uint64_t image = 0; image < 6; ++image) {
      const bool process_only = image == 0;
      const auto after = d.after_crash(process_only ? Loss::ProcessOnly : Loss::Power, at * 100 + image);
      const std::string e = check_after(*after, plan, p, process_only, t);
      if (!e.empty()) {
        FAIL("crash at operation " + std::to_string(at) + ", image " + std::to_string(image) + ": " + e);
        return;
      }
    }
  }
  print("buffered", t);
}

TEST_CASE("recovery: an error at any file operation stops the writer, and recovery loses nothing") {
  Tally t;
  const Recorded plan = planned(1, 60, DurabilityMode::BatchFsync);
  SimDirectory whole;
  Progress all;
  run_all(whole, plan, all);
  for (std::uint64_t at = 0; at < whole.ops; ++at) {
    SimDirectory d(at + 1);
    d.fail_at = at;
    Progress p;
    run_all(d, plan, p);
    if (p.error != JournalError::Io) {
      FAIL("operation " + std::to_string(at) + " failed but the result was " + std::string(to_string(p.error)));
      return;
    }
    for (std::uint64_t image = 0; image < 4; ++image) {
      const auto after = d.after_crash(image == 0 ? Loss::ProcessOnly : Loss::Power, at * 100 + image);
      const std::string e = check_after(*after, plan, p, true, t);
      if (!e.empty()) {
        FAIL("error at operation " + std::to_string(at) + ", image " + std::to_string(image) + ": " + e);
        return;
      }
    }
  }
  print("I/O error", t);
}

TEST_CASE("recovery: a crash during recovery changes nothing that a second recovery needs") {
  const Recorded plan = planned(2, 40, DurabilityMode::BatchFsync);
  const auto base = finished(plan, false);
  auto files = base->contents();
  auto& last = files.rbegin()->second;
  last.resize(last.size() - 7);  // an unfinished final record
  SimDirectory whole;
  whole.set_contents(files);
  const RecoverReport want = recover(whole);
  REQUIRE(want.error == JournalError::None);
  CHECK(want.cut_bytes > 0);
  for (std::uint64_t at = 0; at < whole.ops; ++at)
    for (std::uint64_t image = 0; image < 6; ++image) {
      SimDirectory d(at * 10 + image);
      d.set_contents(files);
      d.crash_at = at;
      try {
        (void)recover(d);
        FAIL("no crash");
      } catch (const SimCrash&) {
      }
      const auto after = d.after_crash(image == 0 ? Loss::ProcessOnly : Loss::Power, image + 1);
      const RecoverReport r = recover(*after);
      if (r.error != JournalError::None || r.last_ingress != want.last_ingress || !compare(*after, r, plan).empty()) {
        FAIL("crash at operation " + std::to_string(at) + " of recovery: " + std::string(to_string(r.error)) + " " + r.detail);
        return;
      }
      // Whatever was cut must still exist somewhere.
      const auto now = after->contents();
      const bool saved = std::any_of(now.begin(), now.end(), [](const auto& f) { return f.first.ends_with(".bad"); });
      if (!saved) {
        FAIL("tail discarded without a copy, crash at operation " + std::to_string(at));
        return;
      }
    }
}

TEST_CASE("recovery: what recovery kept survives a power loss right after it") {
  // A process crash leaves unsynced data readable in the OS cache. Recovery
  // builds on that data, so it must make it durable first.
  const Recorded plan = planned(1, 60, DurabilityMode::BatchFsync);
  SimDirectory whole;
  Progress all;
  run_all(whole, plan, all);
  for (std::uint64_t at = 0; at < whole.ops; ++at) {
    for (const bool error : {false, true}) {  // an I/O error instead: a failed sync loses data for good
    SimDirectory d(at + 1);
    (error ? d.fail_at : d.crash_at) = at;
    Progress p;
    try {
      run_all(d, plan, p);
    } catch (const SimCrash&) {
    }
    const auto first = d.after_crash(Loss::ProcessOnly, at);
    const RecoverReport kept = recover(*first);
    if (kept.error == JournalError::NoJournal) continue;
    REQUIRE(kept.error == JournalError::None);
    for (std::uint64_t image = 0; image < 6; ++image) {
      const auto second = first->after_crash(Loss::Power, at * 100 + image);
      const RecoverReport r = recover(*second);
      if (r.error != JournalError::None || r.last_ingress != kept.last_ingress || !compare(*second, r, plan).empty()) {
        FAIL("crash at operation " + std::to_string(at) + ": recovery kept " + std::to_string(kept.last_ingress) +
             " commands, after a power loss " + std::to_string(r.last_ingress) + " remain");
        return;
      }
    }
    }
  }
}

TEST_CASE("recovery: corruption matrix, one damaged bit in every byte of every chunk") {
  const Recorded plan = planned(1, 30, DurabilityMode::BatchFsync);
  for (const bool close : {true, false}) {
    const auto base = finished(plan, close);
    const auto files = base->contents();
    const std::string last = files.rbegin()->first;
    // In the last chunk, a mark or CLOSE proves everything before it.
    ChunkReader r(files.at(last));
    REQUIRE(r.open() == ReadStatus::Ok);
    Transaction t;
    while (r.next(t) == ReadStatus::Ok) {
    }
    const std::uint64_t close_bytes = kFrameHeaderBytes + 16;
    const std::uint64_t proven = close ? files.at(last).size() - close_bytes : r.proven_end();
    std::map<JournalError, std::uint64_t> seen;
    Rng rng(9);
    for (const auto& [name, bytes] : files)
      for (std::size_t at = 0; at < bytes.size(); ++at) {
        auto bad = files;
        bad[name][at] = static_cast<std::uint8_t>(bad[name][at] ^ (1u << rng.below(8)));
        SimDirectory d;
        d.set_contents(bad);
        const RecoverReport rep = recover(d);
        // Damage to the proving record itself destroys the proof: still
        // refused, but as unproven.
        const bool must_be_corrupt = name != last || at < proven;
        const JournalError want = must_be_corrupt ? JournalError::Corrupt : JournalError::UnprovenDamage;
        if (rep.error != want || d.contents() != bad) {
          FAIL(name + " byte " + std::to_string(at) + (close ? " (closed)" : " (open)") + ": got " +
               std::string(to_string(rep.error)) + ", want " + std::string(to_string(want)) + "; " + rep.detail);
          return;
        }
        ++seen[rep.error];
      }
    std::printf("  corruption matrix, last chunk %s: %llu Corrupt, %llu UnprovenDamage, 0 accepted\n",
                close ? "closed" : "open", static_cast<unsigned long long>(seen[JournalError::Corrupt]),
                static_cast<unsigned long long>(seen[JournalError::UnprovenDamage]));
    CHECK(seen[JournalError::UnprovenDamage] > 0);
  }
}

TEST_CASE("recovery: truncation at every length of the last chunk, and of an earlier one") {
  const Recorded plan = planned(1, 30, DurabilityMode::BatchFsync);
  const auto base = finished(plan, false);
  const auto files = base->contents();
  const std::string last = files.rbegin()->first, first = files.begin()->first;
  REQUIRE(last != first);
  const std::size_t body = kFileHeaderBytes + 3 * kFrameHeaderBytes;  // less than the configuration's end
  Seq previous = 0;
  for (std::size_t n = 0; n < files.at(last).size(); ++n) {
    auto cut = files;
    cut[last].resize(n);
    SimDirectory d;
    d.set_contents(cut);
    const RecoverReport r = recover(d);
    if (r.error == JournalError::Corrupt && previous == 0) continue;  // inside header or configuration
    if (r.error != JournalError::None || r.last_ingress < previous || !compare(d, r, plan).empty()) {
      FAIL("cut at " + std::to_string(n) + ": " + std::string(to_string(r.error)) + " " + r.detail);
      return;
    }
    CHECK(n > body);
    previous = r.last_ingress;
    // A caller who knows better is believed.
    SimDirectory d2;
    d2.set_contents(cut);
    RecoverOptions opt;
    opt.require_ingress = plan.txns.size();
    CHECK(recover(d2, opt).error == (r.last_ingress == plan.txns.size() ? JournalError::None : JournalError::MissingCommitted));
    CHECK(d2.contents() == cut || r.last_ingress == plan.txns.size());
  }
  CHECK(previous > 0);
  for (std::size_t n = 0; n < files.at(first).size(); ++n) {
    auto cut = files;
    cut[first].resize(n);
    SimDirectory d;
    d.set_contents(cut);
    CHECK(recover(d).error == JournalError::Corrupt);
  }
}

TEST_CASE("recovery: bytes missing from the middle are not an unfinished tail") {
  const Recorded plan = planned(1, 30, DurabilityMode::BatchFsync);
  const auto files = finished(plan, false)->contents();
  const std::string last = files.rbegin()->first;
  ChunkReader r(files.at(last));
  REQUIRE(r.open() == ReadStatus::Ok);
  const std::uint64_t txn = r.good_end();  // the chunk's first transaction
  for (const std::ptrdiff_t gone : {1, 40, 100}) {
    auto m = files;
    Bytes& b = m[last];
    // Claim the rest of the file, as a record whose end went missing would.
    const auto at = b.begin() + static_cast<std::ptrdiff_t>(txn + kFrameHeaderBytes);
    b.erase(at, at + gone);
    Bytes header(b.begin() + static_cast<std::ptrdiff_t>(txn), at);
    const std::uint32_t len = static_cast<std::uint32_t>(b.size());
    for (std::size_t i = 0; i < 4; ++i) header[i] = static_cast<std::uint8_t>(len >> (8 * i));
    const std::uint32_t crc = crc32c(std::span<const std::uint8_t>(header).first(kFrameHeaderBytes - 4));
    for (std::size_t i = 0; i < 4; ++i) header[20 + i] = static_cast<std::uint8_t>(crc >> (8 * i));
    std::copy(header.begin(), header.end(), b.begin() + static_cast<std::ptrdiff_t>(txn));
    SimDirectory d;
    d.set_contents(m);
    // The marks after it no longer sit at the offset they name, so they prove
    // nothing, but intact records after a cut-off one are no crash either.
    CHECK(recover(d).error == JournalError::UnprovenDamage);
    CHECK(d.contents() == m);
  }
}

TEST_CASE("recovery: a client cannot forge a proof of durability") {
  // The 53 bytes of a command can spell a valid CLOSE record.
  Recorded plan = planned(1, 1, DurabilityMode::BatchFsync);
  JournalEncoder enc(plan.meta);
  Bytes b;
  enc.begin_chunk(b);
  const std::size_t txn = b.size();
  REQUIRE(enc.append(plan.txns[0].command, 1, plan.txns[0].events, b));
  Bytes fake;
  REQUIRE(append_frame(fake, RecordType::Close, 0, 999, Bytes(16, 0)));
  std::copy(fake.begin(), fake.end(), b.begin() + static_cast<std::ptrdiff_t>(txn + kFrameHeaderBytes + 24));
  SimDirectory d;
  d.set_contents({{chunk_name(1), b}});
  CHECK(inspect(d).error == JournalError::UnprovenDamage);  // not Corrupt, which has no override
}

TEST_CASE("recovery: missing, swapped, foreign and repeated pieces are refused") {
  const Recorded plan = planned(1, 60, DurabilityMode::BatchFsync);
  const auto files = finished(plan, true)->contents();
  REQUIRE(files.size() >= 3);
  const auto result = [](const std::map<std::string, Bytes>& m) {
    SimDirectory d;
    d.set_contents(m);
    return recover(d).error;
  };
  CHECK(result(files) == JournalError::None);
  CHECK(result({}) == JournalError::NoJournal);
  for (std::uint32_t gone : {1u, 2u}) {
    auto m = files;
    m.erase(chunk_name(gone));
    CHECK(result(m) == JournalError::Corrupt);
  }
  auto m = files;
  std::swap(m[chunk_name(1)], m[chunk_name(2)]);
  CHECK(result(m) == JournalError::Corrupt);
  m = files;
  m[chunk_name(2)] = finished(planned(3, 60, DurabilityMode::BatchFsync), true)->contents().at(chunk_name(2));
  CHECK(result(m) == JournalError::Corrupt);
  m = files;
  Bytes& b = m[chunk_name(1)];
  const Bytes copy(b.end() - 40, b.end());  // the CLOSE record, delivered twice
  b.insert(b.end(), copy.begin(), copy.end());
  CHECK(result(m) == JournalError::Corrupt);

  // Same run, same numbering, but not the chunk that was closed before it.
  m = files;
  Bytes& second = m[chunk_name(2)];
  FileHeader h;
  REQUIRE(decode_file_header(second, h) == ReadStatus::Ok);
  h.prev_close_crc ^= 1;
  Bytes head;
  encode_file_header(h, head);
  std::copy(head.begin(), head.end(), second.begin());
  CHECK(result(m) == JournalError::Corrupt);

  // A second journal may not be started over an existing one.
  SimDirectory d;
  d.set_contents(files);
  JournalError err{};
  CHECK(Journaled::create(&d, plan.meta, err) == nullptr);
  CHECK(err == JournalError::Exists);
  CHECK(d.contents() == files);
}

TEST_CASE("recovery: a retry after a crash gets its acknowledgement, not a second execution") {
  const Recorded plan = planned(1, 40, DurabilityMode::BatchFsync);
  const auto d = finished(plan, false);
  RecoverReport r;
  const auto x = Journaled::open(*d, r, {}, kSmallChunks, kBatch);
  REQUIRE(x != nullptr);
  std::size_t i = 39;  // the newest command that was executed, not itself a retry
  while (plan.txns[i].events[0].type != EventType::OrderAccepted) --i;
  const std::size_t orders = x->exchange().book(1)->resting_count() + x->exchange().book(2)->resting_count();
  std::vector<Event> out;
  CHECK(x->submit(plan.txns[i].command, out) == JournalError::None);
  CHECK(x->commit(out) == JournalError::None);
  REQUIRE(out.size() == 1);
  CHECK(out[0].type == EventType::DuplicateAck);
  CHECK_EQ(out[0].ref_seq, plan.txns[i].ingress_seq);
  CHECK_EQ(x->exchange().book(1)->resting_count() + x->exchange().book(2)->resting_count(), orders);
}

TEST_CASE("recovery: a journal replays on every engine, and a changed engine is named") {
  const Recorded plan = planned(2, 80, DurabilityMode::BatchFsync);
  const auto files = finished(plan, true)->contents();
  const auto opens = [&]<class B>(std::type_identity<B>) {
    SimDirectory d;
    d.set_contents(files);
    RecoverReport r;
    const auto x = JournaledExchange<B>::open(d, r, {}, kSmallChunks, kBatch);
    return x != nullptr && x->exchange().export_state() == plan.final_state;
  };
  CHECK(opens(std::type_identity<reference::RefBook>{}));
  CHECK(opens(std::type_identity<book::PoolSparseBook>{}));
  CHECK(opens(std::type_identity<book::PoolDenseBook>{}));
  CHECK(opens(std::type_identity<book::PoolHashedBook>{}));

  // Stand-in for a changed engine: a journal whose record disagrees with ours.
  JournalMeta meta = plan.meta;
  JournalEncoder enc(meta);
  Bytes b;
  enc.begin_chunk(b);
  for (const Transaction& t : plan.txns) {
    std::vector<Event> ev = t.events;
    if (t.ingress_seq == 50) ev[0].qty += 1;
    REQUIRE(enc.append(t.command, t.ingress_seq, ev, b));
  }
  SimDirectory d;
  d.set_contents({{chunk_name(1), b}});
  RecoverReport r;
  CHECK(Journaled::open(d, r) == nullptr);
  CHECK(r.error == JournalError::Diverged);
  CHECK(r.detail.find("ingress 50") != std::string::npos);
}
