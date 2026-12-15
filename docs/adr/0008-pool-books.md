# ADR-0008: Pool-based order books with pluggable price indexes

- Status: accepted
- Date: 2026-12-15
- Milestone: M2

## Context
PRD FR-EX-03 asks for optimized book variants that are **observationally identical** to the reference
(`RefBook`: `std::map` of `std::list`, one heap node per order and per level) and for evidence about when each
variant wins. The reference allocates on every rest and every new level, chases pointers through red-black
trees, and has no capacity-bounded memory. The open questions: how to store orders, how to find them by id,
how to find the best price, and how to show that a faster book is still the *same* book.

## Decision
1. **One book template, two price indexes.** `PoolBook<Levels>` (`book/include/agora/book/pool_book.hpp`)
   owns order storage, id lookup, FIFO queues and matching; `Levels` only maps price → `Level{head, tail,
   count, total}` and finds the best price.
   - `DenseLevels`: one `Level` per tick across the whole band, plus a three-level 64-ary
     `HierBitmap` of occupied ticks. Best price, next price and insertion are O(log₆₄ band).
     Memory is proportional to the **band**, not to the order count, so bands wider than 2²² ticks are refused at
     registration with `SpecError::UnsupportedByBook`, not with a silent fallback.
   - `SparseLevels`: a `std::vector` of (price, level index) sorted worst → best, so the best price is the back
     element and the levels a sweep consumes are erased from the cheap end. Level insert or erase is a binary
     search plus an O(levels) shift. Memory is proportional to **capacity**.
2. **Fixed-capacity order pool** (`order_pool.hpp`). Orders live in one array sized to `max_resting_orders`.
   FIFO links are 32-bit slot indices (intrusive list), and a free list recycles slots. A `Handle{index,
   generation}` resolves only while the slot's generation still matches, so a stale handle after reuse yields
   `nullptr`, never someone else's order.
3. **Open-addressing id map** (`core/.../fixed_hash_map.hpp`). Linear probing in a power-of-two table at most
   ½ full, with backward-shift deletion (no tombstones, so probe lengths do not degrade under churn). The same
   container replaces `std::unordered_map` in the venue's idempotency table, which is now bounded and
   pre-reserved (default 65,536 keys, configurable).
4. **No allocation after construction.** Every container is reserved at construction. The benchmark
   replaces global `operator new` and reports allocations inside the timed region. `snapshot()` allocates
   for its result and is outside every hot path.
5. **Deliberately different code from the oracle.** No matching code is shared with `reference/`
   (ADR-0004). The FOK preflight sums per-level aggregates, where the reference walks orders, and snapshots
   report the maintained aggregate rather than recomputing it. A drifting aggregate therefore surfaces as an
   equivalence failure instead of being hidden by both sides computing it the same way.
6. **Equivalence is the acceptance gate.**
   - `tests/oracle/test_equivalence.cpp` drives reference, `pool_sparse` and `pool_dense` in lockstep: every
     command's events are compared field by field, and snapshots are compared every 32 commands and at the
     end. Each optimized book's invariants and the independent `EventAuditor` also run after every command.
     Failures are shrunk.
   - The 27 handwritten traces are compiled once per engine (`tests/unit/matching_traces.inc`).

## Alternatives considered
- **`std::map<Price, Level>` over pooled orders.** Removes per-order allocation but keeps per-level allocation
  and tree walks. It isolates only one variable, so it was not built.
- **One dense array without a bitmap.** Finding the next occupied level after a sweep becomes an
  O(empty ticks) scan, which is pathological for a sparse book.
- **A B-tree, or a skip list or heap over levels, for the sparse index.** These give O(log L) insert where
  the vector gives O(L). Not built in M2. The W2 result (below) is the evidence for revisiting this.
- **Tombstone deletion in the hash map.** Simpler, but probe sequences lengthen under cancel churn (W3) until
  a rehash, and a rehash is an allocation.

## Consequences
- Correctness: all three engines agree event for event on 64 seeds × 4,000 commands (480,784 events), on the
  golden stream, and on every handwritten trace. Seven injected bugs (§3 of IMPLEMENTATION_STATUS) are all
  detected.
  - P6 (a bitmap summary bit left set) originally crashed the oracle instead of reporting. Debug builds now
    check the summary-bit invariant during descent and throw, which the oracle reports and shrinks.
- Performance: see `docs/measurement/m2-engines.md` and its evidence bundle. The sparse vector index is
  measured to be **much slower than the reference** on W2 (~50k occupied levels per side, uniform placement).
  In isolation, an insert plus erase at 50k entries costs ~362 µs on this machine
  (from an isolated probe; raw output not stored). This is a published
  negative result, not something to tune around.
- Dense books cost band-proportional memory even when nearly empty (about 5 MB for a 100k-tick band, see the
  memory table) and refuse bands over 2²² ticks.
- Capacity is a hard bound everywhere: the venue rejects GTC orders at `max_resting_orders`, and the pool
  throws `logic_error` if that precondition is ever violated (it is never a silent drop).

## Amendment (2026-12-15)
The text above records the original decision. Since then:
- **Three price indexes, four engines.** `HashedLevels` (`pool_hashed`) joined `DenseLevels` and `SparseLevels`: a
  band-wide occupancy bitmap plus a price → level hash. The oracle and the handwritten traces now run the
  reference, `pool_sparse`, `pool_dense` and `pool_hashed`.
- **Order id map (`6df2ceb`, then corrected).** It has 16-byte slots (an invalid handle marks an empty slot, so no
  flag is stored) instead of 24-byte slots, and is at most ½ full, as before.
  - `6df2ceb` also halved the fill to ¼, because collisions dominated the map's cost in an isolated probe. End to
    end that was a regression at 100k resting orders (0.78×, 0 of 10 pairs), so it was reverted
    ([perf3](../measurement/perf3-id-map.md)).
  - At a capacity of 126,024 orders the table is 4.2 MB; it was 6.3 MB before `6df2ceb` and 8.4 MB in it (computed
    from slot size and count).
  - Rejected: a single-multiply (Fibonacci) hash. Some id strides gave O(n) probes; a unit test guards against it.
  - Measured against the old map: one configuration of ten is faster under our rule (1.07×), none is slower. The
    certain gain is memory.
- **Oracle coverage (`6df2ceb`).** Until that commit the oracle's prices stayed inside one 64-tick bitmap word, so
  the equivalence result above did not exercise crossings between bitmap words or summary levels. Five price
  profiles now do.
