# ADR-0009: Sequenced idempotency (per-source increasing client ids, bounded retry window)

- Status: accepted (owner decision, 2026-12-15); implemented as an **opt-in mode**, Exact remains the default
- Date: 2026-12-15
- Milestone: M2 follow-up (performance)

## Context
The venue de-duplicates on `(source, client_cmd_id)` (contract §3 step 1). Today ("Exact" mode) it remembers
**every** key it has ever recorded, together with the payload, in a fixed table of `dedup_capacity` entries.

Measured costs (2026-12-15). The per-command costs replay the exact idempotency traffic of W1-100k and W3-10k and
are from an isolated probe; raw output not stored. The boundary gaps are from `docs/measurement/m2-engines.md`:
- **Speed.** 85–105 ns per command. For pool_dense the gap between the book and exchange medians is 106 ns on
  W1-100k, so this is most of it, and 141 ns on W3-10k, so this is 60–75% of it. Two costs dominate: one random
  probe into a table of 1–2M slots (about 25 MB on W3-10k, 50 MB on W1-100k, so likely a DRAM miss per command) and
  one payload append. Packing entries to 48 bytes (commit 6764bf9) recovers only ≈ 15–25 ns (same probe).
- **Liveness cliff.** After `dedup_capacity` distinct commands (default 65,536), *every* further new command
  is rejected with `DedupCapacityExhausted`. A long simulation therefore stops accepting orders, so the cost
  is not only speed.

Real venues bound this state by requiring each session's client sequence numbers to increase and keeping
retry state only for recent messages. The trade is explicit: an *old enough* retry is refused instead of
acknowledged.

## Decision
Add `ExchangeConfig::idempotency = IdempotencyMode::Sequenced` alongside the existing `Exact` mode.
**Exact stays the default and remains the oracle semantics.** Sequenced is opt-in and documented in the
contract (§3a).

Rules in Sequenced mode, per source, where H is the highest client id recorded for that source (none at first):
1. **New:** no H yet, or `client_cmd_id > H`. The key is recorded (H := id, payload appended to the source's
   ring of its last `retry_window` recorded commands) *whatever the outcome below*, exactly like Exact mode.
   Gaps are allowed (ids need not be consecutive).
2. **Retry within the window:** `client_cmd_id ≤ H` and the id is in the ring. Same payload →
   `DuplicateAck{ref_seq}`, different payload → `Rejected(DuplicateConflict)`. Identical to Exact.
3. **Stale:** `client_cmd_id ≤ H` and not in the ring. This is either a retry older than the window, or an
   out-of-order id never seen. → `Rejected(StaleClientId)` (new reason, appended to the enum so existing
   encodings and the golden hash are unchanged). Nothing is recorded or executed.
4. **Capacity:** a source not yet known when `max_sources` sources are already known →
   `Rejected(DedupCapacityExhausted)`, nothing recorded (same meaning as today: idempotency state full).
   There is **no lifetime limit** on the number of commands.

State is pre-allocated at construction: a fixed source table and `max_sources × retry_window` packed entries.
Nothing allocates per command, and the hot path touches one small per-source record and one ring slot, both
cache-resident for realistic source counts.

## Guarantees: what is kept and what changes
| Property | Exact | Sequenced |
|---|---|---|
| A (source, id) executes at most once | yes | **yes, unconditionally** (an id ≤ H is never executed) |
| A retry receives `DuplicateAck` | always, while the table is not full | if within the last `retry_window` commands of that source; otherwise `StaleClientId` (refused, never executed) |
| Ids may arrive in any order | yes | no: a lower, unseen id is `StaleClientId` |
| Lifetime command limit | `dedup_capacity` | none |
| Memory | `dedup_capacity × (48 B + table)` | `max_sources × retry_window × 56 B` + source table |

**Equivalence claim (tested):** on any stream where every source's ids strictly increase, every retry falls
within the window, and neither mode hits a capacity limit, the two modes produce byte-identical event streams.

## Alternatives considered
- **A locality-preserving hash in Exact mode.** Measured: unreliable gain on interleaved sources, and
  `base(source) + id` can build pathological probe clusters. Rejected.
- **A payload fingerprint (64-bit hash) instead of the payload.** A collision would turn a conflict into a
  DUPACK, an incorrect acknowledgement. Rejected: exactness is not traded for speed.
- **Time-based expiry.** It depends on logical time, which is not yet validated (A9). Rejected for now.
- **Making Sequenced the default.** It would silently change the semantics that all M1/M2 tests and the
  oracle use. Rejected. Benchmarks report each mode separately and label it.

## Verification (gate for this ADR)
- Handwritten traces: in-window DUPACK and conflict; retry just past the window → `StaleClientId`;
  out-of-order lower id → `StaleClientId`; first id 0 accepted; source table full → `DedupCapacityExhausted`,
  not recorded.
- Model-based property test: random streams with in-window retries, stale retries, reordered ids, conflicting
  reuse and new sources, classified per command against a naive model (complete history per source).
- Equivalence: Sequenced vs Exact, byte-identical on qualifying streams.
- Benchmarks: the exchange boundary measured in both modes, both reported.

## Consequences
- The contract gains §3a and one reject reason. Clients of Sequenced mode must increase ids per source,
  which every real order-entry protocol already requires.
- If adopted, the default may later flip by a new ADR, never silently.

## Corrections (2026-12-15)
The decision is unchanged. The context said the probe cost was almost the entire boundary gap for the pool books;
that holds on W1-100k but not on W3-10k. It gave ~2M slots (≈ 48 MB) for both workloads; W3-10k has half that. It
also cited `m2-engines.md` for probe figures that are not in it.
