#pragma once
// Writing a journal to a directory, and recovering one after a crash.
// Decisions: docs/adr/0010-journal-and-recovery.md. Rules R1-R7 and the crash
// table: docs/design/m3-journal-replay-draft.md, sections 3 and 4.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "agora/replay/directory.hpp"
#include "agora/replay/journal_format.hpp"

namespace agora::replay {

enum class JournalError : std::uint8_t {
  None = 0,
  Io,                // an operation failed; the writer is stopped for good
  Stopped,           // used after a failure or close()
  Exists,            // create(): the directory already holds a journal or snapshots
  NoJournal,         // recovery: no chunk found
  BadMeta,           // see meta_problem(); or Memory mode, which writes no file
  Rejected,          // events out of order: a caller or engine defect
  Corrupt,           // damage in, or content missing from, what was proven durable (R1, R5, R7)
  UnprovenDamage,    // damage a crash may or may not explain (R4); see RecoverOptions
  MissingCommitted,  // readable, but shorter than the caller knows was acknowledged
  Unsupported,       // written by another format or contract version (R6)
  EngineFailed,      // the exchange threw or could not be rebuilt
  Diverged,          // replay produced other events than recorded
};
std::string_view to_string(JournalError e) noexcept;

std::string chunk_name(std::uint32_t index);  // "chunk-00000001.agj"
std::string snapshot_name(Seq covered);       // "snap-00000000000000000042.ags"
// Snapshots in a directory listing: the last command each covers, newest first.
std::vector<Seq> snapshots_in(const std::vector<std::string>& names);

// Creates a file that has its final name only once it is complete and synced.
[[nodiscard]] bool write_file(Directory& dir, const std::string& name, std::span<const std::uint8_t> bytes);

struct WriterOptions {
  // A chunk is closed before the transaction that would take it past this
  // size. One transaction never spans chunks, so a chunk can be larger.
  std::uint64_t chunk_target = std::uint64_t{256} << 20;
};

struct RecoverReport;

class JournalWriter {
 public:
  static std::unique_ptr<JournalWriter> create(Directory& dir, JournalMeta meta, WriterOptions opt, JournalError& err);
  // Continues a journal that recover() returned without error.
  static std::unique_ptr<JournalWriter> resume(Directory& dir, const RecoverReport& r, WriterOptions opt,
                                               JournalError& err);

  // Buffers one transaction. It is not safe until commit() succeeds.
  [[nodiscard]] JournalError append(const Command& cmd, Seq ingress, std::span<const Event> events);
  // Hands the buffer to the OS and, in BatchFsync mode or if asked, syncs it.
  [[nodiscard]] JournalError commit(bool force_sync = false);
  // Commits, syncs in every mode, and marks the chunk complete.
  [[nodiscard]] JournalError close();

  std::size_t pending_bytes() const noexcept { return buffer_.size(); }
  bool stopped() const noexcept { return stopped_; }

 private:
  JournalWriter(Directory& dir, JournalMeta meta, WriterOptions opt)
      : dir_(dir), encoder_(std::move(meta)), opt_(opt) {}
  JournalError stop(JournalError e) noexcept {
    stopped_ = true;
    return e;
  }
  template <class Step>
  JournalError guarded(Step step) noexcept;
  bool flush(bool sync);
  bool finish_chunk();
  bool start_chunk();

  Directory& dir_;
  JournalEncoder encoder_;
  WriterOptions opt_;
  std::unique_ptr<AppendFile> file_;
  Bytes buffer_;
  bool mark_due_ = false;  // everything in the file is synced, and no record says so yet
  bool chunk_has_txn_ = false;
  bool stopped_ = false;
};

struct RecoverOptions {
  // Discard UnprovenDamage (saved aside first). An operator's decision: the
  // damage may hide commands that were acknowledged.
  bool discard_unproven = false;
  // The last command the caller knows was acknowledged as durable; 0 if
  // unknown. The file alone cannot prove its own last batch, so without this
  // a cleanly cut-off final batch looks like an ordinary crash.
  Seq require_ingress = 0;
  // Start from the newest usable snapshot. Faster, but the commands it covers
  // are then not replayed, so a changed engine goes unnoticed there.
  bool use_snapshot = false;
};

struct RecoverReport {
  JournalError error = JournalError::None;
  std::string detail;       // why, in words; also set when a tail was cut
  std::string chunk;        // the chunk concerned
  std::uint64_t offset = 0; // where its good data ends
  std::uint64_t cut_bytes = 0;
  std::uint64_t proven = 0; // the chunk itself proves that data before this offset was synced
  JournalMeta meta;
  std::uint32_t chunks = 0;
  bool closed = false;      // the last chunk ended with CLOSE
  Seq last_ingress = 0;
  Seq last_event = 0;
  JournalEncoder::Resume resume{};
  // Set by JournaledExchange::open():
  Seq snapshot = 0;              // the snapshot used covers commands up to this one; 0 if none
  std::string snapshots_refused;  // unusable ones that were passed over, and why
};

// Read-only: what recover() would find. Changes nothing.
RecoverReport inspect(Directory& dir, const RecoverOptions& opt = {});
// Also repairs: saves and cuts an unfinished tail, deletes leftover temporary
// files, and writes again and syncs what was kept but not proven durable,
// because it may so far exist only in the OS cache.
RecoverReport recover(Directory& dir, const RecoverOptions& opt = {});

// The transactions after command `after` of a journal that inspect() or
// recover() accepted.
class JournalSource {
 public:
  JournalSource(Directory& dir, std::uint32_t chunks, Seq after = 0) : dir_(dir), chunks_(chunks), after_(after) {}
  [[nodiscard]] ReadStatus next(Transaction& out);

 private:
  Directory& dir_;
  std::uint32_t chunks_;
  Seq after_;
  std::uint32_t index_ = 0;
  Bytes bytes_;
  std::unique_ptr<ChunkReader> reader_;
};

}  // namespace agora::replay
