#include "agora/feed/capture.hpp"

#include <limits>
#include <stdexcept>

#include "agora/core/canonical.hpp"

namespace agora::feed {

namespace {
constexpr std::string_view kMagic = "AGORACAP";
}

std::string_view to_string(CaptureStatus s) noexcept {
  switch (s) {
    case CaptureStatus::Ok: return "Ok";
    case CaptureStatus::End: return "End";
    case CaptureStatus::CutOff: return "CutOff";
    case CaptureStatus::BadHeader: return "BadHeader";
  }
  return "?";
}

void begin_capture(std::vector<std::uint8_t>& out) {
  canonical::ByteWriter w;
  for (const char c : kMagic) w.u8(static_cast<std::uint8_t>(c));
  w.u16(kCaptureVersion);
  w.u16(kPayloadAgoraMd1);
  w.u32(0);
  out.insert(out.end(), w.bytes().begin(), w.bytes().end());
}

void append_packet(std::span<const std::uint8_t> packet, std::vector<std::uint8_t>& out) {
  if (packet.size() > std::numeric_limits<std::uint32_t>::max()) throw std::invalid_argument("packet too large");
  canonical::ByteWriter w;
  w.u32(static_cast<std::uint32_t>(packet.size()));
  out.insert(out.end(), w.bytes().begin(), w.bytes().end());
  out.insert(out.end(), packet.begin(), packet.end());
}

CaptureStatus CaptureReader::open() noexcept {
  if (file_.size() < kCaptureHeaderBytes) return CaptureStatus::CutOff;
  for (std::size_t i = 0; i < kMagic.size(); ++i)
    if (file_[i] != static_cast<std::uint8_t>(kMagic[i])) return CaptureStatus::BadHeader;
  canonical::ByteReader r(file_.subspan(kMagic.size()));
  std::uint16_t version = 0, payload = 0;
  std::uint32_t zero = 0;
  if (!(r.u16(version) && r.u16(payload) && r.u32(zero)) || version != kCaptureVersion ||
      payload != kPayloadAgoraMd1 || zero != 0)
    return CaptureStatus::BadHeader;
  pos_ = kCaptureHeaderBytes;
  return CaptureStatus::Ok;
}

CaptureStatus CaptureReader::next(std::span<const std::uint8_t>& packet) noexcept {
  if (pos_ == file_.size()) return CaptureStatus::End;
  canonical::ByteReader r(file_.subspan(pos_));
  std::uint32_t len = 0;
  if (!r.u32(len) || r.remaining() < len) return CaptureStatus::CutOff;
  packet = file_.subspan(pos_ + 4, len);
  pos_ += 4 + std::size_t{len};
  return CaptureStatus::Ok;
}

}  // namespace agora::feed
