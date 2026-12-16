#pragma once
// MoldUDP64 version 1.00 framing (document dated 2009-07-07; hash in ADR-0011),
// from and to memory. No sockets, and no retransmission requests.
//
//   0 session, 10 bytes | 10 u64 sequence number of the first message
//   18 u16 message count | then per message: u16 length, data
//
// Numbers are big-endian. Later messages in a packet are numbered implicitly.
// Count 0 is a heartbeat and 0xFFFF ends the session; both carry the NEXT
// sequence number, so that loss at the very end is noticed too.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace agora::feed {

inline constexpr std::size_t kMoldHeaderBytes = 20;
inline constexpr std::uint16_t kMoldEndOfSession = 0xFFFF;

using MoldSession = std::array<char, 10>;

struct MoldPacket {
  MoldSession session{};
  std::uint64_t first_seq = 0;
  std::uint16_t count = 0;
  std::span<const std::uint8_t> blocks;  // view into the packet

  bool end_of_session() const noexcept { return count == kMoldEndOfSession; }
  std::uint64_t messages() const noexcept { return end_of_session() ? 0 : count; }
};

enum class MoldStatus : std::uint8_t {
  Ok,
  ShortHeader,    // fewer than 20 bytes
  ShortBlock,     // a message runs past the end, or there are fewer than announced
  TrailingBytes,  // bytes after the last message; the document is silent, we refuse
  SeqOverflow,    // the sequence number would wrap
};
std::string_view to_string(MoldStatus s) noexcept;

// Checks the whole packet, so that next_message() cannot fail afterwards.
// On any status but Ok, `out` is untouched.
[[nodiscard]] MoldStatus parse(std::span<const std::uint8_t> packet, MoldPacket& out) noexcept;

// Takes the next message off a parsed packet's `blocks`. False at the end.
[[nodiscard]] bool next_message(std::span<const std::uint8_t>& blocks, std::span<const std::uint8_t>& message) noexcept;

class MoldWriter {
 public:
  // `max_packet` bytes per packet, header included.
  MoldWriter(MoldSession session, std::uint64_t first_seq, std::size_t max_packet);

  // Adds a message to the current packet. False, with nothing changed, if it
  // does not fit: take() the packet first. One that never fits throws.
  [[nodiscard]] bool add(std::span<const std::uint8_t> message);
  // The finished packet, or a heartbeat if no message was added.
  std::vector<std::uint8_t> take();
  std::vector<std::uint8_t> end_of_session() const;  // after take()

  std::uint64_t next_seq() const noexcept { return first_seq_ + count_; }

 private:
  std::vector<std::uint8_t> header(std::uint16_t count) const;

  MoldSession session_;
  std::uint64_t first_seq_;
  std::size_t max_packet_;
  std::uint16_t count_ = 0;
  std::vector<std::uint8_t> blocks_;
};

}  // namespace agora::feed
