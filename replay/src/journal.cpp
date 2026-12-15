#include "agora/replay/journal.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "agora/core/canonical.hpp"
#include "agora/core/crc32c.hpp"

namespace agora::replay {

namespace {
constexpr std::string_view kTmp = ".tmp";
bool is_chunk(const std::string& n) { return n.starts_with("chunk-") && n.ends_with(".agj"); }

// New file under its final name, complete and synced before the name exists.
bool write_file(Directory& dir, const std::string& name, std::span<const std::uint8_t> bytes) {
  const std::string tmp = name + std::string(kTmp);
  {
    const auto f = dir.create(tmp);
    if (!f || !f->append(bytes) || !f->sync()) return false;
  }
  return dir.publish(tmp, name);
}

bool remove_leftovers(Directory& dir, const std::vector<std::string>& names) {
  return std::all_of(names.begin(), names.end(),
                     [&](const std::string& n) { return !n.ends_with(kTmp) || dir.remove(n); });
}
}  // namespace

std::string_view to_string(JournalError e) noexcept {
  switch (e) {
    case JournalError::None: return "None";
    case JournalError::Io: return "Io";
    case JournalError::Stopped: return "Stopped";
    case JournalError::Exists: return "Exists";
    case JournalError::NoJournal: return "NoJournal";
    case JournalError::BadMeta: return "BadMeta";
    case JournalError::Rejected: return "Rejected";
    case JournalError::Corrupt: return "Corrupt";
    case JournalError::UnprovenDamage: return "UnprovenDamage";
    case JournalError::MissingCommitted: return "MissingCommitted";
    case JournalError::Unsupported: return "Unsupported";
    case JournalError::EngineFailed: return "EngineFailed";
    case JournalError::Diverged: return "Diverged";
  }
  return "?JOURNAL";
}

std::string chunk_name(std::uint32_t index) {
  char b[32];
  std::snprintf(b, sizeof b, "chunk-%08lu.agj", static_cast<unsigned long>(index));
  return b;
}

// ---- writer ----------------------------------------------------------------

std::unique_ptr<JournalWriter> JournalWriter::create(Directory& dir, JournalMeta meta, WriterOptions opt,
                                                     JournalError& err) {
  err = JournalError::BadMeta;
  if (meta.durability == DurabilityMode::Memory || meta_problem(meta) != nullptr) return nullptr;
  std::vector<std::string> names;
  err = JournalError::Io;
  if (!dir.list(names)) return nullptr;
  if (std::any_of(names.begin(), names.end(), is_chunk)) {
    err = JournalError::Exists;
    return nullptr;
  }
  // Without a chunk, a temporary file is what a crash during an earlier
  // create() left: no command can have been accepted.
  if (!remove_leftovers(dir, names)) return nullptr;
  std::unique_ptr<JournalWriter> w(new JournalWriter(dir, std::move(meta), opt));
  if (!w->start_chunk()) return nullptr;
  err = JournalError::None;
  return w;
}

std::unique_ptr<JournalWriter> JournalWriter::resume(Directory& dir, const RecoverReport& r, WriterOptions opt,
                                                     JournalError& err) {
  err = r.error;
  if (r.error != JournalError::None) return nullptr;
  std::unique_ptr<JournalWriter> w(new JournalWriter(dir, r.meta, opt));
  w->encoder_.resume(r.resume);
  err = JournalError::Io;
  if (r.closed) {
    if (!w->start_chunk()) return nullptr;
  } else {
    w->file_ = dir.open_append(chunk_name(r.resume.chunk_index));
    if (!w->file_) return nullptr;
    w->mark_due_ = true;  // recover() synced what it kept
    w->chunk_has_txn_ = true;
  }
  err = JournalError::None;
  return w;
}

bool JournalWriter::start_chunk() {
  file_.reset();
  Bytes b;
  encoder_.begin_chunk(b);
  const std::string name = chunk_name(encoder_.chunk_index());
  if (!write_file(dir_, name, b)) return false;
  file_ = dir_.open_append(name);
  mark_due_ = false;
  chunk_has_txn_ = false;
  return file_ != nullptr;
}

bool JournalWriter::flush(bool sync) {
  if (!buffer_.empty()) {
    if (!file_->append(buffer_)) return false;
    buffer_.clear();
  } else if (!sync) {
    return true;
  }
  if (sync) {
    if (!file_->sync()) return false;
    mark_due_ = true;
  }
  return true;
}

// CLOSE claims that everything before it is durable, so it may be written
// only after a sync, and needs a sync of its own.
bool JournalWriter::finish_chunk() {
  if (!flush(true)) return false;
  encoder_.close_chunk(buffer_);
  return flush(true);
}

JournalError JournalWriter::append(const Command& cmd, Seq ingress, std::span<const Event> events) {
  if (stopped_) return JournalError::Stopped;
  if (chunk_has_txn_ && encoder_.chunk_offset() + JournalEncoder::txn_bytes(events.size()) > opt_.chunk_target)
    if (!finish_chunk() || !start_chunk()) return stop(JournalError::Io);
  // The mark opens the batch AFTER the sync it reports, never the same batch.
  if (buffer_.empty() && mark_due_ && encoder_.meta().durability == DurabilityMode::BatchFsync) {
    encoder_.durable_mark(buffer_);
    mark_due_ = false;
  }
  if (!encoder_.append(cmd, ingress, events, buffer_)) return stop(JournalError::Rejected);
  chunk_has_txn_ = true;
  return JournalError::None;
}

JournalError JournalWriter::commit() {
  if (stopped_) return JournalError::Stopped;
  if (buffer_.empty()) return JournalError::None;
  if (!flush(encoder_.meta().durability == DurabilityMode::BatchFsync)) return stop(JournalError::Io);
  return JournalError::None;
}

JournalError JournalWriter::close() {
  if (stopped_) return JournalError::Stopped;
  if (!finish_chunk()) return stop(JournalError::Io);
  stopped_ = true;
  file_.reset();
  return JournalError::None;
}

// ---- recovery --------------------------------------------------------------

namespace {

struct Later {
  bool frame = false;  // an intact record exists after the damage
  bool proof = false;  // and it states that the damaged range had been synced
};

// Looks for intact records after damage. The damaged record's length cannot
// be trusted, so every offset is tried; cheap field checks come first.
Later scan_later(std::span<const std::uint8_t> file, std::uint64_t from) {
  Later found;
  for (std::uint64_t at = from; at + kFrameHeaderBytes <= file.size(); ++at) {
    const auto h = file.subspan(at, kFrameHeaderBytes);
    canonical::ByteReader r(h);
    std::uint32_t len = 0, body_crc = 0, header_crc = 0;
    std::uint8_t type = 0, flags = 0;
    std::uint16_t reserved = 0;
    std::uint64_t seq = 0;
    if (!(r.u32(len) && r.u8(type) && r.u8(flags) && r.u16(reserved) && r.u64(seq) && r.u32(body_crc) &&
          r.u32(header_crc)))
      break;
    if (reserved != 0 || len > kMaxBodyBytes || !is_valid(static_cast<RecordType>(type)) ||
        file.size() - at - kFrameHeaderBytes < len || crc32c(h.first(kFrameHeaderBytes - 4)) != header_crc)
      continue;
    const auto body = file.subspan(at + kFrameHeaderBytes, len);
    if (crc32c(body) != body_crc) continue;
    found.frame = true;
    const auto t = static_cast<RecordType>(type);
    if (t == RecordType::DurableMark || t == RecordType::Close) {
      found.proof = true;
      return found;
    }
    at += kFrameHeaderBytes + len - 1;
  }
  return found;
}

}  // namespace

RecoverReport inspect(Directory& dir, const RecoverOptions& opt) {
  RecoverReport rep;
  const auto fail = [&](JournalError e, std::string why) {
    rep.error = e;
    rep.detail = std::move(why);
    return rep;
  };
  std::vector<std::string> names;
  if (!dir.list(names)) return fail(JournalError::Io, "cannot list the directory");
  std::erase_if(names, [](const std::string& n) { return !is_chunk(n); });
  if (names.empty()) return fail(JournalError::NoJournal, "no chunk file");
  std::sort(names.begin(), names.end());

  std::uint32_t prev_crc = 0;
  std::uint64_t next_record = 1;
  Seq next_ingress = 1, next_event = 1;
  Bytes meta_bytes;
  for (std::size_t i = 0; i < names.size(); ++i) {
    const auto index = static_cast<std::uint32_t>(i + 1);
    const bool last = i + 1 == names.size();
    rep.chunk = chunk_name(index);
    rep.chunks = index;
    if (names[i] != rep.chunk) return fail(JournalError::Corrupt, "chunk missing or misnamed");
    Bytes bytes;
    if (!dir.read(rep.chunk, bytes)) return fail(JournalError::Io, "cannot read the chunk");

    // A chunk gets its name only after its header and configuration are
    // synced, so nothing in them can be excused as an unfinished write.
    ChunkReader r(bytes);
    if (const ReadStatus s = r.open(); s != ReadStatus::Ok)
      return fail(s == ReadStatus::Unsupported ? JournalError::Unsupported : JournalError::Corrupt, r.detail());
    const FileHeader& h = r.header();
    if (i == 0) {
      rep.meta = r.meta();
      meta_bytes = encode_meta(r.meta());
    } else if (encode_meta(r.meta()) != meta_bytes) {
      return fail(JournalError::Corrupt, "chunk belongs to another run or configuration");
    }
    if (h.chunk_index != index || h.prev_close_crc != prev_crc || h.first_record_seq != next_record ||
        h.first_ingress_seq != next_ingress)
      return fail(JournalError::Corrupt, "chunk does not continue the previous one");
    r.expect_first_event(next_event);

    Transaction t;
    ReadStatus s = ReadStatus::Ok;
    // Taken per accepted transaction: a half-read one also advances the reader.
    while ((s = r.next(t)) == ReadStatus::Ok) {
      next_ingress = r.next_ingress();
      next_event = r.next_event();
    }
    rep.offset = r.good_end();
    rep.closed = r.closed();

    if (!last) {
      // The next chunk is created only after this one is closed and synced.
      if (s != ReadStatus::End || !r.closed()) return fail(JournalError::Corrupt, "damage in a finished chunk");
    } else if (s != ReadStatus::End) {
      rep.cut_bytes = bytes.size() - rep.offset;
      const std::string where = std::string(r.detail()) + " at offset " + std::to_string(r.failed_at());
      if (s == ReadStatus::Invalid || r.closed()) return fail(JournalError::Corrupt, where);
      if (s == ReadStatus::Damaged) {
        const auto rest = std::span<const std::uint8_t>(bytes).subspan(r.failed_at());
        const bool zeros = std::all_of(rest.begin(), rest.end(), [](std::uint8_t b) { return b == 0; });
        if (!zeros) {
          const Later later = scan_later(bytes, r.failed_at() + 1);
          if (later.proof) return fail(JournalError::Corrupt, where + ", before a point recorded as synced");
          if (!opt.discard_unproven)
            return fail(JournalError::UnprovenDamage,
                        where + (later.frame ? ", with intact records after it" : ", not shaped like a cut-off write"));
        }
      }
      rep.detail = "unfinished tail: " + where;
    }
    next_record = r.good_record_seq();
    prev_crc = r.close_crc();
    rep.resume = {index, rep.offset, next_record, next_ingress, next_event, prev_crc};
  }
  rep.last_ingress = next_ingress - 1;
  rep.last_event = next_event - 1;
  if (rep.last_ingress < opt.require_ingress)
    return fail(JournalError::MissingCommitted, "journal ends at command " + std::to_string(rep.last_ingress) +
                                                    ", but command " + std::to_string(opt.require_ingress) +
                                                    " was acknowledged");
  return rep;
}

RecoverReport recover(Directory& dir, const RecoverOptions& opt) {
  RecoverReport rep = inspect(dir, opt);
  if (rep.error != JournalError::None) return rep;
  const auto io = [&](const char* why) {
    rep.error = JournalError::Io;
    rep.detail = why;
    return rep;
  };
  std::vector<std::string> names;
  if (!dir.list(names) || !remove_leftovers(dir, names)) return io("cannot delete temporary files");

  if (rep.cut_bytes > 0) {
    Bytes bytes;
    if (!dir.read(rep.chunk, bytes)) return io("cannot read the chunk");
    const auto tail = std::span<const std::uint8_t>(bytes).subspan(rep.offset);
    // A crash during an earlier recovery may have left this very copy; an
    // unrelated one from an earlier crash at the same offset is kept.
    const std::string base = rep.chunk + ".tail-" + std::to_string(rep.offset);
    for (int n = 1;; ++n) {
      const std::string name = base + (n == 1 ? "" : "-" + std::to_string(n)) + ".bad";
      if (std::find(names.begin(), names.end(), name) == names.end()) {
        if (!write_file(dir, name, tail)) return io("cannot save the discarded tail");
        break;
      }
      Bytes old;
      if (!dir.read(name, old)) return io("cannot read an earlier discarded tail");
      if (std::equal(old.begin(), old.end(), tail.begin(), tail.end())) break;
    }
    if (!dir.truncate(rep.chunk, rep.offset)) return io("cannot cut the tail");
  }
  const auto f = dir.open_append(rep.chunk);
  if (!f || !f->sync()) return io("cannot sync the recovered journal");
  return rep;
}

ReadStatus JournalSource::next(Transaction& out) {
  for (;;) {
    if (!reader_) {
      if (index_ == chunks_) return ReadStatus::End;
      if (!dir_.read(chunk_name(++index_), bytes_)) return ReadStatus::Damaged;
      reader_ = std::make_unique<ChunkReader>(bytes_);
      if (const ReadStatus s = reader_->open(); s != ReadStatus::Ok) return s;
    }
    const ReadStatus s = reader_->next(out);
    if (s != ReadStatus::End) return s;
    reader_.reset();
  }
}

}  // namespace agora::replay
