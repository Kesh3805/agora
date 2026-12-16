#pragma once
// A file of packets, version 1: our own container, so that a feed can be kept
// and replayed. Little-endian; it adds nothing to the packets themselves.
//
//   "AGORACAP" | u16 container version | u16 payload format | u32 0
//   then per packet: u32 length, packet

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace agora::feed {

inline constexpr std::uint16_t kCaptureVersion = 1;
inline constexpr std::uint16_t kPayloadAgoraMd1 = 1;  // MoldUDP64 1.00 carrying AGORA-MD version 1
inline constexpr std::size_t kCaptureHeaderBytes = 16;

void begin_capture(std::vector<std::uint8_t>& out);
void append_packet(std::span<const std::uint8_t> packet, std::vector<std::uint8_t>& out);

enum class CaptureStatus : std::uint8_t {
  Ok,
  End,
  CutOff,     // the file stops inside its header or a packet
  BadHeader,  // not a capture, or a version or payload this build does not know
};
std::string_view to_string(CaptureStatus s) noexcept;

class CaptureReader {
 public:
  explicit CaptureReader(std::span<const std::uint8_t> file) noexcept : file_(file) {}
  [[nodiscard]] CaptureStatus open() noexcept;  // once, first
  [[nodiscard]] CaptureStatus next(std::span<const std::uint8_t>& packet) noexcept;

 private:
  std::span<const std::uint8_t> file_;
  std::size_t pos_ = 0;
};

}  // namespace agora::feed
