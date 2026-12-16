#pragma once
// What the handler needs from a message format.

#include <cstddef>
#include <cstdint>
#include <span>

#include "agora/feed/market_data.hpp"

namespace agora::feed {

inline constexpr std::size_t kNoOffset = static_cast<std::size_t>(-1);

struct DecodeResult {
  MdDecode status = MdDecode::Ok;
  std::size_t offset = kNoOffset;  // of the byte or field at fault, where known
  bool operator==(const DecodeResult&) const = default;
};

class Decoder {
 public:
  virtual ~Decoder() = default;
  // Fills `out` only on Ok. NoEffect is a good message that changes no book.
  [[nodiscard]] virtual DecodeResult decode(std::span<const std::uint8_t> bytes, MdEvent& out) = 0;
  // False if the decoder holds state that an image of the books cannot restore.
  virtual bool can_restart() const noexcept = 0;
};

class AgoraMdDecoder final : public Decoder {
 public:
  DecodeResult decode(std::span<const std::uint8_t> bytes, MdEvent& out) override {
    return {feed::decode(bytes, out), kNoOffset};
  }
  bool can_restart() const noexcept override { return true; }
};

}  // namespace agora::feed
