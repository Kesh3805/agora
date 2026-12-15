// Journal chunk encoding, and replay across every engine.

#include <string>
#include <vector>

#include "agora/book/pool_book.hpp"
#include "agora/core/crc32c.hpp"
#include "agora/reference/ref_book.hpp"
#include "agora/replay/journal_format.hpp"
#include "agora/replay/replayer.hpp"
#include "../framework/test.hpp"
#include "../support/journal_run.hpp"

using namespace agora;
using namespace agora::replay;
using agora::testing::Recorded;
using agora::testing::RunSpec;
using agora::testing::record_run;
using Ref = reference::RefBook;

namespace {

struct Scan {
  ReadStatus status{};
  std::size_t txns = 0;
  std::uint64_t good_end = 0, proven_end = 0;
  bool opened = false;
};
Scan scan(std::span<const std::uint8_t> b) {
  ChunkReader r(b);
  Scan s;
  s.status = r.open();
  if (s.status != ReadStatus::Ok) return s;
  s.opened = true;
  Transaction t;
  while ((s.status = r.next(t)) == ReadStatus::Ok) ++s.txns;
  s.good_end = r.good_end();
  s.proven_end = r.proven_end();
  return s;
}

template <class Book>
void replay_with(const char* engine, const Recorded& rec) {
  ChunkReader r(rec.bytes);
  REQUIRE(r.open() == ReadStatus::Ok);
  Exchange<Book> ex(r.meta().config);
  REQUIRE(register_instruments(r.meta(), ex) == SpecError::None);
  const ReplayReport rep = replay_verify(r, ex);
  if (!rep.ok()) FAIL(std::string(engine) + ": " + describe(rep));
  CHECK_EQ(rep.commands, rec.txns.size());
  const auto state = ex.export_state();
  CHECK(state.has_value() && *state == rec.final_state);
}

// Replaces the body of the record at `at` and fixes both checksums: content a
// buggy writer could produce, which no checksum can catch.
Bytes forge(Bytes b, std::size_t at, std::size_t body_offset, std::vector<std::uint8_t> bytes) {
  const std::size_t len = b[at] | (std::size_t{b[at + 1]} << 8) | (std::size_t{b[at + 2]} << 16);
  for (std::size_t i = 0; i < bytes.size(); ++i) b[at + kFrameHeaderBytes + body_offset + i] = bytes[i];
  const auto put = [&](std::size_t pos, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) b[pos + i] = static_cast<std::uint8_t>(v >> (8 * i));
  };
  const std::span<const std::uint8_t> s(b);
  put(at + 16, crc32c(s.subspan(at + kFrameHeaderBytes, len)));
  put(at + 20, crc32c(s.subspan(at, 20)));
  return b;
}

std::vector<Event> fake_events(std::size_t n, Seq ingress, Seq first) {
  std::vector<Event> v(n);
  for (std::size_t i = 0; i < n; ++i) {
    v[i].event_seq = first + i;
    v[i].ingress_seq = ingress;
    v[i].type = EventType::OrderFilled;
    v[i].side = Side::Buy;
    v[i].order_id = i + 1;
  }
  return v;
}

}  // namespace

TEST_CASE("journal: a run recorded by any engine replays identically on every engine") {
  std::uint64_t events = 0;
  for (std::uint64_t seed = 1; seed <= 6; ++seed)
    for (const IdempotencyMode mode : {IdempotencyMode::Exact, IdempotencyMode::Sequenced}) {
      RunSpec s;
      s.seed = seed;
      s.mode = mode;
      s.capacity = seed % 2 == 0 ? 6 : 64;
      if (seed % 3 == 0) s.dedup_capacity = 700;  // the table fills up during the run
      const Recorded rec = seed % 4 == 0   ? record_run<Ref>(s)
                           : seed % 4 == 1 ? record_run<book::PoolSparseBook>(s)
                           : seed % 4 == 2 ? record_run<book::PoolDenseBook>(s)
                                           : record_run<book::PoolHashedBook>(s);
      replay_with<Ref>("ref", rec);
      replay_with<book::PoolSparseBook>("pool_sparse", rec);
      replay_with<book::PoolDenseBook>("pool_dense", rec);
      replay_with<book::PoolHashedBook>("pool_hashed", rec);
      for (const Transaction& t : rec.txns) events += t.events.size();
    }
  std::printf("  replay: %llu recorded events reproduced by each of 4 engines\n",
              static_cast<unsigned long long>(events));
}

TEST_CASE("journal: replay names the first event that differs") {
  RunSpec s;
  s.commands = 300;
  const Recorded rec = record_run<Ref>(s);
  std::size_t victim = 200;  // any command from here on that traded
  while (rec.txns[victim].events.size() < 3) ++victim;
  JournalEncoder enc(rec.meta);
  Bytes b;
  enc.begin_chunk(b);
  for (std::size_t i = 0; i < rec.txns.size(); ++i) {
    std::vector<Event> ev = rec.txns[i].events;
    if (i == victim) ev[1].qty += 1;
    REQUIRE(enc.append(rec.txns[i].command, rec.txns[i].ingress_seq, ev, b));
  }
  ChunkReader r(b);
  REQUIRE(r.open() == ReadStatus::Ok);
  Exchange<Ref> ex(r.meta().config);
  REQUIRE(register_instruments(r.meta(), ex) == SpecError::None);
  const ReplayReport rep = replay_verify(r, ex);
  REQUIRE(rep.divergence.has_value());
  CHECK(!rep.ok());
  CHECK_EQ(rep.commands, victim);
  CHECK_EQ(rep.divergence->ingress_seq, victim + 1);
  CHECK_EQ(rep.divergence->event_seq, rec.txns[victim].events[1].event_seq);
  CHECK(rep.divergence->recorded && rep.divergence->replayed);
}

TEST_CASE("journal: every single-bit flip is reported at the transaction it hits") {
  RunSpec s;
  s.commands = 12;
  const Recorded rec = record_run<Ref>(s, 5);
  for (std::size_t at = 0; at < rec.bytes.size(); ++at)
    for (int bit = 0; bit < 8; ++bit) {
      Bytes b = rec.bytes;
      b[at] = static_cast<std::uint8_t>(b[at] ^ (1u << bit));
      const Scan got = scan(b);
      std::size_t before = 0;  // transactions that end at or before the damage
      while (before < rec.txn_starts.size() &&
             at >= (before + 1 < rec.txn_starts.size() ? rec.txn_starts[before + 1] : rec.bytes.size()))
        ++before;
      const bool in_config = at < rec.body_start;
      const bool ok = got.status == ReadStatus::Damaged && got.opened == !in_config && got.good_end <= at &&
                      (in_config || got.txns == before || got.txns == before + 1);  // +1: a mark or CLOSE after it
      if (!ok) {
        FAIL("byte " + std::to_string(at) + " bit " + std::to_string(bit) + ": " + std::string(to_string(got.status)) +
             ", " + std::to_string(got.txns) + " transactions read, " + std::to_string(before) + " intact");
        return;
      }
    }
}

TEST_CASE("journal: every truncation yields exactly the complete transactions") {
  RunSpec s;
  s.commands = 12;
  const Recorded rec = record_run<Ref>(s, 5);
  for (std::size_t n = 0; n < rec.bytes.size(); ++n) {
    const Scan got = scan(std::span(rec.bytes).first(n));
    if (n < rec.body_start) {
      CHECK(!got.opened && got.status == ReadStatus::CutOff);
      continue;
    }
    // A transaction is complete at n if it re-encodes to bytes that end by n.
    std::size_t complete = 0;
    for (std::size_t i = 0; i < rec.txns.size(); ++i)
      complete += rec.txn_starts[i] + JournalEncoder::txn_bytes(rec.txns[i].events.size()) <= n;
    const bool clean = got.good_end == n;
    if (got.txns != complete || got.good_end > n || got.status != (clean ? ReadStatus::End : ReadStatus::CutOff)) {
      FAIL("cut at " + std::to_string(n) + ": " + std::string(to_string(got.status)) + ", " +
           std::to_string(got.txns) + " of " + std::to_string(complete));
      return;
    }
  }
}

TEST_CASE("journal: marks and CLOSE prove exactly what they cover") {
  RunSpec s;
  s.commands = 12;
  const Recorded open = record_run<Ref>(s, 5, false);
  const Scan a = scan(open.bytes);
  CHECK(a.status == ReadStatus::End);
  // The last mark sits just before transaction 10; what follows is unproven.
  CHECK_EQ(a.proven_end, open.txn_starts[10] - kFrameHeaderBytes - 24);
  const Recorded closed = record_run<Ref>(s, 5, true);
  const Scan b = scan(closed.bytes);
  CHECK(b.status == ReadStatus::End);
  CHECK_EQ(b.proven_end, closed.bytes.size());
  Bytes extra = closed.bytes;
  CHECK(append_frame(extra, RecordType::Close, 0, 1 + 3 + 12 + 2 + 1, Bytes(16)));
  CHECK(scan(extra).status == ReadStatus::Invalid);
}

TEST_CASE("journal: well-checksummed nonsense is Invalid, never a cut or damage") {
  RunSpec s;
  s.commands = 4;
  const Recorded rec = record_run<Ref>(s);
  const std::size_t t1 = rec.txn_starts[1];
  const auto status = [&](std::size_t at, std::size_t off, std::vector<std::uint8_t> v) {
    return scan(forge(rec.bytes, at, off, std::move(v))).status;
  };
  CHECK(scan(forge(rec.bytes, t1, 0, {2})).status == ReadStatus::End);  // control: the byte already there
  CHECK(status(t1, 0, {3}) == ReadStatus::Invalid);                     // ingress gap
  CHECK(status(t1, 0, {1}) == ReadStatus::Invalid);                     // ingress repeat
  CHECK(status(t1, 8, {99}) == ReadStatus::Invalid);                    // event sequence
  CHECK(status(t1, 16, {0}) == ReadStatus::Invalid);                    // no events
  CHECK(status(t1, 16, {200}) == ReadStatus::Invalid);                  // count disagrees with length
  CHECK(status(t1, 20, {1}) == ReadStatus::Invalid);                    // first part numbered 1
  CHECK(status(t1, 24 + 53 + 40, {0}) == ReadStatus::Invalid);          // event type 0
  CHECK(status(kFileHeaderBytes, 0, {2}) == ReadStatus::Unsupported);   // newer contract
  CHECK(status(kFileHeaderBytes, 8, {0}) == ReadStatus::Invalid);       // no durability mode
  CHECK(status(kFileHeaderBytes, 10, {1}) == ReadStatus::Invalid);      // reserved
  CHECK(status(kFileHeaderBytes, 12, {3}) == ReadStatus::Invalid);      // claims one instrument too many
  // A huge instrument count must fail on the missing records, not allocate.
  CHECK(status(kFileHeaderBytes, 12, {0xFF, 0xFF, 0xFF, 0xFF}) == ReadStatus::Invalid);
}

TEST_CASE("journal: a missing command is noticed even when everything after it agrees") {
  // Forging one field, as above, also breaks the events' own copy of the
  // number. Here command 2 is absent and command 3 is consistent in itself.
  JournalEncoder enc(testing::meta_for(RunSpec{}));
  Bytes b;
  enc.begin_chunk(b);
  const Command c = Command::cancel(1, 2, 3, 4);
  REQUIRE(enc.append(c, 1, fake_events(1, 1, 1), b));
  ChunkReader r(b);
  REQUIRE(r.open() == ReadStatus::Ok);
  Transaction t;
  REQUIRE(r.next(t) == ReadStatus::Ok);
  for (const Seq next : {Seq{2}, Seq{3}}) {
    Bytes x = b;
    JournalEncoder later(testing::meta_for(RunSpec{}));
    later.resume({1, b.size(), r.next_record_seq(), next, 2, 0});
    REQUIRE(later.append(c, next, fake_events(1, next, 2), x));
    const Scan s = scan(x);
    CHECK(s.status == (next == 2 ? ReadStatus::End : ReadStatus::Invalid));
    CHECK_EQ(s.txns, next == 2 ? 2u : 1u);
  }
}

TEST_CASE("journal: file header versions and kinds") {
  const FileHeader h{FileKind::Journal, {1, 2, 3}, 4, 5, 6, 7, 8};
  Bytes b;
  encode_file_header(h, b);
  CHECK_EQ(b.size(), kFileHeaderBytes);
  FileHeader back;
  REQUIRE(decode_file_header(b, back) == ReadStatus::Ok);
  CHECK(back == h);
  const auto with = [&](std::size_t at, std::uint8_t v) {
    Bytes x = b;
    x[at] = v;
    const std::uint32_t crc = crc32c(std::span<const std::uint8_t>(x).first(60));
    for (std::size_t i = 0; i < 4; ++i) x[60 + i] = static_cast<std::uint8_t>(crc >> (8 * i));
    FileHeader out;
    return decode_file_header(x, out);
  };
  CHECK(with(8, 2) == ReadStatus::Unsupported);   // format version
  CHECK(with(12, 1) == ReadStatus::Unsupported);  // unknown required feature
  CHECK(with(10, 65) == ReadStatus::Invalid);     // header length
  CHECK(with(0, 'X') == ReadStatus::Invalid);     // magic
}

TEST_CASE("journal: transactions larger than one record split and rejoin") {
  RunSpec s;
  const JournalMeta meta = testing::meta_for(s);
  const std::size_t first = 9278, later = 9279;  // events per full record, from the format table
  for (const std::size_t n : {std::size_t{1}, first, first + 1, first + later, first + later + 1}) {
    JournalEncoder enc(meta);
    Bytes b;
    enc.begin_chunk(b);
    const std::size_t start = b.size();
    const std::vector<Event> ev = fake_events(n, 1, 1);
    REQUIRE(enc.append(Command::cancel(1, 2, 3, 4), 1, ev, b));
    CHECK_EQ(b.size() - start, JournalEncoder::txn_bytes(n));
    ChunkReader r(b);
    REQUIRE(r.open() == ReadStatus::Ok);
    Transaction t;
    REQUIRE(r.next(t) == ReadStatus::Ok);
    CHECK(t.events == ev);
    CHECK(r.next(t) == ReadStatus::End);
    // Cut between parts: complete records, incomplete transaction.
    if (n > first) {
      const Scan cut = scan(std::span(b).first(start + kFrameHeaderBytes + 24 + 53 + first * 113));
      CHECK(cut.status == ReadStatus::CutOff);
      CHECK_EQ(cut.txns, 0u);
      CHECK_EQ(cut.good_end, start);
    }
  }
}

TEST_CASE("journal: the encoder refuses events that are not the next ones") {
  JournalEncoder enc(testing::meta_for(RunSpec{}));
  Bytes b;
  enc.begin_chunk(b);
  const std::size_t before = b.size();
  const Command c = Command::cancel(1, 2, 3, 4);
  CHECK(!enc.append(c, 2, fake_events(1, 2, 1), b));  // ingress gap
  CHECK(!enc.append(c, 1, fake_events(1, 1, 2), b));  // event gap
  CHECK(!enc.append(c, 1, fake_events(1, 9, 1), b));  // events of another command
  CHECK(!enc.append(c, 1, {}, b));
  CHECK_EQ(b.size(), before);
  CHECK(enc.append(c, 1, fake_events(2, 1, 1), b));
  CHECK_EQ(enc.next_event(), 3u);
}

TEST_CASE("journal: unusable metadata is refused before a file could exist") {
  const JournalMeta good = testing::meta_for(RunSpec{});
  CHECK(meta_problem(good) == nullptr);
  const auto refused = [&](auto change) {
    JournalMeta m = good;
    change(m);
    return meta_problem(m) != nullptr;
  };
  CHECK(refused([](JournalMeta& m) { m.durability = DurabilityMode{}; }));
  CHECK(refused([](JournalMeta& m) { m.config.first_order_id = 0; }));
  CHECK(refused([](JournalMeta& m) { m.engine.assign(256, 'x'); }));
  CHECK(refused([](JournalMeta& m) { m.instruments[0].symbol.assign(256, 'x'); }));
  CHECK(refused([](JournalMeta& m) { std::swap(m.instruments[0], m.instruments[1]); }));
  CHECK(refused([](JournalMeta& m) { m.instruments[1].id = 1; }));
  CHECK(refused([](JournalMeta& m) { m.instruments[0].max_price = 0; }));
  CHECK(refused([](JournalMeta& m) { m.instruments[0].max_resting_orders = 5'000'000; }));
}
