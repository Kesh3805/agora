#include "agora/feed/itch.hpp"

#include <algorithm>
#include <limits>

namespace agora::feed {

namespace {

// Big-endian, at a fixed offset. The caller has checked the length.
std::uint64_t be(std::span<const std::uint8_t> b, std::size_t at, std::size_t width) noexcept {
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < width; ++i) v = v << 8 | b[at + i];
  return v;
}

// Printable ASCII, left-justified and padded with spaces. Not all spaces.
template <std::size_t N>
bool alpha(std::span<const std::uint8_t> b, std::size_t at, std::array<char, N>& out) noexcept {
  bool padding = false;
  for (std::size_t i = 0; i < N; ++i) {
    const std::uint8_t c = b[at + i];
    if (c < 0x20 || c > 0x7E || (padding && c != ' ')) return false;
    padding = c == ' ';
    out[i] = static_cast<char>(c);
  }
  return out[0] != ' ';
}

constexpr DecodeResult bad(std::size_t offset) noexcept { return {MdDecode::BadField, offset}; }

}  // namespace

std::size_t itch_length(char type) noexcept {
  switch (type) {
    case 'S': return 12;  // system event
    case 'R': return 39;  // stock directory
    case 'H': return 25;  // trading action
    case 'Y': return 20;  // Reg SHO restriction
    case 'L': return 26;  // market participant position
    case 'V': return 35;  // circuit breaker levels
    case 'W': return 12;  // circuit breaker status
    case 'K': return 28;  // IPO quoting period
    case 'J': return 35;  // LULD auction collar
    case 'h': return 21;  // operational halt
    case 'A': return 36;  // add
    case 'F': return 40;  // add, with the participant's name
    case 'E': return 31;  // executed
    case 'C': return 36;  // executed at another price
    case 'X': return 23;  // partly canceled
    case 'D': return 19;  // deleted
    case 'U': return 35;  // replaced
    case 'P': return 44;  // trade with a non-displayed order
    case 'Q': return 40;  // cross
    case 'B': return 19;  // broken trade
    case 'I': return 50;  // order imbalance
    case 'N': return 20;  // retail interest (ceased 2014)
    case 'O': return 48;  // direct listing price discovery
    default: return 0;
  }
}

bool itch_fully_decoded(char type) noexcept {
  return std::string_view("SHhAFECXDUPQB").find(type) != std::string_view::npos;
}

DecodeResult parse_itch(std::span<const std::uint8_t> b, ItchMessage& out) noexcept {
  if (b.empty()) return {MdDecode::Length, 0};
  ItchMessage m;
  m.type = static_cast<char>(b[0]);
  const std::size_t length = itch_length(m.type);
  if (length == 0) return {MdDecode::UnknownKind, 0};
  if (b.size() != length) return {MdDecode::Length, std::min(b.size(), length)};

  m.locate = static_cast<std::uint16_t>(be(b, 1, 2));
  m.tracking = static_cast<std::uint16_t>(be(b, 3, 2));
  m.time = be(b, 5, 6);
  if (m.time >= kItchNsPerDay) return bad(5);

  const auto one_of = [&](std::size_t at, std::string_view allowed, char& field) {
    field = static_cast<char>(b[at]);
    return allowed.find(field) != std::string_view::npos;
  };
  const auto price = [&](std::size_t at) {
    m.price = static_cast<std::uint32_t>(be(b, at, 4));
    return m.price <= kItchMaxPrice;
  };
  switch (m.type) {
    case 'S':
      if (m.locate != 0) return bad(1);
      if (!one_of(11, "OSQMEC", m.code)) return bad(11);
      break;
    case 'R':
      if (m.locate == 0) return bad(1);  // assigned from 1
      if (!alpha(b, 11, m.stock)) return bad(11);
      break;
    case 'H':
      if (!alpha(b, 11, m.stock)) return bad(11);
      if (!one_of(19, "HPQT", m.code)) return bad(19);
      break;
    case 'h':
      if (!alpha(b, 11, m.stock)) return bad(11);
      if (!one_of(19, "QBX", m.market)) return bad(19);
      if (!one_of(20, "HT", m.code)) return bad(20);
      break;
    case 'A':
    case 'F':
    case 'P':
      m.order = be(b, 11, 8);
      if (m.type != 'P' && m.order == 0) return bad(11);
      if (!one_of(19, "BS", m.side)) return bad(19);
      m.shares = be(b, 20, 4);
      if (m.shares == 0) return bad(20);
      if (!alpha(b, 24, m.stock)) return bad(24);
      if (!price(32)) return bad(32);
      if (m.type == 'F' && !alpha(b, 36, m.mpid)) return bad(36);
      if (m.type == 'P') m.match = be(b, 36, 8);
      break;
    case 'E':
    case 'C':
    case 'X':
    case 'D':
      m.order = be(b, 11, 8);
      if (m.order == 0) return bad(11);
      if (m.type == 'D') break;
      m.shares = be(b, 19, 4);
      if (m.shares == 0) return bad(19);
      if (m.type == 'X') break;
      m.match = be(b, 23, 8);
      if (m.type == 'E') break;
      if (!one_of(31, "YN", m.printable)) return bad(31);
      if (!price(32)) return bad(32);
      break;
    case 'U':
      m.order = be(b, 11, 8);
      if (m.order == 0) return bad(11);
      m.new_order = be(b, 19, 8);
      if (m.new_order == 0) return bad(19);
      m.shares = be(b, 27, 4);
      if (m.shares == 0) return bad(27);
      if (!price(31)) return bad(31);
      break;
    case 'Q':
      m.shares = be(b, 11, 8);  // zero: no cross took place
      if (m.shares > static_cast<std::uint64_t>(std::numeric_limits<Qty>::max())) return bad(11);
      if (!alpha(b, 19, m.stock)) return bad(19);
      if (!price(27)) return bad(27);
      m.match = be(b, 31, 8);
      if (!one_of(39, "OCH", m.code)) return bad(39);
      break;
    case 'B': m.match = be(b, 11, 8); break;
    default: break;  // known, and by the document without effect on the book
  }
  out = m;
  return {};
}

DecodeResult ItchDecoder::decode(std::span<const std::uint8_t> bytes, MdEvent& out) {
  ItchMessage m;
  if (const DecodeResult r = parse_itch(bytes, m); r.status != MdDecode::Ok) return r;
  if (ended_) return bad(0);  // event C is always the last message of a day

  if (m.type == 'R') {
    // A number keeps its symbol all day, and a symbol its number.
    const auto known = stocks_.find(m.locate);
    if (known != stocks_.end() && known->second.symbol != m.stock) return bad(11);
    if (known == stocks_.end()) {
      if (locates_.contains(m.stock)) return bad(1);
      stocks_.emplace(m.locate, Stock{m.stock, false, false});
      locates_.emplace(m.stock, m.locate);
    }
  }
  const auto stock = stocks_.find(m.locate);
  if (m.stock != ItchSymbol{} && (stock == stocks_.end() || stock->second.symbol != m.stock)) return bad(1);

  MdEvent e;
  e.instrument = m.locate;
  e.time = static_cast<LogicalTimeNs>(m.time);
  e.order = m.order;
  e.qty = static_cast<Qty>(m.shares);
  e.price = m.price;
  e.exec = m.match;
  switch (m.type) {
    case 'S': ended_ = m.code == 'C'; return {MdDecode::NoEffect, kNoOffset};
    case 'R':
      e.kind = MdKind::List;
      e.session = SessionState::Closed;
      break;
    case 'H':
    case 'h':
      if (m.type == 'H') {
        stock->second.trading = m.code == 'T';
      } else {
        if (m.market != 'Q') return {MdDecode::NoEffect, kNoOffset};  // another market's books
        stock->second.operational = m.code == 'H';
      }
      e.kind = MdKind::Status;
      e.session =
          stock->second.trading && !stock->second.operational ? SessionState::Continuous : SessionState::Closed;
      break;
    case 'A':
    case 'F':
      e.kind = MdKind::Add;
      e.side = m.side == 'B' ? Side::Buy : Side::Sell;
      break;
    case 'E': e.kind = MdKind::Execute; break;
    case 'C':
      e.kind = MdKind::ExecuteAt;
      e.printable = m.printable == 'Y';
      break;
    case 'X': e.kind = MdKind::Reduce; break;
    case 'D': e.kind = MdKind::Delete; break;
    case 'U':
      e.kind = MdKind::Replace;
      e.new_order = m.new_order;
      break;
    case 'P':
      e.kind = MdKind::Trade;
      e.order = 0;
      break;
    case 'Q':
      if (m.shares == 0) return {MdDecode::NoEffect, kNoOffset};
      e.kind = MdKind::Trade;
      break;
    default: return {MdDecode::NoEffect, kNoOffset};
  }
  out = e;
  return {};
}

std::string ItchDecoder::symbol(std::uint16_t locate) const {
  const auto it = stocks_.find(locate);
  if (it == stocks_.end()) return {};
  const ItchSymbol& s = it->second.symbol;
  return std::string(s.begin(), std::find(s.begin(), s.end(), ' '));
}

std::uint16_t ItchDecoder::locate(std::string_view symbol) const {
  ItchSymbol padded;
  padded.fill(' ');
  if (symbol.size() > padded.size()) return 0;
  std::copy(symbol.begin(), symbol.end(), padded.begin());
  const auto it = locates_.find(padded);
  return it == locates_.end() ? std::uint16_t{0} : it->second;
}

}  // namespace agora::feed
