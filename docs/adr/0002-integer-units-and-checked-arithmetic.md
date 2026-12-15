# ADR-0002: Integer ticks/lots and registration-time overflow bounds

- Status: accepted
- Date: 2026-12-15
- Milestone: M0

## Context
Floating-point prices cannot represent most decimal tick sizes exactly (0.1 + 0.2 ≠ 0.3), which breaks
equality-based priority and exact reconciliation. The PRD requires signed 64-bit integer ticks and lots and
rejection, not clamping, of overflow.

## Decision
- `Price` = signed int64 ticks; `Qty` = signed int64 lots. Signed, because some instruments trade at negative
  prices and signed differences (remaining = accepted − executed) make bugs visible as negatives.
- Currency value is metadata (`tick_value_nanos`, `lot_size`) and is not used by the V1 engine.
- **Registration-time proof**: `validate(InstrumentSpec)` rejects a spec unless `min_price × max_qty`,
  `max_price × max_qty`, `capacity × max_qty` and `max_price − min_price` all fit in int64. After that, no
  per-order product or per-level/side sum can overflow.
- `agora::checked::{add,sub,mul}` (portable CERT INT32-C style, no builtins) remain available and are used where
  the bound is not structural (market collar near the band edge). They are cross-checked against 128-bit
  arithmetic on 200,000 random and edge-case pairs.

## Alternatives considered
- Checking every addition on the hot path: correct but adds branches everywhere; the registration proof gives
  the same guarantee with one check per instrument.
- `__int128` intermediates: not portable (MSVC lacks it), and it only delays the problem for aggregates.
- Decimal libraries: slower and unnecessary when all prices are on a tick grid.

## Consequences
The proof depends on validation running; `Exchange::add_instrument` always calls it. Future ledger work (M5)
needs a separate monetary type with its own bounds (price × qty × tick_value can exceed int64).
