#pragma once
// Rebuilds books from market data. It does what the messages say and nothing
// else: no matching, no repair, no guess. Deliberately shares no code with the
// matching engines, so that agreement with them means something.

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "agora/core/snapshot.hpp"
#include "agora/feed/market_data.hpp"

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
  explicit Reconstructor(std::size_t max_orders) : max_orders_(max_orders) {}
  // orders_ holds iterators into books_: they survive a move, not a copy.
  Reconstructor(const Reconstructor&) = delete;
  Reconstructor& operator=(const Reconstructor&) = delete;
  Reconstructor(Reconstructor&&) = default;
  Reconstructor& operator=(Reconstructor&&) = default;

  void add_instrument(InstrumentId id, SessionState initial) { books_[id].session = initial; }

  // On an error nothing has changed. The message contradicts the book, so the
  // caller must not go on applying.
  [[nodiscard]] ApplyError apply(const MdEvent& e);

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
  std::size_t order_count() const noexcept { return orders_.size(); }

 private:
  struct Resting {
    OrderId id{};
    Qty qty{};
  };
  struct Level {
    Qty total = 0;
    std::list<Resting> queue;  // front trades first
  };
  using Levels = std::map<Price, Level>;
  struct Book {
    Levels bids, asks;
    SessionState session{};
  };
  struct Where {
    InstrumentId instrument{};
    Side side{};
    Price price{};
    std::list<Resting>::iterator at;
  };

  ApplyError add(InstrumentId instrument, OrderId id, Side side, Price price, Qty qty, bool replaces);
  void take(std::unordered_map<OrderId, Where>::iterator it, Qty qty);

  std::size_t max_orders_;
  std::map<InstrumentId, Book> books_;
  std::unordered_map<OrderId, Where> orders_;
};

}  // namespace agora::feed
