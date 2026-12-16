#pragma once
// Builds ITCH 5.0 messages for tests and synthetic data, by the offsets in the
// document. It shares no code with the parser, so agreement means something.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "agora/feed/market_data.hpp"

namespace agora::testing {

class ItchBytes {
 public:
  ItchBytes(char type, std::size_t length, std::uint64_t locate, std::uint64_t time) : b_(length, 0) {
    text(0, 1, {&type, 1}).num(1, 2, locate).num(5, 6, time);
  }
  ItchBytes& num(std::size_t at, std::size_t width, std::uint64_t v) {
    for (std::size_t i = width; i-- > 0; v >>= 8) b_.at(at + i) = static_cast<std::uint8_t>(v & 0xFF);
    if (v != 0) throw std::out_of_range("ItchBytes: the number does not fit");
    return *this;
  }
  ItchBytes& text(std::size_t at, std::size_t width, std::string_view s) {
    if (s.size() > width) throw std::out_of_range("ItchBytes: the text does not fit");
    for (std::size_t i = 0; i < width; ++i) b_.at(at + i) = static_cast<std::uint8_t>(i < s.size() ? s[i] : ' ');
    return *this;
  }
  operator std::vector<std::uint8_t>() const { return b_; }  // NOLINT: meant to convert

 private:
  std::vector<std::uint8_t> b_;
};

inline std::string_view test_symbol(InstrumentId id) { return id == 1 ? "AGORA" : id == 2 ? "SYNTH.A" : "TEST"; }

inline std::vector<std::uint8_t> itch_system(char code, std::uint64_t time = 0) {
  return ItchBytes('S', 12, 0, time).text(11, 1, {&code, 1});
}
inline std::vector<std::uint8_t> itch_directory(InstrumentId id, std::uint64_t time = 0) {
  return ItchBytes('R', 39, id, time).text(11, 8, test_symbol(id)).text(19, 2, "QN").num(21, 4, 100)
      .text(25, 5, "NCC P").text(30, 4, "NN1N").text(38, 1, "N");
}
inline std::vector<std::uint8_t> itch_action(InstrumentId id, char state, std::uint64_t time = 0) {
  return ItchBytes('H', 25, id, time).text(11, 8, test_symbol(id)).text(19, 1, {&state, 1}).text(20, 5, "");
}

// The message a book event would have been. Prices are used as they are.
inline std::vector<std::uint8_t> itch_of(const feed::MdEvent& e) {
  using feed::MdKind;
  const auto u = [](std::int64_t v) { return static_cast<std::uint64_t>(v); };
  const auto start = [&](char type, std::size_t length) { return ItchBytes(type, length, e.instrument, u(e.time)); };
  switch (e.kind) {
    case MdKind::Add:
      return start('A', 36).num(11, 8, e.order).text(19, 1, e.side == Side::Buy ? "B" : "S").num(20, 4, u(e.qty))
          .text(24, 8, test_symbol(e.instrument)).num(32, 4, u(e.price));
    case MdKind::Execute: return start('E', 31).num(11, 8, e.order).num(19, 4, u(e.qty)).num(23, 8, e.exec);
    case MdKind::ExecuteAt:
      return start('C', 36).num(11, 8, e.order).num(19, 4, u(e.qty)).num(23, 8, e.exec)
          .text(31, 1, e.printable ? "Y" : "N").num(32, 4, u(e.price));
    case MdKind::Reduce: return start('X', 23).num(11, 8, e.order).num(19, 4, u(e.qty));
    case MdKind::Delete: return start('D', 19).num(11, 8, e.order);
    case MdKind::Replace:
      return start('U', 35).num(11, 8, e.order).num(19, 8, e.new_order).num(27, 4, u(e.qty)).num(31, 4, u(e.price));
    case MdKind::Trade:
      return start('P', 44).text(19, 1, "B").num(20, 4, u(e.qty)).text(24, 8, test_symbol(e.instrument))
          .num(32, 4, u(e.price)).num(36, 8, e.exec);
    case MdKind::Status: return itch_action(e.instrument, e.session == SessionState::Continuous ? 'T' : 'H', u(e.time));
    case MdKind::List: return itch_directory(e.instrument, u(e.time));
  }
  throw std::invalid_argument("itch_of");
}

}  // namespace agora::testing
