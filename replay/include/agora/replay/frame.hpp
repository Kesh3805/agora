#pragma once
// Record framing shared by journal and snapshot files, format version 1
// (docs/design/m3-journal-replay-draft.md, section 2).
//
//   0 u32 body_len | 4 u8 type | 5 u8 flags | 6 u16 reserved = 0
//   8 u64 record_seq | 16 u32 body_crc | 20 u32 header_crc (of bytes 0-19)
//   24 body
//
// The header has its own checksum so that a damaged length cannot pass for a
// record cut off by a crash: recovery may discard the second, never the first.

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace agora::replay {

inline constexpr std::size_t kFrameHeaderBytes = 24;
inline constexpr std::uint32_t kMaxBodyBytes = 1u << 20;

enum class RecordType : std::uint8_t {
  Config = 1,
  Instrument = 2,
  Txn = 3,
  DurableMark = 4,
  Close = 5,
  SnapRows = 16,
  SnapManifest = 17,
};
bool is_valid(RecordType t) noexcept;

inline constexpr std::uint8_t kFlagLast = 1;  // Txn only: final part of its transaction

enum class FrameStatus : std::uint8_t {
  Ok,
  End,          // no bytes left: a clean end
  ShortHeader,  // fewer than 24 bytes left
  ShortBody,    // valid header, body runs past the end
  BadHeader,    // header checksum mismatch; nothing in the header can be trusted
  BadBody,      // body checksum mismatch
  BadSequence,  // valid header, but not the expected record_seq
  BadField,     // valid header with a length, type, flag or reserved value we never write
};
std::string_view to_string(FrameStatus s) noexcept;

struct Frame {
  RecordType type{};
  std::uint8_t flags = 0;
  std::uint64_t record_seq = 0;
  std::span<const std::uint8_t> body;  // view into the bytes given to the reader
};

// Appends one record. False, with `out` unchanged, if the type or flags are
// invalid or the body exceeds kMaxBodyBytes.
[[nodiscard]] bool append_frame(std::vector<std::uint8_t>& out, RecordType type, std::uint8_t flags,
                                std::uint64_t record_seq, std::span<const std::uint8_t> body);

// Reads consecutive records. After any status but Ok the reader stays where
// it is, so position() is the offset of the record that could not be read.
class FrameReader {
 public:
  FrameReader(std::span<const std::uint8_t> bytes, std::uint64_t first_record_seq) noexcept
      : bytes_(bytes), expected_seq_(first_record_seq) {}

  [[nodiscard]] FrameStatus next(Frame& out) noexcept;
  std::size_t position() const noexcept { return pos_; }

 private:
  std::span<const std::uint8_t> bytes_;
  std::size_t pos_ = 0;
  std::uint64_t expected_seq_;
};

}  // namespace agora::replay
