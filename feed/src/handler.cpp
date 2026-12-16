#include "agora/feed/handler.hpp"

#include <algorithm>
#include <iterator>

namespace agora::feed {

// Below this many orders the books fit in a 1 MB cache, and prefetching only costs.
static constexpr std::size_t kPrefetchFrom = 16'384;

std::string_view to_string(FeedState s) noexcept {
  switch (s) {
    case FeedState::Live: return "Live";
    case FeedState::Gapped: return "Gapped";
    case FeedState::Invalid: return "Invalid";
    case FeedState::Ended: return "Ended";
  }
  return "?";
}

FeedState FeedHandler::invalid(std::string why) {
  why_ = std::move(why);
  return state_ = FeedState::Invalid;
}

FeedState FeedHandler::on_packet(std::span<const std::uint8_t> packet) {
  ++counts_.packets;
  MoldPacket p;
  if (parse(packet, p) != MoldStatus::Ok) {
    ++counts_.malformed_packets;
    return state_;
  }
  if (p.session != session_) {
    ++counts_.other_session;
    return state_;
  }
  const std::uint64_t after = p.first_seq + p.messages();  // the message that follows this packet
  const bool past_end = end_seen_ && after > highest_ + 1;
  if (after > 0) highest_ = std::max(highest_, after - 1);
  end_seen_ = end_seen_ || p.end_of_session();
  if (state_ == FeedState::Invalid) return state_;
  if (past_end) return invalid("messages after the end of the session");

  if (p.first_seq > next_) {
    if (state_ != FeedState::Gapped) ++counts_.gaps;
    return state_ = FeedState::Gapped;
  }
  auto blocks = p.blocks;
  std::span<const std::uint8_t> message;
  std::uint64_t seq = p.first_seq;
  for (; seq < after && seq < next_ && next_message(blocks, message); ++seq) ++counts_.repeated;
  // A few messages are decoded ahead of the books, so that large books can be
  // fetched from memory meanwhile. Applied and judged one by one, in order.
  MdEvent events[Reconstructor::kMostAhead];
  DecodeResult results[Reconstructor::kMostAhead];
  while (seq < after) {
    const bool large = books_.order_count() >= kPrefetchFrom;
    const std::size_t most = large ? std::size(events) : 1;
    const auto good = [](const DecodeResult& d) { return d.status == MdDecode::Ok || d.status == MdDecode::NoEffect; };
    std::size_t n = 0;
    while (n < most && next_message(blocks, message)) {
      events[n] = MdEvent{};
      results[n] = decoder_->decode(message, events[n]);
      if (!good(results[n++])) break;  // nothing after it will be applied
    }
    if (n == 0) break;  // cannot happen: parse() counted the messages
    if (large) books_.prefetch({events, n});
    for (std::size_t i = 0; i < n; ++i, ++seq) {
      const DecodeResult& d = results[i];
      if (!good(d))
        return invalid("message " + std::to_string(seq) + " cannot be decoded: " + std::string(to_string(d.status)) +
                       (d.offset == kNoOffset ? "" : " at offset " + std::to_string(d.offset)));
      if (d.status == MdDecode::NoEffect)
        ++counts_.no_effect;
      else if (const ApplyError a = books_.apply(events[i]); a != ApplyError::None)
        return invalid("message " + std::to_string(seq) + " contradicts the book: " + std::string(to_string(a)));
      if (std::exchange(new_range_, false)) coverage_.push_back({seq, seq});
      coverage_.back().last = seq;
      next_ = seq + 1;
      ++counts_.messages;
    }
  }
  if (highest_ >= next_) return state_ = FeedState::Gapped;
  return state_ = end_seen_ ? FeedState::Ended : FeedState::Live;
}

bool FeedHandler::restart(std::uint64_t covered_seq, const std::vector<Reconstructor::InstrumentImage>& images) {
  if (!decoder_->can_restart()) return false;
  if (covered_seq + 1 < next_) return false;  // also true for the largest number, which wraps to 0
  if (books_.restore(images) != ApplyError::None) return false;
  if (covered_seq + 1 != next_) new_range_ = true;
  next_ = covered_seq + 1;
  highest_ = std::max(highest_, covered_seq);
  why_.clear();
  state_ = highest_ >= next_ ? FeedState::Gapped : end_seen_ ? FeedState::Ended : FeedState::Live;
  return true;
}

}  // namespace agora::feed
