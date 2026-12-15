// Model-based tests for the M2 building blocks. Each structure is driven
// with seeded random operations alongside a standard-library model, and every
// observable result is compared.

#include <map>
#include <set>
#include <unordered_map>

#include "agora/book/hier_bitmap.hpp"
#include "agora/book/order_pool.hpp"
#include "agora/book/pool_book.hpp"
#include "agora/core/fixed_hash_map.hpp"
#include "agora/core/rng.hpp"
#include "agora/venue/exchange.hpp"
#include "../framework/test.hpp"

using namespace agora;
using namespace agora::book;

TEST_CASE("fixed_hash_map: random insert/erase/find agrees with std::unordered_map") {
  for (std::uint64_t seed : {1ull, 2ull, 3ull}) {
    Rng rng(seed);
    const std::size_t cap = 1 + rng.below(300);
    FixedHashMap<std::uint64_t, std::uint64_t, Mix64> m(cap);
    std::unordered_map<std::uint64_t, std::uint64_t> model;
    // Small key space forces collisions, clusters and wrap-around probing.
    const std::uint64_t keys = cap * 2 + 5;
    for (int i = 0; i < 200'000; ++i) {
      const std::uint64_t k = 1 + rng.below(keys);
      switch (rng.below(3)) {
        case 0: {
          const std::uint64_t v = rng.next_u64();
          const bool expect = model.size() < cap && model.count(k) == 0;
          const bool got = m.insert(k, v);
          if (got != expect) FAIL("insert result differs");
          if (expect) model[k] = v;
          break;
        }
        case 1: {
          const bool expect = model.erase(k) == 1;
          if (m.erase(k) != expect) FAIL("erase result differs");
          break;
        }
        default: {
          const auto* v = m.find(k);
          auto it = model.find(k);
          if ((v != nullptr) != (it != model.end()) || (v && *v != it->second)) FAIL("find differs");
        }
      }
      if (m.size() != model.size()) {
        FAIL("size differs");
        return;
      }
    }
    std::size_t visited = 0;
    m.for_each([&](std::uint64_t k, std::uint64_t v) {
      ++visited;
      if (model.at(k) != v) FAIL("for_each value differs");
    });
    CHECK_EQ(visited, model.size());
  }
}

TEST_CASE("fixed_hash_map: full map refuses inserts without side effects") {
  FixedHashMap<std::uint64_t, int, Mix64> m(3);
  CHECK(m.insert(10, 1) && m.insert(20, 2) && m.insert(30, 3));
  CHECK(!m.insert(40, 4));
  CHECK(m.find(40) == nullptr);
  CHECK(!m.insert(10, 9));  // duplicate key
  CHECK_EQ(*m.find(10), 1);
  CHECK(m.erase(20) && m.insert(40, 4));
  CHECK_EQ(m.size(), 3u);
}

TEST_CASE("hier_bitmap: next/prev/first/last agree with std::set across sizes") {
  for (std::size_t n : {std::size_t{1}, std::size_t{63}, std::size_t{64}, std::size_t{65}, std::size_t{4095},
                        std::size_t{4096}, std::size_t{262'145}}) {
    Rng rng(n);
    HierBitmap b(n);
    std::set<std::size_t> model;
    for (int i = 0; i < 20'000; ++i) {
      const std::size_t k = rng.below(n);
      if (rng.chance(1, 2)) {
        b.set(k);
        model.insert(k);
      } else {
        b.clear(k);
        model.erase(k);
      }
      const std::size_t q = rng.below(n + 2);  // includes out-of-range queries
      auto nx = model.lower_bound(q);
      const std::size_t expect_next = nx == model.end() ? HierBitmap::npos : *nx;
      auto pv = model.upper_bound(q);
      const std::size_t expect_prev = pv == model.begin() ? HierBitmap::npos : *std::prev(pv);
      if (b.next(q) != expect_next) { FAIL("next differs, n=" + std::to_string(n)); return; }
      if (b.prev(q) != expect_prev) { FAIL("prev differs, n=" + std::to_string(n)); return; }
      if (b.find_first() != (model.empty() ? HierBitmap::npos : *model.begin())) { FAIL("first differs"); return; }
      if (b.find_last() != (model.empty() ? HierBitmap::npos : *model.rbegin())) { FAIL("last differs"); return; }
      if (b.test(k) != (model.count(k) == 1)) { FAIL("test differs"); return; }
    }
    const std::string err = b.check();
    if (!err.empty()) FAIL("structural check: " + err);
  }
}

TEST_CASE("order_pool: released slot is reused with a new generation; stale handles never resolve") {
  OrderPool pool(2);
  const auto a = pool.allocate();
  const auto b = pool.allocate();
  REQUIRE(a && b);
  CHECK(!pool.allocate());  // exhausted -> explicit nullopt
  pool.at(a->index).id = 7;
  pool.release(a->index);
  CHECK(pool.get(*a) == nullptr);  // stale after release
  const auto c = pool.allocate();
  REQUIRE(c);
  CHECK_EQ(c->index, a->index);                // same slot reused...
  CHECK(c->generation != a->generation);       // ...under a new generation
  CHECK(pool.get(*a) == nullptr);              // old handle still stale
  CHECK(pool.get(*c) != nullptr);
  CHECK_EQ(pool.in_use(), 2u);
}

TEST_CASE("pool_book: hot slot reuse never lets an old handle reach a new order (W3-style)") {
  InstrumentSpec s = make_test_instrument(1, 1);  // capacity 1: every order reuses slot 0
  PoolSparseBook book(s);
  std::vector<Event> out;
  Seq ev = 1;
  ExecId ex = 1;
  std::optional<Handle> previous;
  OrderId previous_id = 0;
  for (OrderId id = 1; id <= 10'000; ++id) {
    EventEmitter em(out, ev, ex, Envelope{id, 0, 1, 1, id});
    book.submit(id, 1, Side::Buy, 100, 5, TimeInForce::GTC, CancelReason::None, em);
    const auto h = book.handle_of(id);
    REQUIRE(h);
    CHECK_EQ(h->index, 0u);
    if (previous && (book.handle_resolves(*previous, previous_id) || book.handle_resolves(*previous, id))) {
      FAIL("stale handle resolved after slot reuse (order " + std::to_string(id) + ")");
      return;  // one report is enough
    }
    if (!book.handle_resolves(*h, id)) {
      FAIL("fresh handle does not resolve");
      return;
    }
    book.cancel(id, em);
    previous = h;
    previous_id = id;
  }
  CHECK(book.check_invariants().empty());
  CHECK_EQ(book.resting_count(), 0u);
}

TEST_CASE("pool_book: dense index refuses bands wider than its memory budget") {
  InstrumentSpec s = make_test_instrument(1);
  s.min_price = 1;
  s.max_price = static_cast<Price>(DenseLevels::kMaxLevels);  // exactly kMaxLevels levels
  CHECK(PoolDenseBook::supports(s) == SpecError::None);
  s.max_price += 1;
  CHECK(PoolDenseBook::supports(s) == SpecError::UnsupportedByBook);
  CHECK(PoolSparseBook::supports(s) == SpecError::None);
  Exchange<PoolDenseBook> ex;
  CHECK(ex.add_instrument(s) == SpecError::UnsupportedByBook);
  CHECK(ex.book(1) == nullptr);
}

TEST_CASE("pool_book: hashed index accepts wide bands that dense refuses, up to its own limit") {
  InstrumentSpec s = make_test_instrument(1);
  s.min_price = -2'000'000;
  s.max_price = 2'000'000;  // 4M ticks, includes negative prices
  CHECK(PoolDenseBook::supports(s) == SpecError::None);
  s.max_price = static_cast<Price>(HashedLevels::kMaxTicks) - 2'000'001;  // exactly kMaxTicks wide
  CHECK(PoolDenseBook::supports(s) == SpecError::UnsupportedByBook);
  CHECK(PoolHashedBook::supports(s) == SpecError::None);
  s.max_price += 1;
  CHECK(PoolHashedBook::supports(s) == SpecError::UnsupportedByBook);
}
