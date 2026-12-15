# M3 design: canonical codec, journal, snapshot, replay

> Implemented. Where this draft and ADR-0010 or the code differ (snapshot rows and manifest, leading chunks), those win.

Status: DRAFT, not implemented

- Date: 2026-12-15. Milestone: M3. Nothing here has been built, run or measured.
- Requirements: PRD §8 (FR-REP), §4 (codecs, canonical snapshot), §3 FR-EX-01/02, §11 Replay row, §12 M3 gate.
  "PRD silent" marks a choice made here, not a requirement.

## 0. Blockers in the existing API

| # | Finding | Consequence / fix |
|---|---|---|
| B1 | `Exchange` does not expose `next_exec_id_`, `next_order_id_`, its `ExchangeConfig`, or each `InstrumentSpec` | A snapshot cannot be taken from outside. Add `export_state()` |
| B2 | Idempotency state is private. In Exact mode the keys live **only** in the hash map, not in `dedup_entries_` | `export_state()` must walk `dedup_.for_each` and join key to entry |
| B3 | `Exchange` has no way to start from saved state; `first_order_id` is the only settable counter | Add `restore_state()` on a fresh exchange |
| B4 | `add_instrument` may be called after commands were processed, but it has no ingress sequence | Replay could not tell whether a command saw `UnknownInstrument`. The journaled wrapper fixes instruments before command 1 (Q4) |
| B5 | `canonical.hpp` only writes: no `ByteReader`, no decoder, no command encoding or version | Add them in `core/` |
| B6 | `Command`/`Event` lack PRD §4 `schema_version`, `run_id`, `venue_id`, `causation_event_id`, `flags` | The first three go in file metadata (constant per run). The last two have no V1 producer: omitted, declared |
| B7 | `InstrumentSpec::symbol` has no length bound | Journal creation refuses symbols over 255 bytes |
| B8 | `EventAuditor` can only start from an empty venue | It audits full replays; tail replays are checked by comparison |
| B9 | `process()` mutates before anything could be persisted and may throw `logic_error` midway | The wrapper must stop permanently after any throw or I/O error (§3) |

**Not a blocker:** books *can* restore order ids. `Book::submit` takes the id from its caller, so submitting each
saved order as GTC in FIFO order, with a scratch `EventEmitter`, rebuilds the book. `BookSnapshot` alone is not
enough for a venue snapshot: it has no counters, session or idempotency state.

## 1. What is journaled, and what a snapshot holds

**Decision: journal every command together with all the events it produced, as one transaction.** "Every" includes
rejected, duplicate and malformed commands, because each consumes an ingress sequence and most consume an
idempotency key.

- *Commands suffice to rebuild state.* `process()` depends only on config, instruments, prior state and the
  command: no clock, randomness, thread or pointer order reaches an event. Same start + same commands = same events.
- *Events are stored so replay can be checked.* PRD §2 asks for a "journal for authoritative events" and FR-REP for
  full-stream verification with a first-divergence diagnostic. With commands only, a changed engine would replay
  to a different answer and nothing would notice.
- *Events alone do not suffice:* they omit what idempotency must remember (a rejected command's payload).
- *One transaction, not two streams,* so no crash can leave a durable command without its events.

Cost: about 327 bytes for a GTC order that rests (2 events). Commands-only would be about 101 bytes (Q1).

**Decoder rule.** Commands round-trip **raw**: invalid enum bytes and fields unused by the type are preserved, not
rejected. The venue answers malformed commands with specific reasons, and for invalid types `same_payload`
compares every field, so normalising would change replay. Event decoding is strict, since only we write events.

### Complete snapshot state (`ExchangeState`)

| Group | Contents | Canonical order / restore check |
|---|---|---|
| Config | mode, `dedup_capacity`, `max_sources`, `retry_window`, `first_order_id` | passes `check_config`; equals the journal's |
| Instruments | every `InstrumentSpec` field, including metadata and symbol | ascending id; passes `validate` and `Book::supports` |
| Counters | next ingress, event, execution and order ids | order id ≥ `first_order_id` |
| Session | per instrument | valid enum; Closed implies an empty book |
| Book | per order: side, price, id, source, remaining qty | bids then asks, best price first, FIFO within a price |
| Idempotency, Exact | per entry: source, client id, original ingress, and the 9 payload fields of `DedupEntry` | ascending original ingress (equals insertion order); unique keys; count ≤ capacity |
| Idempotency, Sequenced | per source: ring contents, same row format | ascending source, then oldest to newest; ids and ingress strictly increase; 1 to `retry_window` rows per source; sources ≤ `max_sources` |

- Sequenced's high-water mark H is not stored: `seq_record` always sets it to the newest ring id, and a known
  source always has at least one entry.
- Deliberately excluded, because they cannot affect an event: pool slot numbers, generations and free-list order,
  hash-table layout, level-index internals, ring phase, source registration order. Logical time is not retained by
  the venue either (A9).
- Restore also checks: order ids unique across the run and in `[first_order_id, next_order_id)`; prices in band;
  quantity in `[1, max_order_qty]`; count ≤ capacity; best bid < best ask; original ingress < next ingress.
  It checks **before** submitting anything: a crossed input would otherwise trade silently. Afterwards it
  requires `check_invariants()` empty and `book.snapshot()` equal to the input.
- Capture refuses (fails closed) if `check_invariants()` reports a problem. Otherwise a drifted level aggregate
  would be silently repaired by restoring.

**Equality means:** for the same command range, (a) identical events, field by field, and (b) byte-identical
encoded `ExchangeState`. The hash is only a quick check (PRD §4: compare full state, not only the hash).

## 2. File format, version 1

**Layout.** A journal is a directory of chunk files `chunk-00000001.agj`, ... plus `snap-<ingress, 20 digits>.ags`.
The PRD requires "append-only chunks" but is silent on files versus directory (Q3). Both use the same framing.

**Rules.** Little-endian, field by field, no padding (PRD §4). Reserved bytes must be zero. Sizes are `u64` on disk
and must fit the host's `size_t`. Checksum: **CRC-32C** (PRD silent on algorithm). It guarantees detection of any
single burst up to 32 bits, which FNV-1a does not; a table version needs no dependency. Check value:
`"123456789"` gives `0xE3069283`. It detects corruption, not tampering (FR-REP).

### File header (64 bytes)

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 8 | magic | `AGORAJNL` or `AGORASNP` |
| 8 | 2 | format_version | 1 |
| 10 | 2 | header_len | 64 |
| 12 | 4 | required_features | 0; any unknown bit means refuse |
| 16 | 16 | run_id | opaque, supplied by the caller, never generated here |
| 32 | 4 | venue_id | |
| 36 | 4 | chunk_index | from 1; 0 in a snapshot |
| 40 | 8 | first_record_seq | contiguous across chunks; 1 in a snapshot |
| 48 | 8 | first_ingress_seq | first one this chunk may hold; 0 in a snapshot |
| 56 | 4 | prev_close_crc | header CRC of the previous chunk's CLOSE record; 0 if none |
| 60 | 4 | header_crc | CRC-32C of bytes 0-59 |

### Record frame (24-byte header, then body)

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 4 | body_len | ≤ 1,048,576; checked before any read or allocation |
| 4 | 1 | type | table below |
| 5 | 1 | flags | bit 0 = LAST (TXN only); others zero |
| 6 | 2 | reserved | 0 |
| 8 | 8 | record_seq | previous + 1, exactly |
| 16 | 4 | body_crc | CRC-32C of the body |
| 20 | 4 | header_crc | CRC-32C of bytes 0-19 |
| 24 | n | body | |

The header has its own CRC because a damaged length must not be mistaken for a truncated record (§4). An all-zero
header is invalid: CRC-32C of 20 zero bytes is `0xBCC5563E`.

### Record types

| Type | Name | Body (offset: field) |
|---:|---|---|
| 1 | CONFIG | 0 u16 contract_version; 2 u16 command_encoding; 4 u16 event_encoding; 6 u16 state_encoding; 8 u8 durability_mode; 9 u8 idempotency_mode; 10 u16 reserved; 12 u32 instrument_count; 16 u64 dedup_capacity; 24 u64 max_sources; 32 u64 retry_window; 40 u64 first_order_id; 48 u16 engine_len; 50 engine name (provenance only, ≤ 255) |
| 2 | INSTRUMENT | 0 u32 id; 4 i64 min_price; 12 i64 max_price; 20 i64 max_order_qty; 28 i64 tick_value_nanos; 36 i64 lot_size; 44 i64 market_collar_ticks; 52 u32 max_resting_orders; 56 u8 initial_session; 57 u8 symbol_len; 58 symbol |
| 3 | TXN | 0 u64 ingress_seq; 8 u64 first_event_seq; 16 u32 event_count (here); 20 u32 part_index; 24 command (part 0 only); then events |
| 4 | DURABLE_MARK | 0 u64 record_seq; 8 u64 ingress_seq; 16 u64 chunk offset: everything before this offset was synced |
| 5 | CLOSE | 0 u64 last_ingress_seq; 8 u64 last_event_seq |
| 16 | SNAP_ROWS | 0 u8 section; 1 3 bytes reserved; 4 u32 instrument (or 0); 8 u32 row_count; 12 rows |
| 17 | SNAP_MANIFEST | 0 u64 covered_ingress; 8 u64 covered_event_seq; 16 u64 next_exec_id; 24 u64 next_order_id; 32 u64 journal_record_seq; 40 u32 chunk_index; 44 u32 reserved; 48 u64 chunk offset; 56 u64 total_rows; 64 u64 state_hash |

- Every chunk, and every snapshot, starts with CONFIG and its INSTRUMENT records, so each is self-describing.
- **Command, encoding 1 (53 bytes):** 0 u8 type; 1 u32 instrument; 5 u32 source; 9 u64 client_cmd_id; 17 i64 time;
  25 u8 side; 26 u8 order_type; 27 u8 tif; 28 i64 price; 36 i64 qty; 44 u64 order_id; 52 u8 session.
- **Event, encoding 1 (113 bytes):** exactly today's `canonical::encode(Event)`, so existing golden hashes still hold.
- **SNAP_ROWS sections:** 1 venue (21 B: u32 id, u8 session, u64 bid orders, u64 ask orders); 2 order (29 B: u8 side,
  i64 price, u64 id, u32 source, i64 qty); 3 Exact entry and 4 Sequenced entry (53 B: u32 source, u64 client id,
  u64 original ingress, u32 instrument, u8 type, side, order_type, tif, i64 price, i64 qty, u64 order_id, u8 session).
- `state_hash` is FNV-1a 64 over: state_encoding; the idempotency fields and `first_order_id` of CONFIG; INSTRUMENT
  bodies; all rows; the four counters. It excludes engine name, durability mode and journal position.

**Size limits.** One command can emit up to `2 × max_resting_orders + 2` events (a sweep that fills every maker), so
a transaction may exceed 1 MiB. It is split into parts (9,278 events in part 0, 9,279 after), with LAST on the final
one. Creation refuses any instrument whose worst case exceeds 1 GiB, about 4.75 M resting orders. A chunk rotates
when the next transaction would pass its target size (default 256 MiB); a transaction never spans chunks. These
numbers are PRD silent.

## 3. Durability: what "committed" means

A transaction is **complete** when every part through LAST is valid. It is **committed** when it is complete and a
sync covering it has returned success. Only a committed transaction may be acknowledged as durable.

| Mode (FR-REP) | Events released | Survives process crash | Survives OS crash or power loss |
|---|---|---|---|
| memory-only | at once, labelled `Volatile` | no | no |
| buffered | after the OS accepts the write, labelled `Buffered` | yes | **not promised** |
| batch-fsync | after the sync succeeds, labelled `Durable` | yes | yes, if the OS and device honour the flush |

**Order in batch-fsync:** process in memory, encode, append the batch, sync, *then* release the batch's events.
Nothing is released early, including rejections and `DuplicateAck`. A batch ends at N commands, at B bytes, or on
an explicit `commit()`. There is no timer: wall-clock time must not enter this layer.

**Proof of durability in the file.** After a successful sync, the *next* batch starts with a DURABLE_MARK for it.
Clean close and rotation sync the data, append CLOSE, and sync again (in buffered mode too), so a valid CLOSE
proves the whole chunk. A mark cannot cover its own batch: **the last batch before a crash is always unproven**,
even though it may have been acknowledged. §4 is built around this limit.

**Platform facts (documentation checked 2026-12-15) and what we do:**

| | Linux | Windows |
|---|---|---|
| Data sync | `fdatasync`; also flushes the metadata needed to read the data, such as size | `FlushFileBuffers` (needs `GENERIC_WRITE`): writes the file's buffered data to the device |
| Name of a new file | `fsync` of the file does not cover its directory entry: also `fsync` the directory | No documented directory-sync equivalent found; use `MoveFileExW(MOVEFILE_WRITE_THROUGH)`, which returns once the move is on disk |
| Rename | atomic replacement per POSIX | the page does **not** promise atomicity; we never rename over an existing file, so we do not rely on it |
| Not covered | a device or filesystem that ignores flushes; old kernels that do not flush disk caches | same; the FlushFileBuffers page makes no explicit promise about the drive's own cache |

- macOS (a PRD §2 target) needs `fcntl(F_FULLFSYNC)`; plain `fsync` there does not force the drive cache. Not checked
  against documentation in this draft.
- We therefore claim "durable to the extent the OS flush is honoured by this storage", recorded with each result
  (FR-PERF asks for "mode, sync boundary and storage disclosed"). Power loss is simulated in tests, never tested.

**Failure is final.** Any failed write or sync (including disk full), or any throw from `process()`, poisons the
writer: no more commands, no more acknowledgements (FR-REP "stops new durable acknowledgment"). A failed sync is
**not retried**: the man page gives no retry guarantee, and the OS may already have dropped the unwritten data.
The in-memory exchange is then ahead of the journal, so the only way on is to reopen and recover.

**Client view.** After a crash a client retries anything unacknowledged. If it was durable, the rebuilt idempotency
state answers `DuplicateAck`; if it was lost, it executes as new. At-most-once holds in both modes. In Sequenced mode
a retry older than the window gets `StaleClientId`, as today.

## 4. Recovery rules

**Proven boundary P:** the furthest position shown durable by any of: a valid DURABLE_MARK; a valid CLOSE; the
existence of a later chunk (the previous one must then be complete); a valid snapshot manifest (a snapshot is only
finalised after the journal is synced through its position). At the first bad record the scanner searches forward for
any later valid frame, so that marks beyond the damage are still found.

| Case | Found | Verdict | Action |
|---|---|---|---|
| R1 | Damage or missing bytes before P | corrupt committed | **Fail closed. No override** |
| R2 | At or after P, and the rest of the file is: under 24 bytes, or a valid frame header whose body runs past EOF, or all zeros | torn tail | Recover: cut at the start of that transaction, report |
| R3 | At or after P, ends on a clean frame but without LAST | torn tail | As R2, back to part 0 |
| R4 | At or after P, any other damage (bad CRC on a full-length record, or valid frames after the damage) | unproven | **Fail closed**; explicit operator override may discard (Q2) |
| R5 | CRCs valid but sequence gap or repeat, unknown type, bad length, nonzero reserved, bad event field | corrupt, or a writer bug | Fail closed. No override: a torn write cannot cause it |
| R6 | Unknown version or required feature | unsupported | Refuse, with a different code from corruption |
| R7 | Missing chunk, wrong run_id or `prev_close_crc` | corrupt set | Fail closed, unless the snapshot in use covers every missing *leading* chunk |

- **Honest limit.** If the last acknowledged batch is cleanly cut off afterwards (R2), the file looks exactly like a
  crash before the sync, and no file-only rule can tell them apart. So R2 is never silent: the discarded bytes are
  first copied to `<chunk>.tail-<offset>.bad` and synced, and the result gives offset, byte count and last
  ingress. `RecoverOptions::require_ingress` lets a caller who knows the last acknowledged command fail closed.
- R4 also catches a legitimate power-loss shape: a full-length record with some pages never written. Failing closed
  there is inconvenient but never loses an acknowledged command without a decision.
- Before accepting new commands, recovery **syncs the retained records** and appends a DURABLE_MARK. Records read
  back after a process crash may exist only in the OS cache; a `DuplicateAck` must not rest on them.
- Read-only `--verify` never modifies files; only opening for append truncates, under an exclusive directory lock.

### Crash at each stage

| Stage | On disk | After recovery |
|---|---|---|
| A1 before or during `process()` | nothing new | command absent; never acknowledged; retry executes it |
| A2 partway through the append | partial frame or parts | R2/R3: cut. R4 if pages landed out of order |
| A3 appended, not synced | any subset of the batch | complete transactions are kept, though never acknowledged; retry gets `DuplicateAck` |
| A4 synced, not released | whole batch | kept; retry gets `DuplicateAck` |
| A5 released | whole batch | kept |
| A6 rotation, before or after CLOSE | old chunk complete, no successor | reopen; add CLOSE if missing; create the next chunk |
| A7 creating a chunk | `.tmp` file only (written, synced, then renamed) | ignored and deleted; a visible chunk always has a full header |
| A8 during recovery itself | `.bad` copy, maybe before truncation | rerun gives the same result (idempotent) |
| S1 writing a snapshot | `.tmp`, perhaps no manifest | ignored and deleted |
| S2 synced, not renamed | complete `.tmp` | ignored: only the final name counts |
| S3 renamed, directory not synced | old or new name | either the snapshot is there and valid, or it is absent; the journal suffices |

**Snapshot write order:** sync the journal through S; write CONFIG, INSTRUMENTs and rows to `.tmp`; append
SNAP_MANIFEST **last**; sync; rename; sync the directory. FR-REP asks for an "atomically finalized manifest". Keeping
it in the same file leaves one atomic step and no data-without-manifest state. The covered range is ingress
`[1, covered_ingress]`.

**Invalid snapshot:** if named explicitly, error. If chosen automatically, try the next older one, then full replay,
and report the skip. The journal is the authority; a snapshot only saves time. A valid snapshot that covers
*more* than the journal holds means committed records are missing: R1.

## 5. Versioning and compatibility

| Version | Bump when | Reader behaviour |
|---|---|---|
| `format_version` | header, framing or record layout changes | refuse unknown |
| `required_features` | an addition old readers must not ignore | refuse unknown bits |
| `command_` / `event_` / `state_encoding` | any byte of that encoding changes | refuse unknown; keep old decoders while fixtures exist |
| `contract_version` | any change in which events a command produces, **including an appended reject reason** | may inspect; must refuse to replay-verify under different semantics |

- Files are never upgraded in place. Conversion writes a new file and keeps the original.
- Unknown record types are errors, not skipped: skipping could hide a state change.
- ADR-0009 appended `StaleClientId` without a bump. That was safe with no persisted data; from M3 it needs a
  `contract_version` bump. The event encoding and golden hashes stay unchanged.
- One small version-1 fixture per file type is committed and must keep decoding.
- FR-REP limits exactness to the "declared contract/version/platform". Cross-platform byte equality is intended but
  unverified until CI (Linux) has passed; macOS has no run planned (A3).

## 6. Test plan

The PRD §12 gate is "crash, corruption, truncation and exact replay checks"; FR-REP and §11 (Replay row) add detail;
IMPLEMENTATION_STATUS adds round-trip fuzz. Engines: ref, pool_sparse, pool_dense, pool_hashed, each in Exact and
Sequenced mode.

| Gate | Test | Pass condition |
|---|---|---|
| Round-trip fuzz (status M3 row) | Random commands (including raw invalid enums), events, configs, states; int64/uint64 extremes | decode(encode(x)) == x, encode(decode(b)) == b; golden bytes for one of each |
| Malformed input (§11 nonfunctional "bounded input") | Random bytes, mutated valid files, lengths of 0, max, max+1, 2^32-1 | typed error with offset; no crash, over-read or allocation above the limit. ASan/UBSan in the new Linux CI (`ci.yml`, no result seen yet); unavailable on this machine (A2) |
| Corrupt committed records | Small multi-chunk journal: **every** single-bit flip; zeroed, duplicated, swapped and deleted records; missing, swapped and foreign chunks | result equals the table in §4 for that position; never a wrong state, never a silent drop. This is the published corruption matrix |
| Truncated tail | Cut at **every** byte length, with and without proof beyond the cut | R1 before P; otherwise the longest complete prefix, and the report is correct |
| Interruption / crash between stages | Fake file layer records writes, syncs and renames, crashes after each, and builds images that keep all synced data plus arbitrary subsets of unsynced 512-byte sectors, zeros and lengths | recovered commands ⊇ acknowledged commands, and a prefix of those submitted; or fail closed as R4. Never less. Plus a child-process kill test on real files |
| Persistence error (FR-REP) | Injected ENOSPC, short write, failed sync at every call | no acknowledgement afterwards; reopening recovers |
| Duplicate delivery | (a) client retries before and after recovery; (b) a journal record appearing twice | (a) `DuplicateAck` with the original `ref_seq`; (b) R5 |
| Exact replay, every engine | Oracle seeds: journal with one engine, replay with all four | every event equal; final states byte-equal; first divergence reported by index, ingress and both events |
| Snapshot + tail (§11 "multiple sequences") | Snapshot at 0, 1, random points and the end; with Closed sessions, full books, a full Exact table, wrapped and full Sequenced rings; restore into every engine | tail events and final state equal full replay; export(restore(s)) == s |
| Invalid snapshot state | Break each restore check in §1 in turn, with valid CRCs | specific `RestoreError`; nothing traded or registered |

The random flow must add retries *across* the snapshot point, or lost idempotency state could go unnoticed.

**Suggested mutants** (each must be caught): (1) release before sync; (2) ignore a sync error; (3) DURABLE_MARK written
for the current batch; (4) treat a bad header CRC as a torn tail; (5) skip `body_len` in the CRC; (6) accept a
repeated `record_seq`; (7) drop LAST handling; (8) truncate without saving the tail; (9) restore orders in reverse
FIFO; (10) omit `next_exec_id`; (11) omit rejected commands' idempotency entries; (12) restore a wrapped ring
newest first; (13) normalise invalid enum bytes; (14) skip the sync of retained records after recovery;
(15) rename the snapshot before syncing it; (16) verify only hashes or event counts.

## 7. Modules, interfaces and order of work

Dependencies: `core` ← `venue` ← `replay`. Platform calls live in two `.cpp` files behind `FileSystem`. This is the
first platform-specific code in the project, so ADR-0001's "avoids platform APIs" statement needs an amendment.

```cpp
// core/canonical.hpp (additions)
inline constexpr std::uint16_t kCommandEncodingVersion = 1;
class ByteReader;  // over std::span; each read returns false on underflow, never over-reads
void encode(const Command&, ByteWriter&);
[[nodiscard]] bool decode(ByteReader&, Command&);      // raw: accepts any enum byte
[[nodiscard]] bool decode(ByteReader&, Event&);        // strict
// core/crc32c.hpp
std::uint32_t crc32c(std::span<const std::uint8_t>, std::uint32_t prior = 0) noexcept;

// venue/exchange_state.hpp, and Exchange<Book> members
struct ExchangeState;                                  // §1 table, no pointers
enum class RestoreError : std::uint8_t;
std::optional<ExchangeState> export_state() const;     // nullopt if invariants fail
[[nodiscard]] RestoreError restore_state(const ExchangeState&);  // fresh exchange only

// replay/file_system.hpp: real (Win32, POSIX) and fault-injecting implementations
class AppendFile { public: virtual IoStatus append(std::span<const std::uint8_t>) = 0;
                           virtual IoStatus sync() = 0; virtual ~AppendFile() = default; };
class FileSystem;  // create_temp, finalize (sync + rename + directory sync), open, truncate, lock, list

// replay/journal.hpp
enum class DurabilityMode : std::uint8_t { Memory = 1, Buffered = 2, BatchFsync = 3 };
enum class JournalError : std::uint8_t { None, Io, Corrupt, UnprovenDamage, Unsupported, Config, Capacity, Divergence };
class JournalWriter { public: JournalError append(const Command&, std::span<const Event>);
                              JournalError commit(); JournalError close();
                              Seq durable_ingress() const noexcept; };
class JournalReader { public: JournalError next(Transaction&); Position position() const; };
RecoverResult recover(FileSystem&, const Path&, const RecoverOptions&);

// replay/snapshot.hpp
JournalError write_snapshot(FileSystem&, const Path&, const ExchangeState&, const Position&);
JournalError read_snapshot(FileSystem&, const Path&, ExchangeState&, SnapshotManifest&);

// replay/journaled_exchange.hpp, replay/replayer.hpp
template <OrderBook Book> class JournaledExchange {   // instruments fixed at creation
 public: JournalError submit(const Command&);          // events held, not returned
         JournalError commit(std::vector<Event>& released, AckLevel& level); };
template <OrderBook Book> ReplayReport replay_verify(JournalReader&, Exchange<Book>&);
```

`Exchange::process` is unchanged, so existing benchmarks and the "core submit" boundary (PRD §9) are unaffected.

**Commits** (each builds, passes all tests and includes its own tests):
1. `ByteReader`, command codec, event decoder, golden bytes, round-trip and malformed fuzz.
2. CRC-32C with known vectors, frame reader and writer, size limits.
3. `ExchangeState`, `export_state`, `restore_state`; restore equality on every engine, with no files involved.
4. File header, CONFIG, INSTRUMENT, TXN; in-memory journal; `replay_verify` across engines.
5. `FileSystem`: fault-injecting first, then Win32 and POSIX.
6. Writer: batching, DURABLE_MARK, CLOSE, rotation, poisoning.
7. Recovery rules R1-R7; exhaustive truncation and bit-flip tests.
8. Snapshot files; snapshot + tail equality; fallback.
9. `JournaledExchange`, crash-point injection, kill test, duplicate delivery.
10. Mutation run, corruption matrix, ADR-0010, contract §9, lesson. Then durability benchmarks, per mode, as their own step.

## 8. Open questions for the owner

| # | Question | Recommendation |
|---|---|---|
| Q1 | Store events as well as commands (about 3× the bytes)? | **Yes.** Otherwise replay cannot detect a changed engine |
| Q2 | Unproven damage (R4): fail closed, or auto-discard? | **Fail closed**, with an explicit, logged override. Convenience can be relaxed later; lost commands cannot be recovered |
| Q3 | PRD §10 shows `--journal runs/demo/events.agora`. Single file or directory? | **A directory with that name.** Rotation and retention need separate files |
| Q4 | Forbid registering instruments after the first command? | **Yes in V1.** Otherwise registration must become a journaled command and a contract change |
| Q5 | Default mode, batch size, snapshot cadence? (PRD silent) | **No default mode**: the caller must choose, so nobody gets a weaker promise by accident. Batch 256 commands or 1 MiB, provisional until measured. Snapshots only on request or at close |
| Q6 | Retention? FR-REP says "explicitly configured" | **Never delete automatically in M3.** Document which chunks a snapshot makes removable |
| Q7 | Is Windows durability acceptable as evidence for the gate? | **Yes for process crashes and simulated power loss**, stated as such. The POSIX code must pass in Linux CI before we claim it works (A3) |
