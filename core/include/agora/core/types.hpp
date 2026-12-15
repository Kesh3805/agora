#pragma once
// Fundamental exact-state types. See docs/adr/0002-integer-units-and-checked-arithmetic.md.
//
// Prices are signed integer *ticks*; quantities are signed integer *lots*.
// Signed because some instruments legitimately trade at negative prices, and
// because signed arithmetic makes "remaining = accepted - executed" checks
// obvious. Every value that can reach the book is range-checked first.

#include <cstdint>
#include <string_view>

namespace agora {

using Price = std::int64_t;          // ticks
using Qty = std::int64_t;            // lots
using OrderId = std::uint64_t;       // venue order identity; never reused within a run
using ExecId = std::uint64_t;        // execution identity; unique within a run
using InstrumentId = std::uint32_t;
using SourceId = std::uint32_t;      // submitting participant / session
using ClientCmdId = std::uint64_t;   // client-chosen idempotency key, scoped by SourceId
using Seq = std::uint64_t;           // ingress and event sequence numbers
using LogicalTimeNs = std::int64_t;  // simulation (logical) time, never wall-clock

inline constexpr OrderId kNoOrder = 0;

enum class Side : std::uint8_t { Buy = 1, Sell = 2 };
enum class OrderType : std::uint8_t { Limit = 1, Market = 2 };
enum class TimeInForce : std::uint8_t { GTC = 1, IOC = 2, FOK = 3 };
enum class SessionState : std::uint8_t { Closed = 1, Continuous = 2 };

// Enum values may arrive from untrusted bytes (codecs, fuzzers), so every
// enum has an explicit validity check instead of trusting static_cast.
constexpr bool is_valid(Side v) noexcept { return v == Side::Buy || v == Side::Sell; }
constexpr bool is_valid(OrderType v) noexcept { return v == OrderType::Limit || v == OrderType::Market; }
constexpr bool is_valid(TimeInForce v) noexcept {
  return v == TimeInForce::GTC || v == TimeInForce::IOC || v == TimeInForce::FOK;
}
constexpr bool is_valid(SessionState v) noexcept {
  return v == SessionState::Closed || v == SessionState::Continuous;
}

constexpr Side opposite(Side s) noexcept { return s == Side::Buy ? Side::Sell : Side::Buy; }

constexpr std::string_view to_string(Side v) noexcept {
  switch (v) {
    case Side::Buy: return "BUY";
    case Side::Sell: return "SELL";
  }
  return "?SIDE";
}
constexpr std::string_view to_string(OrderType v) noexcept {
  switch (v) {
    case OrderType::Limit: return "LIMIT";
    case OrderType::Market: return "MARKET";
  }
  return "?TYPE";
}
constexpr std::string_view to_string(TimeInForce v) noexcept {
  switch (v) {
    case TimeInForce::GTC: return "GTC";
    case TimeInForce::IOC: return "IOC";
    case TimeInForce::FOK: return "FOK";
  }
  return "?TIF";
}
constexpr std::string_view to_string(SessionState v) noexcept {
  switch (v) {
    case SessionState::Closed: return "Closed";
    case SessionState::Continuous: return "Continuous";
  }
  return "?SESSION";
}

}  // namespace agora
