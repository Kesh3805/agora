// The feed's fast books against the simple ones they replaced (ADR-0012), and
// their two parts against the standard containers.

#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "agora/core/checked.hpp"
#include "agora/core/rng.hpp"
#include "agora/feed/order_index.hpp"
#include "agora/feed/price_ladder.hpp"
#include "../framework/test.hpp"
#include "../support/simple_books.hpp"

using namespace agora;
using namespace agora::feed;
using agora::testing::SimpleBooks;

namespace {

// An id whose hash product is exactly `product`: chosen collisions.
OrderId id_with_product(std::uint64_t product) {
  constexpr std::uint64_t k = 0x9E37'79B9'7F4A'7C15ull;
  std::uint64_t inverse = k;  // Newton: every step doubles the correct bits
  for (int i = 0; i < 6; ++i) inverse *= 2 - k * inverse;
  return product * inverse;
}

}  // namespace

TEST_CASE("ladder: agrees with std::map while it grows, churns and empties") {
  for (std::uint64_t seed = 1; seed <= 6; ++seed) {
    Rng rng(seed);
    PriceLadder ladder;
    std::map<PriceLadder::Key, std::uint32_t> truth;
    // From a few keys (one block) to thousands (many splits), and down to none.
    const std::uint64_t range = seed % 2 ? 300 : 20'000;
    std::uint32_t next = 0;
    const auto check = [&] {
      std::vector<std::uint32_t> got, want;
      ladder.for_each_from_best([&](std::uint32_t v) { got.push_back(v); });
      for (auto it = truth.rbegin(); it != truth.rend(); ++it) want.push_back(it->second);
      CHECK(got == want);
    };
    for (int phase = 0; phase < 6; ++phase) {
      const std::uint64_t add_of_10 = phase % 2 ? 1 : 8;
      for (int i = 0; i < 12'000; ++i) {
        // Phases that drift: whole blocks empty at one end while the other end grows.
        const auto key = static_cast<PriceLadder::Key>(rng.below(range)) - i * (phase - 2) / 4;
        const auto place = ladder.find(key);
        const auto it = truth.find(key);
        if ((place.value == PriceLadder::kNone) != (it == truth.end()) || (it != truth.end() && place.value != it->second))
          FAIL("seed " + std::to_string(seed) + ": wrong answer for key " + std::to_string(key));
        if (rng.below(10) < add_of_10) {
          if (it != truth.end()) continue;
          ladder.insert(place, key, next);
          truth[key] = next++;
        } else if (!truth.empty()) {
          // Remove the nearest key, so that removals always find one.
          auto near = truth.lower_bound(key);
          if (near == truth.end()) --near;
          ladder.erase(ladder.find(near->first));
          truth.erase(near);
        }
        if (i % 1000 == 0) check();
      }
      check();
    }
    while (!truth.empty()) {  // smallest first: the first block goes again and again
      ladder.erase(ladder.find(truth.begin()->first));
      truth.erase(truth.begin());
    }
    check();
    for (const auto key : {std::numeric_limits<PriceLadder::Key>::max(), std::numeric_limits<PriceLadder::Key>::min(),
                           PriceLadder::Key{0}}) {
      ladder.insert(ladder.find(key), key, next);
      truth[key] = next++;
    }
    check();
  }
}

TEST_CASE("ladder: keys below the first block's start keep the directory sorted") {
  PriceLadder ladder;
  std::map<PriceLadder::Key, std::uint32_t> truth;
  const auto put = [&](PriceLadder::Key k) {
    ladder.insert(ladder.find(k), k, static_cast<std::uint32_t>(k));
    truth[k] = static_cast<std::uint32_t>(k);
  };
  for (PriceLadder::Key k = 10'000; k < 10'600; ++k) put(k);  // several blocks
  for (PriceLadder::Key k = 10'000; k < 10'200; ++k) {        // the first ones go
    ladder.erase(ladder.find(k));
    truth.erase(k);
  }
  for (PriceLadder::Key k = 1; k < 1'000; ++k) put(k);  // far below, with many splits
  for (const auto& [k, v] : truth) CHECK_EQ(ladder.find(k).value, v);
  std::vector<std::uint32_t> got;
  ladder.for_each_from_best([&](std::uint32_t v) { got.push_back(v); });
  CHECK_EQ(got.size(), truth.size());
  for (std::size_t i = 1; i < got.size(); ++i) CHECK(got[i - 1] > got[i]);
}

TEST_CASE("order index: agrees with std::unordered_map, also for ids that collide") {
  for (int kind = 0; kind < 4; ++kind) {
    Rng rng(static_cast<std::uint64_t>(kind) + 77);
    OrderIndex index;
    std::vector<OrderId> ids;
    std::unordered_map<OrderId, std::uint32_t> truth;
    const auto id_of = [&](std::uint32_t at) { return ids[at]; };
    for (int i = 0; i < 40'000; ++i) {
      const std::uint64_t r = rng.below(kind == 0 ? 3'000 : 150);
      const OrderId id = kind == 0   ? r + 1                                           // ordinary
                         : kind == 1 ? id_with_product(0x1234'5678'0000'0000ull + r)   // all 32 hash bits equal
                         : kind == 2 ? id_with_product(0xFFFF'FFFF'0000'0000ull + r)   // and the run wraps around
                                     : id_with_product((0xFFFF'FFC0ull + r % 128) << 32 | r);  // neighbours
      const auto it = truth.find(id);
      const std::uint32_t at = index.find(id, id_of);
      if (at != (it == truth.end() ? OrderIndex::kNone : it->second)) FAIL("kind " + std::to_string(kind) + ": wrong position");
      if (it != truth.end()) {
        index.erase(id, at);
        truth.erase(it);
      } else {
        const auto position = static_cast<std::uint32_t>(ids.size());
        ids.push_back(id);
        index.insert(id, position);
        truth.emplace(id, position);
      }
      CHECK_EQ(index.size(), truth.size());
    }
    for (const auto& [id, at] : truth) CHECK_EQ(index.find(id, id_of), at);
  }
}

TEST_CASE("books: the fast ones do exactly what the simple ones do") {
  std::uint64_t messages = 0, refused = 0, compared = 0;
  std::size_t most_levels = 0;
  std::map<ApplyError, std::uint64_t> errors;
  for (std::uint64_t seed = 1; seed <= 12; ++seed) {
    Rng rng(seed * 1000);
    const std::size_t bound = seed % 3 == 0 ? 500 : 6'000;
    const std::uint64_t prices = seed % 4 == 0 ? 20 : seed % 4 == 1 ? 400 : 100'000;
    Reconstructor fast(bound);
    SimpleBooks simple(bound);
    for (const InstrumentId i : {1u, 2u}) {
      fast.add_instrument(i, SessionState::Continuous);
      simple.add_instrument(i, SessionState::Continuous);
    }
    std::vector<MdEvent> known;  // how each order was added; some are gone
    std::vector<MdEvent> ahead;
    OrderId next = 1;
    const auto price = [&]() -> Price {
      if (rng.below(500) == 0) return rng.below(2) ? checked::kMax : checked::kMin;
      return static_cast<Price>(rng.below(prices)) - 50;
    };
    const auto compare = [&] {
      ++compared;
      for (const InstrumentId i : {1u, 2u, 3u}) {
        const auto a = fast.snapshot(i), b = simple.snapshot(i);
        if (a != b || fast.session(i) != simple.session(i)) FAIL("seed " + std::to_string(seed) + ": books differ");
        if (b) most_levels = std::max({most_levels, b->bids.size(), b->asks.size()});
      }
      CHECK_EQ(fast.order_count(), simple.order_count());
    };
    for (int n = 0; n < 30'000; ++n) {
      MdEvent e;
      const bool filling = n % 10'000 < 6'000;  // then it drains
      const std::uint64_t dice = rng.below(100);
      const MdEvent* old = known.empty() ? nullptr : &known[known.size() - 1 - rng.below(std::min<std::size_t>(known.size(), 9'000))];
      e.instrument = rng.below(200) == 0 ? 3 : static_cast<InstrumentId>(1 + rng.below(2));
      e.qty = rng.below(400) == 0 ? checked::kMax : static_cast<Qty>(1 + rng.below(9));
      if (!old || dice < (filling ? 60u : 10u)) {
        e.kind = MdKind::Add;
        e.order = old && rng.below(100) == 0 ? old->order : next++;
        e.side = rng.below(2) ? Side::Buy : Side::Sell;
        e.price = price();
      } else if (dice >= 98) {
        e.kind = rng.below(2) ? MdKind::Status : MdKind::List;
        e.session = rng.below(2) ? SessionState::Closed : SessionState::Continuous;
        if (e.instrument == 3) e.kind = MdKind::Trade;
      } else {
        constexpr MdKind kinds[]{MdKind::Execute, MdKind::Reduce, MdKind::ExecuteAt, MdKind::Delete, MdKind::Delete, MdKind::Replace};
        e.kind = kinds[rng.below(6)];
        e.order = old->order;
        if (rng.below(50) != 0) e.instrument = old->instrument;
        e.new_order = e.kind == MdKind::Replace ? (rng.below(50) == 0 ? old->order : next++) : 0;
        e.price = price();
      }
      ahead.push_back(e);  // prefetched long before and after they make sense: no effect allowed
      if (ahead.size() == Reconstructor::kMostAhead) {
        fast.prefetch(ahead);
        ahead.clear();
      }
      const ApplyError a = fast.apply(e), b = simple.apply(e);
      if (a != b) FAIL("seed " + std::to_string(seed) + " message " + std::to_string(n) + ": " + std::string(to_string(a)) +
                       ", but the simple books say " + std::string(to_string(b)));
      ++messages;
      ++errors[a];
      refused += a != ApplyError::None;
      if (a == ApplyError::None && (e.kind == MdKind::Add || e.kind == MdKind::Replace)) {
        MdEvent added = e;
        if (e.kind == MdKind::Replace) added.order = e.new_order;
        known.push_back(added);
      }
      if (n % 500 == 0) compare();
    }
    compare();

    // What they hold goes into an image and back, and the copy works.
    std::vector<Reconstructor::InstrumentImage> images;
    for (const InstrumentId i : {1u, 2u}) images.push_back({i, *simple.session(i), *simple.snapshot(i)});
    Reconstructor copy(bound);
    CHECK(copy.restore(images) == ApplyError::None);
    for (const auto& image : images) {
      CHECK(copy.snapshot(image.instrument) == image.book);
      for (const auto* side : {&image.book.bids, &image.book.asks})
        for (const SnapshotLevel& l : *side)
          for (const SnapshotOrder& o : l.orders) {
            MdEvent e;
            e.kind = MdKind::Delete;
            e.instrument = image.instrument;
            e.order = o.id;
            CHECK(copy.apply(e) == ApplyError::None);
          }
      CHECK(copy.snapshot(image.instrument) == BookSnapshot{});
    }
    CHECK_EQ(copy.order_count(), 0u);
  }
  for (const ApplyError e : {ApplyError::UnknownInstrument, ApplyError::UnknownOrder, ApplyError::DuplicateOrder, ApplyError::WrongInstrument,
                             ApplyError::TooMuchQty, ApplyError::TooManyOrders, ApplyError::QtyOverflow})
    CHECK(errors[e] > 0);
  CHECK(most_levels > 4 * PriceLadder::kBlock);
  std::printf("  books: %llu messages, %llu refused, %llu comparisons, up to %zu levels a side\n",
              static_cast<unsigned long long>(messages), static_cast<unsigned long long>(refused),
              static_cast<unsigned long long>(compared), most_levels);
}
