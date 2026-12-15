#pragma once
// Checked signed 64-bit arithmetic. Each function returns false on overflow
// and leaves `out` untouched; callers must handle the failure explicitly
// (PRD §1: "Reject overflow ... no silent clamping").
//
// Written portably (CERT INT32-C pattern) rather than with compiler builtins
// so the logic is inspectable. tests/unit/test_checked.cpp cross-checks it
// against 128-bit arithmetic where the compiler provides it.

#include <cstdint>
#include <limits>

namespace agora::checked {

inline constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
inline constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();

[[nodiscard]] constexpr bool add(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept {
  if (b > 0 && a > kMax - b) return false;
  if (b < 0 && a < kMin - b) return false;
  out = a + b;
  return true;
}

[[nodiscard]] constexpr bool sub(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept {
  if (b < 0 && a > kMax + b) return false;
  if (b > 0 && a < kMin + b) return false;
  out = a - b;
  return true;
}

[[nodiscard]] constexpr bool mul(std::int64_t a, std::int64_t b, std::int64_t& out) noexcept {
  if (a > 0) {
    if (b > 0) {
      if (a > kMax / b) return false;
    } else {
      if (b < kMin / a) return false;
    }
  } else {
    if (b > 0) {
      if (a < kMin / b) return false;
    } else {
      if (a != 0 && b < kMax / a) return false;
    }
  }
  out = a * b;
  return true;
}

}  // namespace agora::checked
