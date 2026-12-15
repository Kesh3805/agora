#pragma once
// Canonical byte encoding and hashing for events and snapshots.
//
// Encoding is explicit little-endian, field by field, prefixed with a format
// version, so the bytes never depend on host endianness, struct padding or
// pointer values (PRD §4). The hash (FNV-1a 64) is a fast *equality hint*
// only: on mismatch, or for strong claims, compare full state and locate the
// first divergent event — a 64-bit hash cannot prove equality.

#include <cstdint>
#include <span>
#include <vector>

#include "agora/core/event.hpp"
#include "agora/core/snapshot.hpp"

namespace agora::canonical {

inline constexpr std::uint16_t kEventEncodingVersion = 1;
inline constexpr std::uint16_t kSnapshotEncodingVersion = 1;

class ByteWriter {
 public:
  void u8(std::uint8_t v) { bytes_.push_back(v); }
  void u16(std::uint16_t v) { put(v, 2); }
  void u32(std::uint32_t v) { put(v, 4); }
  void u64(std::uint64_t v) { put(v, 8); }
  void i64(std::int64_t v) { put(static_cast<std::uint64_t>(v), 8); }
  const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }
  void clear() noexcept { bytes_.clear(); }

 private:
  void put(std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) bytes_.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
  }
  std::vector<std::uint8_t> bytes_;
};

void encode(const Event& e, ByteWriter& w);
void encode(const BookSnapshot& s, ByteWriter& w);

std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes, std::uint64_t seed = 0xcbf29ce484222325ull) noexcept;

// Hash of a whole event stream (version-prefixed).
std::uint64_t hash_events(std::span<const Event> events);
std::uint64_t hash_snapshot(const BookSnapshot& s);

// Index of the first differing event, or -1 if the streams are identical.
std::int64_t first_divergence(std::span<const Event> a, std::span<const Event> b) noexcept;

}  // namespace agora::canonical
