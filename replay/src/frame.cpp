#include "agora/replay/frame.hpp"

#include "agora/core/canonical.hpp"
#include "agora/core/crc32c.hpp"

namespace agora::replay {

bool is_valid(RecordType t) noexcept {
  switch (t) {
    case RecordType::Config:
    case RecordType::Instrument:
    case RecordType::Txn:
    case RecordType::DurableMark:
    case RecordType::Close:
    case RecordType::SnapRows:
    case RecordType::SnapManifest: return true;
  }
  return false;
}

std::string_view to_string(FrameStatus s) noexcept {
  switch (s) {
    case FrameStatus::Ok: return "Ok";
    case FrameStatus::End: return "End";
    case FrameStatus::ShortHeader: return "ShortHeader";
    case FrameStatus::ShortBody: return "ShortBody";
    case FrameStatus::BadHeader: return "BadHeader";
    case FrameStatus::BadBody: return "BadBody";
    case FrameStatus::BadSequence: return "BadSequence";
    case FrameStatus::BadField: return "BadField";
  }
  return "?FRAME";
}

namespace {
bool flags_ok(RecordType type, std::uint8_t flags) noexcept {
  return flags == 0 || (type == RecordType::Txn && flags == kFlagLast);
}
}  // namespace

bool append_frame(std::vector<std::uint8_t>& out, RecordType type, std::uint8_t flags, std::uint64_t record_seq,
                  std::span<const std::uint8_t> body) {
  if (!is_valid(type) || !flags_ok(type, flags) || body.size() > kMaxBodyBytes) return false;
  canonical::ByteWriter h;
  h.u32(static_cast<std::uint32_t>(body.size()));
  h.u8(static_cast<std::uint8_t>(type));
  h.u8(flags);
  h.u16(0);
  h.u64(record_seq);
  h.u32(crc32c(body));
  h.u32(crc32c(h.bytes()));
  out.reserve(out.size() + kFrameHeaderBytes + body.size());
  out.insert(out.end(), h.bytes().begin(), h.bytes().end());
  out.insert(out.end(), body.begin(), body.end());
  return true;
}

FrameStatus FrameReader::next(Frame& out) noexcept {
  const auto rest = bytes_.subspan(pos_);
  if (rest.empty()) return FrameStatus::End;
  if (rest.size() < kFrameHeaderBytes) return FrameStatus::ShortHeader;

  canonical::ByteReader r(rest.first(kFrameHeaderBytes));
  std::uint32_t body_len = 0, body_crc = 0, header_crc = 0;
  std::uint8_t type = 0, flags = 0;
  std::uint16_t reserved = 0;
  std::uint64_t seq = 0;
  const bool read = r.u32(body_len) && r.u8(type) && r.u8(flags) && r.u16(reserved) && r.u64(seq) &&
                    r.u32(body_crc) && r.u32(header_crc);
  if (!read || crc32c(rest.first(kFrameHeaderBytes - 4)) != header_crc) return FrameStatus::BadHeader;

  // The header is intact from here on, so a wrong value was written that way.
  // These come before the length check: a crash cannot explain them, and they
  // must not be reported as a record that was merely cut off.
  const auto t = static_cast<RecordType>(type);
  if (!is_valid(t) || !flags_ok(t, flags) || reserved != 0 || body_len > kMaxBodyBytes) return FrameStatus::BadField;
  if (seq != expected_seq_) return FrameStatus::BadSequence;

  if (rest.size() - kFrameHeaderBytes < body_len) return FrameStatus::ShortBody;
  const auto body = rest.subspan(kFrameHeaderBytes, body_len);
  if (crc32c(body) != body_crc) return FrameStatus::BadBody;

  out = Frame{t, flags, seq, body};
  pos_ += kFrameHeaderBytes + body_len;
  ++expected_seq_;
  return FrameStatus::Ok;
}

}  // namespace agora::replay
