#include "agora/replay/journal_format.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "agora/core/canonical.hpp"
#include "agora/core/crc32c.hpp"

namespace agora::replay {

using canonical::ByteReader;
using canonical::ByteWriter;
using canonical::kCommandBytes;
using canonical::kEventBytes;

namespace {

constexpr std::array<std::uint8_t, 8> kJournalMagic{'A', 'G', 'O', 'R', 'A', 'J', 'N', 'L'};
constexpr std::array<std::uint8_t, 8> kSnapshotMagic{'A', 'G', 'O', 'R', 'A', 'S', 'N', 'P'};
constexpr std::size_t kMaxText = 255;

// Every part but the last is full, so a transaction has exactly one encoding.
constexpr std::size_t kFirstPartEvents = (kMaxBodyBytes - kTxnPrefixBytes - kCommandBytes) / kEventBytes;
constexpr std::size_t kLaterPartEvents = (kMaxBodyBytes - kTxnPrefixBytes) / kEventBytes;
constexpr std::size_t part_capacity(std::uint32_t part) noexcept {
  return part == 0 ? kFirstPartEvents : kLaterPartEvents;
}

void put_text(ByteWriter& w, const std::string& s) {
  for (const char c : s) w.u8(static_cast<std::uint8_t>(c));
}
bool get_text(ByteReader& r, std::size_t n, std::string& out) {
  out.clear();
  for (std::size_t i = 0; i < n; ++i) {
    std::uint8_t c = 0;
    if (!r.u8(c)) return false;
    out.push_back(static_cast<char>(c));
  }
  return true;
}

Bytes config_body(const JournalMeta& m) {
  ByteWriter w;
  w.u16(kContractVersion);
  w.u16(canonical::kCommandEncodingVersion);
  w.u16(canonical::kEventEncodingVersion);
  w.u16(kStateEncodingVersion);
  w.u8(static_cast<std::uint8_t>(m.durability));
  w.u8(static_cast<std::uint8_t>(m.config.idempotency));
  w.u16(0);
  w.u32(static_cast<std::uint32_t>(m.instruments.size()));
  w.u64(m.config.dedup_capacity);
  w.u64(m.config.max_sources);
  w.u64(m.config.retry_window);
  w.u64(m.config.first_order_id);
  w.u16(static_cast<std::uint16_t>(m.engine.size()));
  put_text(w, m.engine);
  return w.bytes();
}

Bytes instrument_body(const InstrumentSpec& s) {
  ByteWriter w;
  w.u32(s.id);
  w.i64(s.min_price);
  w.i64(s.max_price);
  w.i64(s.max_order_qty);
  w.i64(s.tick_value_nanos);
  w.i64(s.lot_size);
  w.i64(s.market_collar_ticks);
  w.u32(s.max_resting_orders);
  w.u8(static_cast<std::uint8_t>(s.initial_session));
  w.u8(static_cast<std::uint8_t>(s.symbol.size()));
  put_text(w, s.symbol);
  return w.bytes();
}

bool decode_instrument(std::span<const std::uint8_t> body, InstrumentSpec& s) {
  ByteReader r(body);
  std::uint8_t session = 0, len = 0;
  if (!(r.u32(s.id) && r.i64(s.min_price) && r.i64(s.max_price) && r.i64(s.max_order_qty) &&
        r.i64(s.tick_value_nanos) && r.i64(s.lot_size) && r.i64(s.market_collar_ticks) &&
        r.u32(s.max_resting_orders) && r.u8(session) && r.u8(len) && get_text(r, len, s.symbol)))
    return false;
  s.initial_session = static_cast<SessionState>(session);
  return r.remaining() == 0;
}

}  // namespace

std::string_view to_string(ReadStatus s) noexcept {
  switch (s) {
    case ReadStatus::Ok: return "Ok";
    case ReadStatus::End: return "End";
    case ReadStatus::CutOff: return "CutOff";
    case ReadStatus::Damaged: return "Damaged";
    case ReadStatus::Invalid: return "Invalid";
    case ReadStatus::Unsupported: return "Unsupported";
  }
  return "?READ";
}

const char* meta_problem(const JournalMeta& m) {
  if (!is_valid(m.durability)) return "durability mode not chosen";
  if (const char* p = config_problem(m.config)) return p;
  if (m.engine.size() > kMaxText) return "engine name longer than 255 bytes";
  const InstrumentSpec* prev = nullptr;
  for (const InstrumentSpec& s : m.instruments) {
    if (prev != nullptr && s.id <= prev->id) return "instruments not in ascending id order";
    if (validate(s) != SpecError::None) return "invalid instrument spec";
    if (s.symbol.size() > kMaxText) return "symbol longer than 255 bytes";
    // A sweep emits at most a trade and a fill per maker, plus two for itself.
    if (JournalEncoder::txn_bytes(std::size_t{2} * s.max_resting_orders + 2) > kMaxTxnBytes)
      return "max_resting_orders too large: one command could exceed the 1 GiB transaction limit";
    prev = &s;
  }
  return nullptr;
}

Bytes encode_meta(const JournalMeta& m) {
  Bytes b(m.run_id.begin(), m.run_id.end());
  ByteWriter w;
  w.u32(m.venue_id);
  b.insert(b.end(), w.bytes().begin(), w.bytes().end());
  const Bytes c = config_body(m);
  b.insert(b.end(), c.begin(), c.end());
  for (const InstrumentSpec& s : m.instruments) {
    const Bytes i = instrument_body(s);
    b.insert(b.end(), i.begin(), i.end());
  }
  return b;
}

std::uint64_t append_configuration(const JournalMeta& m, std::uint64_t first_record_seq, Bytes& out) {
  const auto put = [&](RecordType t, const Bytes& body) {
    if (!append_frame(out, t, 0, first_record_seq++, body)) throw std::logic_error("append_configuration: frame refused");
  };
  put(RecordType::Config, config_body(m));
  for (const InstrumentSpec& s : m.instruments) put(RecordType::Instrument, instrument_body(s));
  return first_record_seq;
}

void encode_file_header(const FileHeader& h, Bytes& out) {
  ByteWriter w;
  for (const std::uint8_t c : h.kind == FileKind::Journal ? kJournalMagic : kSnapshotMagic) w.u8(c);
  w.u16(kFormatVersion);
  w.u16(static_cast<std::uint16_t>(kFileHeaderBytes));
  w.u32(0);  // required_features
  for (const std::uint8_t c : h.run_id) w.u8(c);
  w.u32(h.venue_id);
  w.u32(h.chunk_index);
  w.u64(h.first_record_seq);
  w.u64(h.first_ingress_seq);
  w.u32(h.prev_close_crc);
  w.u32(crc32c(w.bytes()));
  out.insert(out.end(), w.bytes().begin(), w.bytes().end());
}

ReadStatus decode_file_header(std::span<const std::uint8_t> bytes, FileHeader& out) {
  if (bytes.size() < kFileHeaderBytes) return ReadStatus::CutOff;
  ByteReader r(bytes.first(kFileHeaderBytes));
  FileHeader h;
  std::array<std::uint8_t, 8> magic{};
  std::uint16_t version = 0, header_len = 0;
  std::uint32_t features = 0, crc = 0;
  bool ok = true;
  for (std::uint8_t& c : magic) ok = ok && r.u8(c);
  ok = ok && r.u16(version) && r.u16(header_len) && r.u32(features);
  for (std::uint8_t& c : h.run_id) ok = ok && r.u8(c);
  ok = ok && r.u32(h.venue_id) && r.u32(h.chunk_index) && r.u64(h.first_record_seq) && r.u64(h.first_ingress_seq) &&
       r.u32(h.prev_close_crc) && r.u32(crc);
  if (!ok || crc32c(bytes.first(kFileHeaderBytes - 4)) != crc) return ReadStatus::Damaged;
  if (magic == kJournalMagic) h.kind = FileKind::Journal;
  else if (magic == kSnapshotMagic) h.kind = FileKind::Snapshot;
  else return ReadStatus::Invalid;
  // Checked after the CRC: a damaged version field is damage, not a newer format.
  if (version != kFormatVersion || features != 0) return ReadStatus::Unsupported;
  if (header_len != kFileHeaderBytes) return ReadStatus::Invalid;
  out = h;
  return ReadStatus::Ok;
}

// ---- encoder ---------------------------------------------------------------

JournalEncoder::JournalEncoder(JournalMeta meta) : meta_(std::move(meta)) {
  if (const char* p = meta_problem(meta_)) throw std::invalid_argument(p);
}

std::uint32_t JournalEncoder::put(RecordType type, std::uint8_t flags, const Bytes& body, Bytes& out) {
  const std::size_t at = out.size();
  if (!append_frame(out, type, flags, next_record_, body)) throw std::logic_error("JournalEncoder: frame refused");
  ++next_record_;
  offset_ += out.size() - at;
  ByteReader r(std::span<const std::uint8_t>(out).subspan(at + kFrameHeaderBytes - 4, 4));
  std::uint32_t crc = 0;
  return r.u32(crc) ? crc : 0;
}

void JournalEncoder::begin_chunk(Bytes& out) {
  FileHeader h;
  h.run_id = meta_.run_id;
  h.venue_id = meta_.venue_id;
  h.chunk_index = ++chunk_index_;
  h.first_record_seq = next_record_;
  h.first_ingress_seq = next_ingress_;
  h.prev_close_crc = last_close_crc_;
  const std::size_t start = out.size();
  encode_file_header(h, out);
  next_record_ = append_configuration(meta_, next_record_, out);
  offset_ = out.size() - start;
}

std::uint64_t JournalEncoder::txn_bytes(std::size_t event_count) noexcept {
  std::uint64_t parts = 1;
  if (event_count > kFirstPartEvents)
    parts += (event_count - kFirstPartEvents + kLaterPartEvents - 1) / kLaterPartEvents;
  return parts * (kFrameHeaderBytes + kTxnPrefixBytes) + kCommandBytes + event_count * kEventBytes;
}

bool JournalEncoder::append(const Command& cmd, Seq ingress, std::span<const Event> events, Bytes& out) {
  if (ingress != next_ingress_ || events.empty() || txn_bytes(events.size()) > kMaxTxnBytes) return false;
  for (std::size_t i = 0; i < events.size(); ++i)
    if (events[i].event_seq != next_event_ + i || events[i].ingress_seq != ingress) return false;

  ByteWriter w;
  for (std::uint32_t part = 0; !events.empty(); ++part) {
    const std::size_t n = std::min(events.size(), part_capacity(part));
    w.clear();
    w.u64(ingress);
    w.u64(next_event_);
    w.u32(static_cast<std::uint32_t>(n));
    w.u32(part);
    if (part == 0) canonical::encode(cmd, w);
    for (const Event& e : events.first(n)) canonical::encode(e, w);
    events = events.subspan(n);
    next_event_ += n;
    put(RecordType::Txn, events.empty() ? kFlagLast : std::uint8_t{0}, w.bytes(), out);
  }
  ++next_ingress_;
  return true;
}

void JournalEncoder::durable_mark(Bytes& out) {
  ByteWriter w;
  w.u64(next_record_ - 1);
  w.u64(next_ingress_ - 1);
  w.u64(offset_);
  put(RecordType::DurableMark, 0, w.bytes(), out);
}

void JournalEncoder::close_chunk(Bytes& out) {
  ByteWriter w;
  w.u64(next_ingress_ - 1);
  w.u64(next_event_ - 1);
  last_close_crc_ = put(RecordType::Close, 0, w.bytes(), out);
}

void JournalEncoder::resume(const Resume& r) noexcept {
  chunk_index_ = r.chunk_index;
  offset_ = r.chunk_offset;
  next_record_ = r.next_record_seq;
  next_ingress_ = r.next_ingress;
  next_event_ = r.next_event;
  last_close_crc_ = r.prev_close_crc;
}

// ---- reader ----------------------------------------------------------------

ReadStatus ChunkReader::frame(Frame& f) noexcept {
  const FrameStatus s = frames_.next(f);
  switch (s) {
    case FrameStatus::Ok: next_record_ = f.record_seq + 1; return ReadStatus::Ok;
    case FrameStatus::End: return ReadStatus::End;
    case FrameStatus::ShortHeader:
    case FrameStatus::ShortBody: return fail(ReadStatus::CutOff, "record cut off");
    case FrameStatus::BadHeader: return fail(ReadStatus::Damaged, "record header checksum");
    case FrameStatus::BadBody: return fail(ReadStatus::Damaged, "record body checksum");
    case FrameStatus::BadSequence: return fail(ReadStatus::Invalid, "record sequence gap or repeat");
    case FrameStatus::BadField: return fail(ReadStatus::Invalid, "impossible record header value");
  }
  return fail(ReadStatus::Invalid, "unknown frame status");
}

ReadStatus ChunkReader::open(FileKind kind) {
  if (const ReadStatus s = decode_file_header(bytes_, header_); s != ReadStatus::Ok) return fail(s, "file header");
  if (header_.kind != kind) return fail(ReadStatus::Invalid, "wrong kind of file");
  if (kind == FileKind::Journal) {
    if (header_.chunk_index == 0 || header_.first_record_seq == 0 || header_.first_ingress_seq == 0)
      return fail(ReadStatus::Invalid, "zero in file header");
  } else if (header_.chunk_index != 0 || header_.first_record_seq != 1 || header_.first_ingress_seq != 0 ||
             header_.prev_close_crc != 0) {
    return fail(ReadStatus::Invalid, "journal position in a snapshot header");
  }
  next_record_ = header_.first_record_seq;
  next_ingress_ = header_.first_ingress_seq;
  if (next_ingress_ == 1) next_event_ = 1;
  frames_ = FrameReader(bytes_.subspan(kFileHeaderBytes), next_record_);

  const auto frame_or_cut = [&](Frame& f) {
    const ReadStatus s = frame(f);
    return s == ReadStatus::End ? fail(ReadStatus::CutOff, "chunk ends inside its configuration") : s;
  };
  Frame f;
  if (const ReadStatus s = frame_or_cut(f); s != ReadStatus::Ok) return s;
  if (f.type != RecordType::Config) return fail(ReadStatus::Invalid, "first record is not CONFIG");

  ByteReader r(f.body);
  std::uint16_t contract = 0, cmd_enc = 0, event_enc = 0, state_enc = 0, reserved = 0, engine_len = 0;
  std::uint8_t durability = 0, idempotency = 0;
  std::uint32_t count = 0;
  std::uint64_t dedup = 0, sources = 0, window = 0;
  JournalMeta m;
  if (!(r.u16(contract) && r.u16(cmd_enc) && r.u16(event_enc) && r.u16(state_enc)))
    return fail(ReadStatus::Invalid, "CONFIG too short");
  if (contract != kContractVersion || cmd_enc != canonical::kCommandEncodingVersion ||
      event_enc != canonical::kEventEncodingVersion || state_enc != kStateEncodingVersion)
    return fail(ReadStatus::Unsupported, "contract or encoding version");
  if (!(r.u8(durability) && r.u8(idempotency) && r.u16(reserved) && r.u32(count) && r.u64(dedup) && r.u64(sources) &&
        r.u64(window) && r.u64(m.config.first_order_id) && r.u16(engine_len) && get_text(r, engine_len, m.engine)) ||
      r.remaining() != 0 || reserved != 0)
    return fail(ReadStatus::Invalid, "malformed CONFIG");
  m.run_id = header_.run_id;
  m.venue_id = header_.venue_id;
  m.durability = static_cast<DurabilityMode>(durability);
  m.config.idempotency = static_cast<IdempotencyMode>(idempotency);
  m.config.dedup_capacity = dedup;
  m.config.max_sources = sources;
  m.config.retry_window = window;
  // `count` is untrusted: no reserve(), so memory grows only with real records.
  for (std::uint32_t i = 0; i < count; ++i) {
    if (const ReadStatus s = frame_or_cut(f); s != ReadStatus::Ok) return s;
    InstrumentSpec spec;
    if (f.type != RecordType::Instrument || !decode_instrument(f.body, spec))
      return fail(ReadStatus::Invalid, "malformed INSTRUMENT");
    m.instruments.push_back(std::move(spec));
  }
  if (const char* p = meta_problem(m)) return fail(ReadStatus::Invalid, p);
  meta_ = std::move(m);
  accept_position();
  return ReadStatus::Ok;
}

ReadStatus ChunkReader::read_txn_part(const Frame& f, std::uint32_t part, Transaction& out) {
  ByteReader r(f.body);
  Seq ingress = 0, first_event = 0;
  std::uint32_t count = 0, index = 0;
  if (!(r.u64(ingress) && r.u64(first_event) && r.u32(count) && r.u32(index)))
    return fail(ReadStatus::Invalid, "TXN too short");
  if (ingress != next_ingress_) return fail(ReadStatus::Invalid, "command sequence gap or repeat");
  if (index != part) return fail(ReadStatus::Invalid, "transaction part out of order");
  if (next_event_ == 0) next_event_ = first_event;
  if (first_event == 0 || first_event != next_event_) return fail(ReadStatus::Invalid, "event sequence gap or repeat");
  const bool last = f.flags == kFlagLast;
  if (count == 0 || count > part_capacity(part) || (!last && count != part_capacity(part)))
    return fail(ReadStatus::Invalid, "event count");
  if (part == 0 && !canonical::decode(r, out.command)) return fail(ReadStatus::Invalid, "command cut short");
  if (r.remaining() != count * kEventBytes) return fail(ReadStatus::Invalid, "TXN length");
  for (std::uint32_t i = 0; i < count; ++i) {
    Event e;
    if (!canonical::decode(r, e)) return fail(ReadStatus::Invalid, "event the venue cannot emit");
    if (e.event_seq != next_event_ || e.ingress_seq != ingress) return fail(ReadStatus::Invalid, "event numbering");
    ++next_event_;
    out.events.push_back(e);
  }
  if (JournalEncoder::txn_bytes(out.events.size()) > kMaxTxnBytes)
    return fail(ReadStatus::Invalid, "transaction over the size limit");
  return ReadStatus::Ok;
}

ReadStatus ChunkReader::next(Transaction& out) {
  out.events.clear();
  Frame f;
  for (std::uint32_t part = 0;;) {
    const ReadStatus s = frame(f);
    if (s == ReadStatus::End && part > 0) return fail(ReadStatus::CutOff, "transaction without its last part");
    if (s != ReadStatus::Ok) return s;
    if (closed_) return fail(ReadStatus::Invalid, "record after CLOSE");

    if (f.type == RecordType::Txn) {
      if (const ReadStatus t = read_txn_part(f, part, out); t != ReadStatus::Ok) return t;
      ++part;
      if (f.flags != kFlagLast) continue;
      out.ingress_seq = next_ingress_++;
      accept_position();
      return ReadStatus::Ok;
    }
    if (part > 0) return fail(ReadStatus::Invalid, "record inside a transaction");

    ByteReader r(f.body);
    if (f.type == RecordType::DurableMark) {
      std::uint64_t record = 0, ingress = 0, offset = 0;
      if (!(r.u64(record) && r.u64(ingress) && r.u64(offset)) || r.remaining() != 0 || record != f.record_seq - 1 ||
          ingress != next_ingress_ - 1 || offset != good_end_)
        return fail(ReadStatus::Invalid, "DURABLE_MARK does not describe its position");
      proven_end_ = offset;
    } else if (f.type == RecordType::Close) {
      std::uint64_t ingress = 0, event = 0;
      if (!(r.u64(ingress) && r.u64(event)) || r.remaining() != 0 || ingress != next_ingress_ - 1 ||
          (next_event_ != 0 && event != next_event_ - 1))
        return fail(ReadStatus::Invalid, "CLOSE does not match the chunk");
      next_event_ = event + 1;
      closed_ = true;
      const auto crc_at = bytes_.subspan(kFileHeaderBytes + frames_.position() - f.body.size() - 4, 4);
      ByteReader c(crc_at);
      if (!c.u32(close_crc_)) return fail(ReadStatus::Invalid, "CLOSE checksum");
      proven_end_ = kFileHeaderBytes + frames_.position();  // CLOSE is written only after a sync
    } else {
      return fail(ReadStatus::Invalid, "record type not allowed here");
    }
    accept_position();
  }
}

}  // namespace agora::replay
