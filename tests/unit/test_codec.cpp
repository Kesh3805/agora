// Command and event codecs: golden bytes, round trips at the extremes, and
// hostile input.

#include <limits>
#include <vector>

#include "agora/core/canonical.hpp"
#include "agora/core/rng.hpp"
#include "agora/reference/ref_book.hpp"
#include "../support/harness.hpp"
#include "../support/random_flow.hpp"

using namespace agora;
using Bytes = std::vector<std::uint8_t>;

namespace {

template <class T>
Bytes encoded(const T& v) {
  canonical::ByteWriter w;
  canonical::encode(v, w);
  return w.bytes();
}

// Mixes ordinary values with the ones that break sign and width handling.
std::uint64_t any_u64(Rng& rng) {
  switch (rng.below(5)) {
    case 0: return 0;
    case 1: return std::numeric_limits<std::uint64_t>::max();
    case 2: return std::uint64_t{1} << 63;
    case 3: return rng.below(1000);
    default: return rng.next_u64();
  }
}
std::int64_t any_i64(Rng& rng) { return static_cast<std::int64_t>(any_u64(rng)); }
std::uint32_t any_u32(Rng& rng) { return static_cast<std::uint32_t>(any_u64(rng)); }
std::uint8_t any_u8(Rng& rng) { return static_cast<std::uint8_t>(rng.below(256)); }

Command any_command(Rng& rng) {
  Command c;
  c.type = static_cast<CommandType>(any_u8(rng));
  c.instrument = any_u32(rng);
  c.source = any_u32(rng);
  c.client_cmd_id = any_u64(rng);
  c.time = any_i64(rng);
  c.side = static_cast<Side>(any_u8(rng));
  c.order_type = static_cast<OrderType>(any_u8(rng));
  c.tif = static_cast<TimeInForce>(any_u8(rng));
  c.price = any_i64(rng);
  c.qty = any_i64(rng);
  c.order_id = any_u64(rng);
  c.session = static_cast<SessionState>(any_u8(rng));
  return c;
}

Event sample_trade() {
  Event e;
  e.event_seq = 7;
  e.ingress_seq = 3;
  e.type = EventType::TradeExecuted;
  e.side = Side::Sell;
  e.price = -5;
  e.qty = 2;
  return e;
}

}  // namespace

TEST_CASE("codec: golden bytes of a command") {
  // Written by hand from the format table, not captured from the encoder.
  Command c = Command::replace(0x01020304, 5, 6, 0x1122334455667788ull, -2, 9, 10);
  c.side = Side::Sell;  // not used by Replace, but must still be stored
  const Bytes want = {3,                                               // type
                      0x04, 0x03, 0x02, 0x01,                          // instrument
                      5, 0, 0, 0,                                      // source
                      6, 0, 0, 0, 0, 0, 0, 0,                          // client_cmd_id
                      10, 0, 0, 0, 0, 0, 0, 0,                         // time
                      2, static_cast<std::uint8_t>(c.order_type), static_cast<std::uint8_t>(c.tif),
                      0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,  // price
                      9, 0, 0, 0, 0, 0, 0, 0,                          // qty
                      0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,  // order_id
                      static_cast<std::uint8_t>(c.session)};
  CHECK_EQ(want.size(), canonical::kCommandBytes);
  CHECK(encoded(c) == want);
}

TEST_CASE("codec: any command survives a round trip, invalid enum bytes included") {
  Rng rng(301);
  for (int i = 0; i < 20'000; ++i) {
    const Command c = any_command(rng);
    const Bytes b = encoded(c);
    canonical::ByteReader r(b);
    Command back;
    if (!canonical::decode(r, back) || !(back == c) || r.remaining() != 0) {
      FAIL("command " + std::to_string(i) + " changed in a round trip");
      return;
    }
  }
}

TEST_CASE("codec: every event the venue emits survives a round trip") {
  std::uint64_t seen[10] = {};
  for (std::uint64_t seed = 1; seed <= 8; ++seed) {
    ExchangeConfig cfg;
    if (seed % 2 == 0) {
      cfg.idempotency = IdempotencyMode::Sequenced;
      cfg.retry_window = 16;
    }
    testing::Harness<reference::RefBook> h({make_test_instrument(1), make_test_instrument(2)}, cfg);
    testing::RandomFlow flow(testing::FlowConfig{seed, {1, 2}, 1000, 4});
    for (int i = 0; i < 2000; ++i) {
      h.run(flow.next());
      for (const Event& e : h.last) flow.observe(e);
    }
    for (const Event& e : h.all) {
      const Bytes b = encoded(e);
      canonical::ByteReader r(b);
      Event back;
      if (b.size() != canonical::kEventBytes || !canonical::decode(r, back) || !(back == e)) {
        FAIL("seed " + std::to_string(seed) + ": " + format_event_full(e));
        return;
      }
      ++seen[static_cast<std::size_t>(e.type)];
    }
  }
  for (std::size_t t = 1; t <= 9; ++t)
    if (seen[t] == 0) FAIL("event type never exercised: " + std::to_string(t));
}

TEST_CASE("codec: truncated input is refused and leaves the output untouched") {
  Rng rng(302);
  const Command c = any_command(rng);
  const Event e = sample_trade();
  const Bytes cb = encoded(c), eb = encoded(e);
  for (std::size_t n = 0; n < cb.size(); ++n) {
    canonical::ByteReader r{std::span<const std::uint8_t>(cb).first(n)};
    Command out = Command::cancel(1, 2, 3, 4);
    const Command before = out;
    CHECK(!canonical::decode(r, out));
    CHECK(out == before);
  }
  for (std::size_t n = 0; n < eb.size(); ++n) {
    canonical::ByteReader r{std::span<const std::uint8_t>(eb).first(n)};
    Event out;
    out.qty = 77;
    const Event before = out;
    CHECK(!canonical::decode(r, out));
    CHECK(out == before);
  }
}

TEST_CASE("codec: events the venue cannot emit are refused") {
  const auto decodes = [](const Event& e) {
    const Bytes b = encoded(e);
    canonical::ByteReader r(b);
    Event out;
    return canonical::decode(r, out);
  };
  Event e = sample_trade();
  CHECK(decodes(e));
  const auto broken = [&](auto change) {
    Event x = sample_trade();
    change(x);
    return !decodes(x);
  };
  CHECK(broken([](Event& x) { x.type = static_cast<EventType>(0); }));
  CHECK(broken([](Event& x) { x.type = static_cast<EventType>(10); }));
  CHECK(broken([](Event& x) { x.side = Side{}; }));
  CHECK(broken([](Event& x) { x.side = static_cast<Side>(3); }));
  CHECK(broken([](Event& x) { x.tif = TimeInForce::GTC; }));
  CHECK(broken([](Event& x) { x.reason = 1; }));
  CHECK(broken([](Event& x) { x.type = EventType::OrderCanceled; x.reason = 0; }));
  CHECK(broken([](Event& x) { x.type = EventType::OrderCanceled; x.reason = 6; }));
  CHECK(broken([](Event& x) { x.type = EventType::OrderRejected; x.side = Side{}; x.reason = 19; }));
  CHECK(broken([](Event& x) { x.type = EventType::SessionChanged; x.side = Side{}; x.reason = 3; }));

  // Random bytes: whatever is accepted must encode back to the same bytes.
  Rng rng(303);
  std::uint64_t accepted = 0;
  for (int i = 0; i < 200'000; ++i) {
    Bytes b(canonical::kEventBytes);
    for (auto& x : b) x = any_u8(rng);
    if (rng.chance(1, 2)) {  // make acceptance reachable
      b[40] = static_cast<std::uint8_t>(rng.between(0, 10));
      b[69] = static_cast<std::uint8_t>(rng.between(0, 3));
      b[70] = static_cast<std::uint8_t>(rng.between(0, 4));
      b[103] = static_cast<std::uint8_t>(rng.between(0, 20));
      b[104] = 0;
    }
    canonical::ByteReader r(b);
    Event out;
    if (!canonical::decode(r, out)) continue;
    ++accepted;
    if (encoded(out) != b) {
      FAIL("accepted bytes do not encode back to themselves");
      return;
    }
  }
  CHECK(accepted > 100);
}
