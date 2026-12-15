#pragma once
// CRC-32C (Castagnoli): detects accidental corruption of stored records. It
// guarantees detection of any single burst of up to 32 bits. It is not a
// defence against deliberate tampering.

#include <array>
#include <cstdint>
#include <span>

namespace agora {

namespace detail {
consteval std::array<std::uint32_t, 256> crc32c_table() {
  std::array<std::uint32_t, 256> t{};
  for (std::uint32_t i = 0; i < 256; ++i) {
    std::uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1u) != 0 ? (c >> 1) ^ 0x82F63B78u : c >> 1;
    t[i] = c;
  }
  return t;
}
inline constexpr auto kCrc32cTable = crc32c_table();
}  // namespace detail

// Pass the result for a prefix as `prior` to continue it:
// crc32c(b, crc32c(a)) == crc32c(a followed by b).
constexpr std::uint32_t crc32c(std::span<const std::uint8_t> bytes, std::uint32_t prior = 0) noexcept {
  std::uint32_t c = ~prior;
  for (const std::uint8_t b : bytes) c = (c >> 8) ^ detail::kCrc32cTable[(c ^ b) & 0xFFu];
  return ~c;
}

}  // namespace agora
