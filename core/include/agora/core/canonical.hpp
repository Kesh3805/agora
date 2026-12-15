#pragma once
// Canonical byte encoding and hashing for commands, events and snapshots.
//
// Encoding is explicit little-endian, field by field, prefixed with a format
// version, so the bytes never depend on host endianness, struct padding or
// pointer values (PRD §4). The hash (FNV-1a 64) is a fast *equality hint*
// only: on mismatch, or for strong claims, compare full state and locate the
// first divergent event — a 64-bit hash cannot prove equality.

#include <cstdint>
#include <span>
#include <vector>

#include "agora/core/command.hpp"
#include "agora/core/event.hpp"
#include "agora/core/snapshot.hpp"

namespace agora::canonical {

inline constexpr std::uint16_t kCommandEncodingVersion = 1;
inline constexpr std::uint16_t kEventEncodingVersion = 1;
inline constexpr std::uint16_t kSnapshotEncodingVersion = 1;
inline constexpr std::size_t kCommandBytes = 53;  // encoded size, version 1
inline constexpr std::size_t kEventBytes = 113;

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

// Reads what ByteWriter wrote, from untrusted bytes. A read past the end
// returns false, leaves its output untouched and consumes nothing.
class ByteReader {
 public:
  explicit ByteReader(std::span<const std::uint8_t> bytes) noexcept : bytes_(bytes) {}

  [[nodiscard]] bool u8(std::uint8_t& v) noexcept { return get(v); }
  [[nodiscard]] bool u16(std::uint16_t& v) noexcept { return get(v); }
  [[nodiscard]] bool u32(std::uint32_t& v) noexcept { return get(v); }
  [[nodiscard]] bool u64(std::uint64_t& v) noexcept { return get(v); }
  [[nodiscard]] bool i64(std::int64_t& v) noexcept {
    std::uint64_t u = 0;
    if (!get(u)) return false;
    v = static_cast<std::int64_t>(u);
    return true;
  }
  std::size_t remaining() const noexcept { return bytes_.size() - pos_; }
  std::size_t position() const noexcept { return pos_; }

 private:
  template <class T>
  bool get(T& v) noexcept {
    if (remaining() < sizeof(T)) return false;
    std::uint64_t x = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) x |= static_cast<std::uint64_t>(bytes_[pos_ + i]) << (8 * i);
    pos_ += sizeof(T);
    v = static_cast<T>(x);
    return true;
  }
  std::span<const std::uint8_t> bytes_;
  std::size_t pos_ = 0;
};

void encode(const Command& c, ByteWriter& w);
void encode(const Event& e, ByteWriter& w);
void encode(const BookSnapshot& s, ByteWriter& w);

// Both decoders return false, leaving the output untouched, if bytes run out.
// Commands decode RAW: invalid enum bytes are kept, because the venue answers
// a malformed command with a specific reject and remembers it for retries.
// Normalizing here would make a replay differ from the original run.
[[nodiscard]] bool decode(ByteReader& r, Command& c);
// Events decode STRICTLY (only the venue writes them): false too if the type,
// or the side, tif or reason for that type, is not one the venue can emit.
[[nodiscard]] bool decode(ByteReader& r, Event& e);

std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes, std::uint64_t seed = 0xcbf29ce484222325ull) noexcept;

// Hash of a whole event stream (version-prefixed).
std::uint64_t hash_events(std::span<const Event> events);
std::uint64_t hash_snapshot(const BookSnapshot& s);

// Index of the first differing event, or -1 if the streams are identical.
std::int64_t first_divergence(std::span<const Event> a, std::span<const Event> b) noexcept;

}  // namespace agora::canonical
