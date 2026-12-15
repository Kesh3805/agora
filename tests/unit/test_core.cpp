// Unit tests for core contracts: checked arithmetic, PRNG, instrument
// validation, idempotency comparison and canonical encoding.

#include <limits>

#include "agora/core/canonical.hpp"
#include "agora/core/checked.hpp"
#include "agora/core/command.hpp"
#include "agora/core/instrument.hpp"
#include "agora/core/rng.hpp"
#include "../framework/test.hpp"

using namespace agora;

namespace {
constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
}  // namespace

TEST_CASE("checked: edge cases") {
  std::int64_t r = 0;
  CHECK(checked::add(kMax - 1, 1, r) && r == kMax);
  CHECK(!checked::add(kMax, 1, r));
  CHECK(!checked::add(kMin, -1, r));
  CHECK(checked::add(kMin, kMax, r) && r == -1);
  CHECK(checked::sub(0, kMax, r) && r == -kMax);
  CHECK(!checked::sub(kMin, 1, r));
  CHECK(!checked::sub(0, kMin, r));  // -kMin is not representable
  CHECK(!checked::mul(kMin, -1, r));
  CHECK(!checked::mul(-1, kMin, r));
  CHECK(checked::mul(kMin, 1, r) && r == kMin);
  CHECK(!checked::mul(std::int64_t{1} << 32, std::int64_t{1} << 31, r));
  CHECK(checked::mul(std::int64_t{1} << 31, std::int64_t{1} << 31, r) && r == (std::int64_t{1} << 62));
  CHECK(checked::mul(0, kMin, r) && r == 0);
  // Failure must leave `out` untouched.
  r = 123;
  CHECK(!checked::mul(kMax, 2, r));
  CHECK_EQ(r, 123);
}

#if defined(__SIZEOF_INT128__)
__extension__ typedef __int128 i128;  // GCC/Clang extension; __extension__ silences -Wpedantic

TEST_CASE("checked: randomized cross-check against 128-bit arithmetic") {
  Rng rng(7);
  const std::int64_t specials[] = {0, 1, -1, 2, -2, kMax, kMin, kMax - 1, kMin + 1, 3037000499, -3037000499,
                                   3037000500, -3037000500, std::int64_t{1} << 32, -(std::int64_t{1} << 32)};
  auto pick = [&]() -> std::int64_t {
    switch (rng.below(3)) {
      case 0: return specials[rng.below(sizeof(specials) / sizeof(specials[0]))];
      case 1: return static_cast<std::int64_t>(rng.next_u64());
      default: return rng.between(-5'000'000'000, 5'000'000'000);
    }
  };
  for (int i = 0; i < 200'000; ++i) {
    const std::int64_t a = pick(), b = pick();
    const i128 wa = a, wb = b;
    const i128 lo = kMin, hi = kMax;
    std::int64_t r = 0;
    const i128 s = wa + wb, d = wa - wb, p = wa * wb;
    if (checked::add(a, b, r) != (s >= lo && s <= hi)) FAIL("add disagrees");
    if (checked::sub(a, b, r) != (d >= lo && d <= hi)) FAIL("sub disagrees");
    const bool mok = checked::mul(a, b, r);
    if (mok != (p >= lo && p <= hi)) FAIL("mul disagrees");
    if (mok && r != static_cast<std::int64_t>(p)) FAIL("mul wrong value");
  }
}
#endif

TEST_CASE("rng: SplitMix64 matches published reference outputs for seed 1234567") {
  // Reference values from Vigna's splitmix64.c test sequence for seed 1234567.
  SplitMix64 sm(1234567);
  CHECK_EQ(sm.next(), 6457827717110365317ull);
  CHECK_EQ(sm.next(), 3203168211198807973ull);
  CHECK_EQ(sm.next(), 9817491932198370423ull);
  CHECK_EQ(sm.next(), 4593380528125082431ull);
  CHECK_EQ(sm.next(), 16408922859458223821ull);
}

TEST_CASE("rng: same seed reproduces, different seed diverges, bounded draws in range") {
  Rng a(42), b(42), c(43);
  bool differs = false;
  for (int i = 0; i < 1000; ++i) {
    const auto x = a.next_u64();
    CHECK_EQ(x, b.next_u64());
    if (x != c.next_u64()) differs = true;
  }
  CHECK(differs);
  Rng r(1);
  std::int64_t counts[6] = {};
  for (int i = 0; i < 60'000; ++i) {
    const auto v = r.between(-2, 3);
    REQUIRE(v >= -2 && v <= 3);
    ++counts[v + 2];
  }
  for (auto n : counts) CHECK(n > 9'000 && n < 11'000);  // loose uniformity smoke check
}

TEST_CASE("instrument: registration-time validation") {
  InstrumentSpec ok = make_test_instrument(1);
  CHECK(validate(ok) == SpecError::None);

  InstrumentSpec s = ok;
  s.min_price = 10;
  s.max_price = 9;
  CHECK(validate(s) == SpecError::BadPriceBounds);

  s = ok;
  s.max_order_qty = 0;
  CHECK(validate(s) == SpecError::BadMaxQty);

  s = ok;
  s.max_price = 1'000'000'000'000;  // 1e12 ticks
  s.max_order_qty = 100'000'000;    // 1e8 lots -> 1e20 > 9.2e18
  CHECK(validate(s) == SpecError::NotionalOverflow);

  s = ok;
  s.min_price = -1'000'000'000'000;
  s.max_order_qty = 100'000'000;
  s.max_price = 1;
  CHECK(validate(s) == SpecError::NotionalOverflow);

  s = ok;
  s.max_resting_orders = 1u << 31;
  s.max_order_qty = std::int64_t{1} << 33;
  s.max_price = 1;
  CHECK(validate(s) == SpecError::AggregateOverflow);

  s = ok;
  s.market_collar_ticks = -1;
  CHECK(validate(s) == SpecError::BadCollar);

  s = ok;
  s.max_resting_orders = 0;
  CHECK(validate(s) == SpecError::BadCapacity);

  s = ok;
  s.initial_session = static_cast<SessionState>(0);
  CHECK(validate(s) == SpecError::BadSession);

  s = ok;
  s.min_price = kMin;
  s.max_price = kMax;
  s.max_order_qty = 1;
  CHECK(validate(s) == SpecError::BadPriceBounds);  // max - min unrepresentable
}

TEST_CASE("command: same_payload ignores time and irrelevant fields") {
  Command a = Command::limit(1, 7, 100, Side::Buy, 50, 10, TimeInForce::GTC, 1000);
  Command b = a;
  b.time = 99999;
  CHECK(same_payload(a, b));
  b.qty = 11;
  CHECK(!same_payload(a, b));

  Command c = Command::cancel(1, 7, 5, 33);
  Command d = c;
  d.price = 12345;  // not meaningful for Cancel
  CHECK(same_payload(c, d));
  d.order_id = 34;
  CHECK(!same_payload(c, d));

  Command e = Command::cancel(2, 7, 5, 33);  // different instrument
  CHECK(!same_payload(c, e));
}

TEST_CASE("canonical: explicit little-endian encoding and divergence location") {
  Event e{};
  e.event_seq = 0x0102030405060708ull;
  canonical::ByteWriter w;
  canonical::encode(e, w);
  REQUIRE(w.bytes().size() > 8);
  CHECK_EQ(int(w.bytes()[0]), 0x08);
  CHECK_EQ(int(w.bytes()[7]), 0x01);

  std::vector<Event> a(3), b(3);
  for (std::size_t i = 0; i < 3; ++i) a[i].event_seq = b[i].event_seq = i + 1;
  CHECK_EQ(canonical::hash_events(a), canonical::hash_events(b));
  CHECK_EQ(canonical::first_divergence(a, b), -1);
  b[2].qty = 1;
  CHECK(canonical::hash_events(a) != canonical::hash_events(b));
  CHECK_EQ(canonical::first_divergence(a, b), 2);
  b.pop_back();
  CHECK_EQ(canonical::first_divergence(a, b), 2);  // length difference
}
