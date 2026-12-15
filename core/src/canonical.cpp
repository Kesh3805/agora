#include "agora/core/canonical.hpp"

namespace agora::canonical {

void encode(const Event& e, ByteWriter& w) {
  w.u64(e.event_seq);
  w.u64(e.ingress_seq);
  w.i64(e.time);
  w.u32(e.instrument);
  w.u32(e.source);
  w.u64(e.client_cmd_id);
  w.u8(static_cast<std::uint8_t>(e.type));
  w.u64(e.order_id);
  w.u64(e.other_order_id);
  w.u64(e.exec_id);
  w.u32(e.other_source);
  w.u8(static_cast<std::uint8_t>(e.side));
  w.u8(static_cast<std::uint8_t>(e.tif));
  w.i64(e.price);
  w.i64(e.qty);
  w.i64(e.qty2);
  w.i64(e.qty3);
  w.u16(e.reason);
  w.u64(e.ref_seq);
}

namespace {
void encode_side(const std::vector<SnapshotLevel>& levels, ByteWriter& w) {
  w.u64(levels.size());
  for (const auto& l : levels) {
    w.i64(l.price);
    w.i64(l.total_qty);
    w.u64(l.orders.size());
    for (const auto& o : l.orders) {
      w.u64(o.id);
      w.u32(o.source);
      w.i64(o.qty);
    }
  }
}
}  // namespace

void encode(const BookSnapshot& s, ByteWriter& w) {
  encode_side(s.bids, w);
  encode_side(s.asks, w);
}

std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes, std::uint64_t seed) noexcept {
  std::uint64_t h = seed;
  for (std::uint8_t b : bytes) {
    h ^= b;
    h *= 0x100000001b3ull;
  }
  return h;
}

std::uint64_t hash_events(std::span<const Event> events) {
  ByteWriter w;
  w.u16(kEventEncodingVersion);
  std::uint64_t h = fnv1a64(w.bytes());
  for (const Event& e : events) {
    w.clear();
    encode(e, w);
    h = fnv1a64(w.bytes(), h);
  }
  return h;
}

std::uint64_t hash_snapshot(const BookSnapshot& s) {
  ByteWriter w;
  w.u16(kSnapshotEncodingVersion);
  encode(s, w);
  return fnv1a64(w.bytes());
}

std::int64_t first_divergence(std::span<const Event> a, std::span<const Event> b) noexcept {
  const std::size_t n = a.size() < b.size() ? a.size() : b.size();
  for (std::size_t i = 0; i < n; ++i)
    if (!(a[i] == b[i])) return static_cast<std::int64_t>(i);
  if (a.size() != b.size()) return static_cast<std::int64_t>(n);
  return -1;
}

}  // namespace agora::canonical
