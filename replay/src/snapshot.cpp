#include "agora/replay/snapshot.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "agora/core/canonical.hpp"

namespace agora::replay {

using canonical::ByteReader;
using canonical::ByteWriter;

namespace {

enum class Section : std::uint8_t { Venue = 1, Order = 2, Idempotency = 3 };
constexpr std::size_t kRowsPrefixBytes = 12;
constexpr std::size_t row_bytes(Section s) noexcept {
  switch (s) {
    case Section::Venue: return 5;
    case Section::Order: return 29;
    case Section::Idempotency: return 53;
  }
  return 0;
}
constexpr std::size_t rows_per_record(Section s) noexcept { return (kMaxBodyBytes - kRowsPrefixBytes) / row_bytes(s); }

void put_row(const InstrumentState& v, ByteWriter& w) {
  w.u32(v.spec.id);
  w.u8(static_cast<std::uint8_t>(v.session));
}
void put_row(const OrderRow& o, ByteWriter& w) {
  w.u8(static_cast<std::uint8_t>(o.side));
  w.i64(o.price);
  w.u64(o.id);
  w.u32(o.source);
  w.i64(o.qty);
}
void put_row(const IdempotencyRow& r, ByteWriter& w) {
  w.u32(r.source);
  w.u64(r.client_cmd_id);
  w.u64(r.ingress_seq);
  w.u32(r.instrument);
  w.u8(static_cast<std::uint8_t>(r.type));
  w.u8(static_cast<std::uint8_t>(r.side));
  w.u8(static_cast<std::uint8_t>(r.order_type));
  w.u8(static_cast<std::uint8_t>(r.tif));
  w.i64(r.price);
  w.i64(r.qty);
  w.u64(r.order_id);
  w.u8(static_cast<std::uint8_t>(r.session));
}

template <class E>
bool get_enum(ByteReader& r, E& e) {
  std::uint8_t b = 0;
  if (!r.u8(b)) return false;
  e = static_cast<E>(b);
  return true;
}
bool get_row(ByteReader& r, OrderRow& o) {
  return get_enum(r, o.side) && r.i64(o.price) && r.u64(o.id) && r.u32(o.source) && r.i64(o.qty);
}
bool get_row(ByteReader& r, IdempotencyRow& i) {
  return r.u32(i.source) && r.u64(i.client_cmd_id) && r.u64(i.ingress_seq) && r.u32(i.instrument) &&
         get_enum(r, i.type) && get_enum(r, i.side) && get_enum(r, i.order_type) && get_enum(r, i.tif) &&
         r.i64(i.price) && r.i64(i.qty) && r.u64(i.order_id) && get_enum(r, i.session);
}

JournalMeta meta_of(const JournalMeta& meta, const ExchangeState& state) {
  JournalMeta m = meta;
  m.config = state.config;
  m.instruments.clear();
  for (const InstrumentState& i : state.instruments) m.instruments.push_back(i.spec);
  return m;
}

}  // namespace

Bytes encode_snapshot(const JournalMeta& meta, const ExchangeState& state) {
  if (meta_problem(meta) != nullptr || encode_meta(meta_of(meta, state)) != encode_meta(meta))
    throw std::invalid_argument("encode_snapshot: state and journal setup differ");
  FileHeader h;
  h.kind = FileKind::Snapshot;
  h.run_id = meta.run_id;
  h.venue_id = meta.venue_id;
  h.chunk_index = 0;
  h.first_ingress_seq = 0;
  Bytes out;
  encode_file_header(h, out);
  std::uint64_t record = append_configuration(meta, 1, out);
  std::uint64_t total = 0;
  ByteWriter w;
  const auto put = [&](RecordType t) {
    if (!append_frame(out, t, 0, record++, w.bytes())) throw std::logic_error("encode_snapshot: frame refused");
  };
  const auto put_rows = [&](Section section, InstrumentId instrument, const auto& rows) {
    for (std::size_t at = 0; at < rows.size();) {
      const std::size_t n = std::min(rows.size() - at, rows_per_record(section));
      w.clear();
      w.u8(static_cast<std::uint8_t>(section));
      w.u8(0);
      w.u16(0);
      w.u32(instrument);
      w.u32(static_cast<std::uint32_t>(n));
      for (std::size_t i = 0; i < n; ++i) put_row(rows[at + i], w);
      put(RecordType::SnapRows);
      at += n;
      total += n;
    }
  };
  put_rows(Section::Venue, 0, state.instruments);
  for (const InstrumentState& i : state.instruments) put_rows(Section::Order, i.spec.id, i.orders);
  put_rows(Section::Idempotency, 0, state.idempotency);
  w.clear();
  w.u64(state.next_ingress_seq);
  w.u64(state.next_event_seq);
  w.u64(state.next_exec_id);
  w.u64(state.next_order_id);
  w.u64(total);
  put(RecordType::SnapManifest);
  return out;
}

ReadStatus decode_snapshot(std::span<const std::uint8_t> bytes, JournalMeta& meta, ExchangeState& state,
                           std::string& why) {
  const auto fail = [&](ReadStatus s, const char* text) {
    why = text;
    return s;
  };
  ChunkReader file(bytes);
  if (const ReadStatus s = file.open(FileKind::Snapshot); s != ReadStatus::Ok) return fail(s, file.detail());
  ExchangeState st;
  st.config = file.meta().config;
  for (const InstrumentSpec& s : file.meta().instruments) st.instruments.push_back({s, {}, {}});

  for (bool done = false; !done;) {
    Frame f;
    if (const ReadStatus s = file.frame(f); s == ReadStatus::End)
      return fail(ReadStatus::CutOff, "snapshot without its manifest");
    else if (s != ReadStatus::Ok)
      return fail(s, file.detail());
    ByteReader r(f.body);
    if (f.type == RecordType::SnapManifest) {
      std::uint64_t total = 0;  // checked by the comparison at the end
      if (!(r.u64(st.next_ingress_seq) && r.u64(st.next_event_seq) && r.u64(st.next_exec_id) &&
            r.u64(st.next_order_id) && r.u64(total)))
        return fail(ReadStatus::Invalid, "manifest too short");
      done = true;
      continue;
    }
    std::uint8_t section = 0, zero8 = 0;
    std::uint16_t zero16 = 0;
    std::uint32_t instrument = 0, count = 0;
    if (f.type != RecordType::SnapRows || !(r.u8(section) && r.u8(zero8) && r.u16(zero16) && r.u32(instrument) && r.u32(count)))
      return fail(ReadStatus::Invalid, "unexpected record in a snapshot");
    const std::size_t size = row_bytes(static_cast<Section>(section));
    if (size == 0 || count == 0 || r.remaining() != count * size) return fail(ReadStatus::Invalid, "snapshot rows");
    const auto venue = std::find_if(st.instruments.begin(), st.instruments.end(),
                                    [&](const InstrumentState& i) { return i.spec.id == instrument; });
    bool ok = true;
    for (std::uint32_t i = 0; ok && i < count; ++i) switch (static_cast<Section>(section)) {
        case Section::Venue: {
          std::uint32_t id = 0;
          ok = i < st.instruments.size() && r.u32(id) && get_enum(r, st.instruments[i].session);
          break;
        }
        case Section::Order: {
          OrderRow o;
          ok = venue != st.instruments.end() && get_row(r, o);
          if (ok) venue->orders.push_back(o);
          break;
        }
        case Section::Idempotency: {
          IdempotencyRow row;
          ok = get_row(r, row);
          if (ok) st.idempotency.push_back(row);
          break;
        }
      }
    if (!ok) return fail(ReadStatus::Invalid, "snapshot rows");
  }
  // One state has one encoding. Comparing with it catches every remaining
  // oddity at once: wrong order, odd splits, wrong totals, trailing bytes.
  const Bytes again = encode_snapshot(file.meta(), st);
  if (!std::equal(again.begin(), again.end(), bytes.begin(), bytes.end()))
    return fail(ReadStatus::Invalid, "not the canonical encoding");
  meta = file.meta();
  state = std::move(st);
  return ReadStatus::Ok;
}

JournalError write_snapshot(Directory& dir, const JournalMeta& meta, const ExchangeState& state) {
  const std::string name = snapshot_name(state.next_ingress_seq - 1);
  const Bytes bytes = encode_snapshot(meta, state);
  std::vector<std::string> names;
  if (!dir.list(names)) return JournalError::Io;
  const auto listed = [&](const std::string& n) { return std::find(names.begin(), names.end(), n) != names.end(); };
  if (listed(name)) {
    Bytes old;
    if (!dir.read(name, old)) return JournalError::Io;
    return old == bytes ? JournalError::None : JournalError::Exists;
  }
  // Left by an earlier attempt that failed.
  if (listed(name + ".tmp") && !dir.remove(name + ".tmp")) return JournalError::Io;
  return write_file(dir, name, bytes) ? JournalError::None : JournalError::Io;
}

}  // namespace agora::replay
