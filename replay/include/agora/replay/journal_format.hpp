#pragma once
// Journal chunk format, version 1: what one chunk file contains, encoded to
// and decoded from memory. No file access here.
// Design: docs/design/m3-journal-replay-draft.md, sections 1 and 2.
//
//   chunk = FileHeader, CONFIG, INSTRUMENT*, (DURABLE_MARK | transaction)*, CLOSE?
//
// A transaction is one command with every event it produced, split over as
// many TXN records as needed; the last one carries the LAST flag.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "agora/core/command.hpp"
#include "agora/core/event.hpp"
#include "agora/core/instrument.hpp"
#include "agora/replay/frame.hpp"
#include "agora/venue/exchange_state.hpp"

namespace agora::replay {

using Bytes = std::vector<std::uint8_t>;

// Sizes are u64 on disk and std::size_t in memory.
static_assert(sizeof(std::size_t) == sizeof(std::uint64_t), "the journal supports 64-bit hosts only");

inline constexpr std::uint16_t kFormatVersion = 1;
inline constexpr std::uint16_t kStateEncodingVersion = 1;
// Bump on ANY change in which events a command produces, an appended reject
// reason included: a journal from other semantics must not be replay-verified.
inline constexpr std::uint16_t kContractVersion = 1;

inline constexpr std::size_t kFileHeaderBytes = 64;
inline constexpr std::size_t kTxnPrefixBytes = 24;
inline constexpr std::uint64_t kMaxTxnBytes = std::uint64_t{1} << 30;

enum class FileKind : std::uint8_t { Journal, Snapshot };

// What was promised when a result was released; see section 3 of the design.
enum class DurabilityMode : std::uint8_t { Memory = 1, Buffered = 2, BatchFsync = 3 };
constexpr bool is_valid(DurabilityMode m) noexcept {
  return m == DurabilityMode::Memory || m == DurabilityMode::Buffered || m == DurabilityMode::BatchFsync;
}

struct FileHeader {
  FileKind kind = FileKind::Journal;
  std::array<std::uint8_t, 16> run_id{};
  std::uint32_t venue_id = 0;
  std::uint32_t chunk_index = 1;       // 0 in a snapshot
  std::uint64_t first_record_seq = 1;  // contiguous across chunks
  Seq first_ingress_seq = 1;           // 0 in a snapshot
  std::uint32_t prev_close_crc = 0;    // header CRC of the previous chunk's CLOSE; 0 if none
  bool operator==(const FileHeader&) const = default;
};

// Everything constant for a run, repeated at the start of each chunk.
struct JournalMeta {
  std::array<std::uint8_t, 16> run_id{};  // chosen by the caller, never generated here
  std::uint32_t venue_id = 0;
  DurabilityMode durability{};            // no default on purpose: the caller must choose
  ExchangeConfig config;
  std::string engine;                     // provenance only; replay may use any engine
  std::vector<InstrumentSpec> instruments;  // ascending id
};
// Nullptr if a journal can be created with this meta, else the reason.
const char* meta_problem(const JournalMeta& m);
// Equal bytes exactly when two chunks belong to the same run and setup.
Bytes encode_meta(const JournalMeta& m);
// The CONFIG and INSTRUMENT records that start every file. Returns the next
// record sequence number.
std::uint64_t append_configuration(const JournalMeta& m, std::uint64_t first_record_seq, Bytes& out);

struct Transaction {
  Seq ingress_seq = 0;
  Command command;
  std::vector<Event> events;
};

enum class ReadStatus : std::uint8_t {
  Ok,
  End,          // clean end
  CutOff,       // the bytes stop inside a record or before a transaction's LAST part
  Damaged,      // a checksum does not match
  Invalid,      // checksums match but the content breaks a format rule: no crash explains this
  Unsupported,  // a version or feature this build does not know
};
std::string_view to_string(ReadStatus s) noexcept;

void encode_file_header(const FileHeader& h, Bytes& out);
ReadStatus decode_file_header(std::span<const std::uint8_t> bytes, FileHeader& out);

// Produces the bytes of consecutive chunks. Calls append to `out`; the caller
// decides where the bytes go and when they are synced.
class JournalEncoder {
 public:
  // Throws std::invalid_argument if meta_problem() is not null.
  explicit JournalEncoder(JournalMeta meta);

  void begin_chunk(Bytes& out);  // the first chunk, or the next one after close_chunk()
  // False, with nothing written, if the events are not the next ones in order
  // or cannot be encoded: a caller error, so the journal must not continue.
  [[nodiscard]] bool append(const Command& cmd, Seq ingress, std::span<const Event> events, Bytes& out);
  // States that every byte of this chunk before the mark has been synced.
  void durable_mark(Bytes& out);
  void close_chunk(Bytes& out);

  // Encoded size of a transaction, for deciding when to rotate.
  static std::uint64_t txn_bytes(std::size_t event_count) noexcept;

  const JournalMeta& meta() const noexcept { return meta_; }
  std::uint32_t chunk_index() const noexcept { return chunk_index_; }
  std::uint64_t chunk_offset() const noexcept { return offset_; }
  Seq next_ingress() const noexcept { return next_ingress_; }
  Seq next_event() const noexcept { return next_event_; }

  // Continue an existing chunk (after recovery) instead of starting one.
  struct Resume {
    std::uint32_t chunk_index;
    std::uint64_t chunk_offset;
    std::uint64_t next_record_seq;
    Seq next_ingress;
    Seq next_event;
    std::uint32_t prev_close_crc;  // used if the next step is begin_chunk()
  };
  void resume(const Resume& r) noexcept;

 private:
  std::uint32_t put(RecordType type, std::uint8_t flags, const Bytes& body, Bytes& out);  // returns the header CRC

  JournalMeta meta_;
  std::uint32_t chunk_index_ = 0;
  std::uint64_t offset_ = 0;
  std::uint64_t next_record_ = 1;
  Seq next_ingress_ = 1;
  Seq next_event_ = 1;
  std::uint32_t last_close_crc_ = 0;
};

// Reads one chunk, or the records of a snapshot, held in memory. Bytes are
// untrusted.
class ChunkReader {
 public:
  explicit ChunkReader(std::span<const std::uint8_t> bytes) noexcept : bytes_(bytes), frames_({}, 1) {}

  // File header, CONFIG and INSTRUMENT records. Call once, first.
  [[nodiscard]] ReadStatus open(FileKind kind = FileKind::Journal);
  // The next transaction. On any status but Ok, `out` is unspecified and the
  // reader must not be used again; good_end() is where the good data stops.
  [[nodiscard]] ReadStatus next(Transaction& out);

  // The next raw record; snapshot files use this instead of next().
  [[nodiscard]] ReadStatus frame(Frame& f) noexcept;

  const FileHeader& header() const noexcept { return header_; }
  const JournalMeta& meta() const noexcept { return meta_; }
  // Where the record that could not be read starts (after CutOff or Damaged).
  std::uint64_t failed_at() const noexcept { return kFileHeaderBytes + frames_.position(); }
  // End of the last complete transaction, mark or CLOSE.
  std::uint64_t good_end() const noexcept { return good_end_; }
  // Offset before which the file itself proves the data was synced.
  std::uint64_t proven_end() const noexcept { return proven_end_; }
  bool closed() const noexcept { return closed_; }
  std::uint32_t close_crc() const noexcept { return close_crc_; }
  std::uint64_t next_record_seq() const noexcept { return next_record_; }
  std::uint64_t good_record_seq() const noexcept { return good_record_; }  // next_record_seq() at good_end()
  Seq next_ingress() const noexcept { return next_ingress_; }
  Seq next_event() const noexcept { return next_event_; }  // 0 until known
  // For a later chunk: event numbers continue from the previous one.
  void expect_first_event(Seq s) noexcept { next_event_ = s; }
  const char* detail() const noexcept { return detail_; }  // why the last status was not Ok

 private:
  ReadStatus fail(ReadStatus s, const char* why) noexcept {
    detail_ = why;
    return s;
  }
  void accept_position() noexcept {
    good_end_ = kFileHeaderBytes + frames_.position();
    good_record_ = next_record_;
  }
  ReadStatus read_txn_part(const Frame& f, std::uint32_t part, Transaction& out);

  std::span<const std::uint8_t> bytes_;
  FrameReader frames_;
  FileHeader header_;
  JournalMeta meta_;
  std::uint64_t good_end_ = 0;
  std::uint64_t proven_end_ = 0;
  std::uint64_t next_record_ = 1;
  std::uint64_t good_record_ = 1;
  Seq next_ingress_ = 1;
  Seq next_event_ = 0;
  bool closed_ = false;
  std::uint32_t close_crc_ = 0;
  const char* detail_ = "";
};

}  // namespace agora::replay
