#pragma once
// Nasdaq TotalView-ITCH 5.0, a documented subset: what each message type gets
// is in docs/design/itch50-support.md. Revision and hash: ADR-0011. This is
// outbound market data; it cannot carry an order to anyone.

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include "agora/feed/decoder.hpp"

namespace agora::feed {

using ItchSymbol = std::array<char, 8>;  // padded on the right with spaces
using ItchMpid = std::array<char, 4>;

// Prices have 4 implied decimals. The document's maximum: 200,000.0000.
inline constexpr std::uint32_t kItchMaxPrice = 2'000'000'000;
inline constexpr std::uint64_t kItchNsPerDay = 86'400'000'000'000;

// One message as sent. Fields its type does not carry are zero.
struct ItchMessage {
  char type = 0;
  std::uint16_t locate = 0;    // today's number for the symbol
  std::uint16_t tracking = 0;  // internal to Nasdaq
  std::uint64_t time = 0;      // ns since midnight
  ItchSymbol stock{};          // R H h A F P Q
  std::uint64_t order = 0;     // A F E C X D U; P: zero since 2010
  std::uint64_t new_order = 0; // U
  char side = 0;               // A F P: 'B' or 'S'; P: always 'B' since 2014
  std::uint64_t shares = 0;    // A F E C X U P Q
  std::uint32_t price = 0;     // A F U P Q; C: of the execution
  std::uint64_t match = 0;     // E C P Q B
  ItchMpid mpid{};             // F
  char printable = 0;          // C: 'Y' or 'N'
  char code = 0;               // S: event, H: trading state, h: action, Q: cross type
  char market = 0;             // h: 'Q', 'B' or 'X'
  bool operator==(const ItchMessage&) const = default;
};

// The exact length of a message type; 0 if the document has no such type.
std::size_t itch_length(char type) noexcept;
// Whether the fields after the common header are checked and returned.
bool itch_fully_decoded(char type) noexcept;

// Reads one message. For a type that is not fully decoded only the length and
// the common header are checked. On an error `out` is untouched.
[[nodiscard]] DecodeResult parse_itch(std::span<const std::uint8_t> bytes, ItchMessage& out) noexcept;

// Turns messages into book changes and keeps the day's symbol directory. Feed
// it one day from its first message on, each message once and in order.
class ItchDecoder final : public Decoder {
 public:
  DecodeResult decode(std::span<const std::uint8_t> bytes, MdEvent& out) override;
  // The directory and the halt states come only from the feed, and no image
  // carries them. Recovery is by the missing messages themselves.
  bool can_restart() const noexcept override { return false; }

  // Without padding. Empty for a number the directory has not assigned.
  std::string symbol(std::uint16_t locate) const;
  // The number, or 0.
  std::uint16_t locate(std::string_view symbol) const;

 private:
  struct Stock {
    ItchSymbol symbol{};
    bool trading = false;      // H; a stock absent from the opening spin counts as halted
    bool operational = false;  // h: halted on Nasdaq only
  };
  std::map<std::uint16_t, Stock> stocks_;
  std::map<ItchSymbol, std::uint16_t> locates_;
  bool ended_ = false;
};

}  // namespace agora::feed
