// CRC-32C and record framing: published check values, exhaustive single-bit
// damage, and every possible truncation.

#include <string>
#include <vector>

#include "agora/core/canonical.hpp"
#include "agora/core/crc32c.hpp"
#include "agora/core/rng.hpp"
#include "agora/replay/frame.hpp"
#include "../framework/test.hpp"

using namespace agora;
using namespace agora::replay;
using Bytes = std::vector<std::uint8_t>;

namespace {

// Five records with different types, flags and body sizes (one empty).
struct Sample {
  Bytes bytes;
  std::vector<std::size_t> starts;  // offset of each record, then the total size
};
Sample sample() {
  Sample s;
  const std::pair<RecordType, std::size_t> shape[] = {
      {RecordType::Config, 50}, {RecordType::Txn, 13}, {RecordType::Txn, 0}, {RecordType::DurableMark, 24}, {RecordType::Close, 16}};
  std::uint64_t seq = 41;
  for (const auto& [type, n] : shape) {
    Bytes body(n);
    for (std::size_t i = 0; i < n; ++i) body[i] = static_cast<std::uint8_t>(i * 37 + seq);
    s.starts.push_back(s.bytes.size());
    const std::uint8_t flags = type == RecordType::Txn && n == 0 ? kFlagLast : std::uint8_t{0};
    if (!append_frame(s.bytes, type, flags, seq++, body)) throw std::logic_error("sample frame refused");
  }
  s.starts.push_back(s.bytes.size());
  return s;
}

// Reads to the first non-Ok status; returns it and the number of good records.
std::pair<FrameStatus, std::size_t> scan(std::span<const std::uint8_t> b, std::size_t* stopped_at = nullptr) {
  FrameReader r(b, 41);
  Frame f;
  std::size_t n = 0;
  FrameStatus st = FrameStatus::Ok;
  while ((st = r.next(f)) == FrameStatus::Ok) ++n;
  if (stopped_at) *stopped_at = r.position();
  return {st, n};
}

// A frame with arbitrary header fields and VALID checksums: what a buggy
// writer, not a damaged disk, would produce.
Bytes forged(std::uint32_t len, std::uint8_t type, std::uint8_t flags, std::uint16_t reserved, std::uint64_t seq,
             const Bytes& body) {
  canonical::ByteWriter w;
  w.u32(len);
  w.u8(type);
  w.u8(flags);
  w.u16(reserved);
  w.u64(seq);
  w.u32(crc32c(body));
  w.u32(crc32c(w.bytes()));
  Bytes b = w.bytes();
  b.insert(b.end(), body.begin(), body.end());
  return b;
}

}  // namespace

TEST_CASE("crc32c: published check values") {
  const std::string digits = "123456789";
  CHECK_EQ(crc32c(Bytes(digits.begin(), digits.end())), 0xE3069283u);
  // RFC 3720, appendix B.4.
  CHECK_EQ(crc32c(Bytes(32, 0x00)), 0x8A9136AAu);
  CHECK_EQ(crc32c(Bytes(32, 0xFF)), 0x62A8AB43u);
  Bytes up(32);
  for (std::size_t i = 0; i < up.size(); ++i) up[i] = static_cast<std::uint8_t>(i);
  CHECK_EQ(crc32c(up), 0x46DD794Eu);
  CHECK_EQ(crc32c(Bytes{}), 0u);
  for (std::size_t cut = 0; cut <= up.size(); ++cut)
    CHECK_EQ(crc32c(std::span(up).subspan(cut), crc32c(std::span(up).first(cut))), 0x46DD794Eu);
}

TEST_CASE("frame: records read back as written") {
  const Sample s = sample();
  FrameReader r(s.bytes, 41);
  Frame f;
  REQUIRE(r.next(f) == FrameStatus::Ok);
  CHECK(f.type == RecordType::Config && f.flags == 0 && f.record_seq == 41 && f.body.size() == 50);
  REQUIRE(r.next(f) == FrameStatus::Ok);
  REQUIRE(r.next(f) == FrameStatus::Ok);
  CHECK(f.type == RecordType::Txn && f.flags == kFlagLast && f.body.empty());
  CHECK(scan(s.bytes) == std::pair(FrameStatus::End, std::size_t{5}));
  CHECK(scan({}) == std::pair(FrameStatus::End, std::size_t{0}));
}

TEST_CASE("frame: every single-bit flip is detected in the record it hits") {
  const Sample s = sample();
  for (std::size_t rec = 0; rec + 1 < s.starts.size(); ++rec)
    for (std::size_t at = s.starts[rec]; at < s.starts[rec + 1]; ++at)
      for (int bit = 0; bit < 8; ++bit) {
        Bytes b = s.bytes;
        b[at] = static_cast<std::uint8_t>(b[at] ^ (1u << bit));
        std::size_t stopped = 0;
        const auto [st, good] = scan(b, &stopped);
        const FrameStatus want = at - s.starts[rec] < kFrameHeaderBytes ? FrameStatus::BadHeader : FrameStatus::BadBody;
        if (st != want || good != rec || stopped != s.starts[rec]) {
          FAIL("byte " + std::to_string(at) + " bit " + std::to_string(bit) + ": " + std::string(to_string(st)) +
               " after " + std::to_string(good) + " records");
          return;
        }
      }
}

TEST_CASE("frame: every truncation keeps the whole records and reports a cut, not damage") {
  const Sample s = sample();
  for (std::size_t n = 0; n < s.bytes.size(); ++n) {
    std::size_t rec = 0;
    while (s.starts[rec + 1] <= n) ++rec;
    const std::size_t left = n - s.starts[rec];
    const FrameStatus want = left == 0                  ? FrameStatus::End
                             : left < kFrameHeaderBytes ? FrameStatus::ShortHeader
                                                        : FrameStatus::ShortBody;
    std::size_t stopped = 0;
    const auto [st, good] = scan(std::span(s.bytes).first(n), &stopped);
    if (st != want || good != rec || stopped != s.starts[rec]) {
      FAIL("cut at " + std::to_string(n) + ": " + std::string(to_string(st)));
      return;
    }
  }
}

TEST_CASE("frame: values no writer produces are refused even with valid checksums") {
  const Bytes body{1, 2, 3};
  CHECK(scan(forged(3, 3, 0, 0, 41, body)).first == FrameStatus::End);  // the control: well formed
  CHECK(scan(forged(3, 0, 0, 0, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(3, 6, 0, 0, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(3, 3, 2, 0, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(3, 1, kFlagLast, 0, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(3, 3, 0, 1, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(kMaxBodyBytes + 1, 3, 0, 0, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(0xFFFFFFFFu, 3, 0, 0, 41, body)).first == FrameStatus::BadField);
  CHECK(scan(forged(3, 3, 0, 0, 42, body)).first == FrameStatus::BadSequence);
  CHECK(scan(forged(3, 3, 0, 0, 40, body)).first == FrameStatus::BadSequence);
  // A wrong sequence number is never excused as a cut-off record.
  CHECK(scan(forged(4, 3, 0, 0, 42, body)).first == FrameStatus::BadSequence);
  CHECK(scan(Bytes(kFrameHeaderBytes, 0)).first == FrameStatus::BadHeader);  // a zero-filled tail
}

TEST_CASE("frame: the writer refuses what the reader would") {
  Bytes out{9};
  CHECK(!append_frame(out, static_cast<RecordType>(6), 0, 1, {}));
  CHECK(!append_frame(out, RecordType::Close, kFlagLast, 1, {}));
  CHECK(!append_frame(out, RecordType::Txn, 0, 1, Bytes(kMaxBodyBytes + 1)));
  CHECK_EQ(out.size(), 1u);
  Bytes big;
  CHECK(append_frame(big, RecordType::Txn, kFlagLast, 41, Bytes(kMaxBodyBytes, 7)));
  CHECK(scan(big) == std::pair(FrameStatus::End, std::size_t{1}));
}

TEST_CASE("frame: random bytes never read past the end or pass as a record") {
  Rng rng(304);
  for (int i = 0; i < 50'000; ++i) {
    Bytes b(rng.below(80));
    for (auto& x : b) x = static_cast<std::uint8_t>(rng.below(256));
    std::size_t stopped = 0;
    const auto [st, good] = scan(b, &stopped);
    if (good != 0 || stopped != 0 || (st == FrameStatus::End) != b.empty()) {
      FAIL("random input " + std::to_string(i) + " gave " + std::string(to_string(st)));
      return;
    }
  }
}
