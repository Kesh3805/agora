#pragma once
// Rebuilds books from market data. It does what the messages say and nothing
// else: no matching, no repair, no guess. Deliberately shares no code with the
// matching engines, so that agreement with them means something. The layout
// (arrays, index, price ladder) is explained in ADR-0012.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "agora/core/snapshot.hpp"
#include "agora/feed/market_data.hpp"
#include "agora/feed/order_index.hpp"
#include "agora/feed/price_ladder.hpp"

namespace agora::feed {

enum class ApplyError : std::uint8_t {
  None = 0,
  UnknownInstrument,
  UnknownOrder,
  DuplicateOrder,   // an id that is already resting
  WrongInstrument,  // the order rests in another instrument
  TooMuchQty,       // executes or reduces more than is open
  TooManyOrders,    // over the configured bound
  QtyOverflow,      // a level total would not fit
  BadSnapshot,      // restore(): contradicts itself, or ids repeat
};
std::string_view to_string(ApplyError e) noexcept;

class Reconstructor {
 public:
  // Positions are 32 bits: a bound above kMostOrders is lowered to it.
  static constexpr std::size_t kMostOrders = 0x7FFF'FFFF;
  explicit Reconstructor(std::size_t max_orders) : max_orders_(std::min(max_orders, kMostOrders)) {}
  // Nobody needs a copy; an accidental one would be expensive.
  Reconstructor(const Reconstructor&) = delete;
  Reconstructor& operator=(const Reconstructor&) = delete;
  // One that was moved from may only be assigned to or destroyed.
  Reconstructor(Reconstructor&&) = default;
  Reconstructor& operator=(Reconstructor&&) = default;

  void add_instrument(InstrumentId id, SessionState initial) { books_[id].session = initial; }

  // On an error nothing has changed. The message contradicts the book, so the
  // caller must not go on applying.
  [[nodiscard]] ApplyError apply(const MdEvent& e);

  // Asks the processor to load what applying these events will need. Changes
  // nothing and believes nothing: the events may be wrong.
  static constexpr std::size_t kMostAhead = 16;
  void prefetch(std::span<const MdEvent> events) const noexcept;  // at most kMostAhead

  struct InstrumentImage {
    InstrumentId instrument{};
    SessionState session{};
    BookSnapshot book;  // sources are ignored: public data has none
  };
  // Replaces ALL state. On an error the previous state is kept.
  [[nodiscard]] ApplyError restore(const std::vector<InstrumentImage>& images);

  // Order sources are 0. Empty for an unknown instrument.
  std::optional<BookSnapshot> snapshot(InstrumentId id) const;
  std::optional<SessionState> session(InstrumentId id) const;
  std::size_t order_count() const noexcept { return index_.size(); }

 private:
  static constexpr std::uint32_t kNone = 0xFFFF'FFFF;
  struct Order {
    OrderId id{};
    Qty qty{};
    std::uint32_t prev = kNone, next = kNone;  // towards the front and the back of the queue
    std::uint32_t level = kNone;
  };
  struct Level {
    Qty total = 0;
    Price price{};
    std::uint32_t first = kNone, last = kNone;  // `first` trades first
    InstrumentId instrument{};
    Side side{};
  };
  struct Book {
    PriceLadder bids, asks;  // values are positions in levels_
    SessionState session{};
  };

  // The best price of either side is the largest key. ~ cannot overflow, minus can.
  static PriceLadder::Key key(Side side, Price price) noexcept { return side == Side::Buy ? price : ~price; }
  std::uint32_t find(OrderId id) const noexcept {
    return index_.find(id, [this](std::uint32_t at) { return orders_[at].id; });
  }
  ApplyError add(Book& book, InstrumentId instrument, OrderId id, Side side, Price price, Qty qty, bool replaces);
  void take(Book& book, std::uint32_t at, Qty qty);

  std::size_t max_orders_;
  std::map<InstrumentId, Book> books_;
  std::vector<Order> orders_;
  std::vector<Level> levels_;
  std::vector<std::uint32_t> free_orders_, free_levels_;  // positions to use again
  OrderIndex index_;
};

}  // namespace agora::feed
