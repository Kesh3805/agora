#pragma once
// From packets to books, with an honest answer to "may I believe this book?".

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "agora/feed/decoder.hpp"
#include "agora/feed/mold.hpp"
#include "agora/feed/reconstructor.hpp"

namespace agora::feed {

enum class FeedState : std::uint8_t {
  Live,     // every message up to last_seq() was applied, and none is known to be missing
  Gapped,   // messages are missing: the book is right as of last_seq(), but not current
  Invalid,  // a message we cannot trust: believe nothing after last_seq()
  Ended,    // like Live, and the session is over
};
std::string_view to_string(FeedState s) noexcept;

struct FeedCounts {
  std::uint64_t packets = 0;
  std::uint64_t malformed_packets = 0;  // dropped whole; the gap shows with the next packet
  std::uint64_t other_session = 0;      // dropped
  std::uint64_t messages = 0;           // applied, or understood and without effect
  std::uint64_t no_effect = 0;          // of those, the latter
  std::uint64_t repeated = 0;           // already applied, skipped
  std::uint64_t gaps = 0;               // times a gap opened
};

// One channel. Out-of-order packets are not kept: after a gap, everything from
// last_seq() + 1 on must be offered again.
class FeedHandler {
 public:
  // `first_seq`: the first message expected, at least 1. The messages are
  // AGORA-MD, or what `decoder` reads; it must outlive the handler.
  FeedHandler(MoldSession session, std::uint64_t first_seq, Reconstructor books)
      : FeedHandler(session, first_seq, std::move(books), agora_md()) {}
  FeedHandler(MoldSession session, std::uint64_t first_seq, Reconstructor books, Decoder& decoder)
      : session_(session), next_(first_seq), books_(std::move(books)), decoder_(&decoder) {
    if (first_seq == 0) throw std::invalid_argument("FeedHandler: sequence numbers start at 1");
  }

  FeedState on_packet(std::span<const std::uint8_t> packet);

  // Starts again from images that include every message up to `covered_seq`.
  // Refused, changing nothing, if they are older than what is already applied
  // or contradict themselves, or if the decoder cannot start from an image.
  [[nodiscard]] bool restart(std::uint64_t covered_seq, const std::vector<Reconstructor::InstrumentImage>& images);

  FeedState state() const noexcept { return state_; }
  std::uint64_t last_seq() const noexcept { return next_ - 1; }
  std::uint64_t highest_seen() const noexcept { return highest_; }  // last message known to exist
  const std::string& why() const noexcept { return why_; }          // of Invalid
  const FeedCounts& counts() const noexcept { return counts_; }
  const Reconstructor& books() const noexcept { return books_; }

  // The message ranges that were applied, both ends included. Between two
  // ranges the books are unknown: exclude those intervals from any analysis.
  struct Range {
    std::uint64_t first = 0, last = 0;
    bool operator==(const Range&) const = default;
  };
  const std::vector<Range>& coverage() const noexcept { return coverage_; }

 private:
  static Decoder& agora_md() {
    static AgoraMdDecoder d;  // has no state
    return d;
  }
  FeedState invalid(std::string why);

  MoldSession session_;
  std::uint64_t next_;
  std::uint64_t highest_ = 0;
  bool end_seen_ = false;
  bool new_range_ = true;
  FeedState state_ = FeedState::Live;
  std::string why_;
  FeedCounts counts_;
  std::vector<Range> coverage_;
  Reconstructor books_;
  Decoder* decoder_;
};

}  // namespace agora::feed
