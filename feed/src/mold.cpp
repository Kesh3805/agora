#include "agora/feed/mold.hpp"

#include <limits>
#include <stdexcept>

namespace agora::feed {

namespace {

std::uint64_t big_endian(std::span<const std::uint8_t> b) noexcept {
  std::uint64_t v = 0;
  for (const std::uint8_t x : b) v = (v << 8) | x;
  return v;
}
void put(std::vector<std::uint8_t>& out, std::uint64_t v, int bytes) {
  for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}

}  // namespace

std::string_view to_string(MoldStatus s) noexcept {
  switch (s) {
    case MoldStatus::Ok: return "Ok";
    case MoldStatus::ShortHeader: return "ShortHeader";
    case MoldStatus::ShortBlock: return "ShortBlock";
    case MoldStatus::TrailingBytes: return "TrailingBytes";
    case MoldStatus::SeqOverflow: return "SeqOverflow";
  }
  return "?";
}

bool next_message(std::span<const std::uint8_t>& blocks, std::span<const std::uint8_t>& message) noexcept {
  if (blocks.size() < 2) return false;
  const auto len = static_cast<std::size_t>(big_endian(blocks.first(2)));
  if (blocks.size() - 2 < len) return false;
  message = blocks.subspan(2, len);
  blocks = blocks.subspan(2 + len);
  return true;
}

MoldStatus parse(std::span<const std::uint8_t> packet, MoldPacket& out) noexcept {
  if (packet.size() < kMoldHeaderBytes) return MoldStatus::ShortHeader;
  MoldPacket p;
  for (std::size_t i = 0; i < p.session.size(); ++i) p.session[i] = static_cast<char>(packet[i]);
  p.first_seq = big_endian(packet.subspan(10, 8));
  p.count = static_cast<std::uint16_t>(big_endian(packet.subspan(18, 2)));
  p.blocks = packet.subspan(kMoldHeaderBytes);
  if (p.first_seq > std::numeric_limits<std::uint64_t>::max() - p.messages()) return MoldStatus::SeqOverflow;
  auto rest = p.blocks;
  std::span<const std::uint8_t> message;
  for (std::uint64_t i = 0; i < p.messages(); ++i)
    if (!next_message(rest, message)) return MoldStatus::ShortBlock;
  if (!rest.empty()) return MoldStatus::TrailingBytes;
  out = p;
  return MoldStatus::Ok;
}

MoldWriter::MoldWriter(MoldSession session, std::uint64_t first_seq, std::size_t max_packet)
    : session_(session), first_seq_(first_seq), max_packet_(max_packet) {
  if (max_packet < kMoldHeaderBytes + 2) throw std::invalid_argument("MoldWriter: packet size too small");
}

bool MoldWriter::add(std::span<const std::uint8_t> message) {
  if (message.size() > 0xFFFF || kMoldHeaderBytes + 2 + message.size() > max_packet_)
    throw std::invalid_argument("MoldWriter: message larger than a packet");
  if (count_ == kMoldEndOfSession - 1 || kMoldHeaderBytes + blocks_.size() + 2 + message.size() > max_packet_)
    return false;
  put(blocks_, message.size(), 2);
  blocks_.insert(blocks_.end(), message.begin(), message.end());
  ++count_;
  return true;
}

std::vector<std::uint8_t> MoldWriter::header(std::uint16_t count) const {
  std::vector<std::uint8_t> p;
  for (const char c : session_) p.push_back(static_cast<std::uint8_t>(c));
  put(p, first_seq_, 8);
  put(p, count, 2);
  return p;
}

std::vector<std::uint8_t> MoldWriter::take() {
  std::vector<std::uint8_t> p = header(count_);
  p.insert(p.end(), blocks_.begin(), blocks_.end());
  first_seq_ += count_;
  count_ = 0;
  blocks_.clear();
  return p;
}

std::vector<std::uint8_t> MoldWriter::end_of_session() const {
  if (count_ != 0) throw std::logic_error("MoldWriter: messages not taken yet");
  return header(kMoldEndOfSession);
}

}  // namespace agora::feed
