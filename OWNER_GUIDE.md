# AGORA owner guide

This guide exists so that **you** can explain, modify and defend AGORA without the person or model who wrote
it. Each milestone adds a lesson: concepts from first principles, a real trace, the source reading order, the
design rationale, an independent exercise and oral-defense questions. Answers are kept separately in
`docs/lessons/` — attempt the questions first.

Each lesson labels what is **verified**, **uncertain** and **unimplemented**.

---

## Lesson 1 (M0 + M1): the order book, exact state, and how we know it is right

### 1.1 Market concepts from first principles

**Limit order.** "Buy up to 10 lots, paying no more than 100 ticks per lot." The limit is a *bound*, not a
target: a buy limit 100 can execute at 98 if someone is selling at 98.

**Order book.** All unexecuted limit orders, organized by side and price. **Bid** = highest resting buy price;
**ask** = lowest resting sell price; **spread** = ask − bid (defined only when both exist). If the best bid were
≥ the best ask, two orders that agree on price would be sitting there unexecuted — a *crossed/locked* book. A
continuous matching engine never leaves one behind.

**Price-time priority.** When an incoming order can trade against several resting orders, the venue picks
(1) the best *price* for the incoming order, then (2) among orders at that price, the one that has been
**waiting longest** (FIFO). Priority is therefore a *reward for committing early* at a price. That is why
modifying an order to a new price or size usually loses priority — otherwise a trader could hold a queue
place without the risk of standing behind it.

**Maker and taker.** The resting order *made* liquidity; the incoming order *takes* it. The trade prints at
the **maker's** price — the taker's limit only bounds how far it may sweep. A buy limit 105 against an ask at
100 trades at 100.

**Partial fill.** An order may trade in several pieces against several makers; each piece is an execution
with its own id. "Filled" means remaining = 0.

**Time in force.** GTC rests its residual; **IOC** executes what it can now and cancels the rest; **FOK**
executes *everything immediately or nothing* — so it must check available liquidity *before* touching the book.

**Market order.** "Any price." Real venues bound it (collars, price bands) because an unbounded sweep through a
thin book is how flash crashes happen. AGORA's market order is an IOC with a protection limit of opposite best
± `market_collar_ticks`, bounded by the instrument's band.

**Market maker / adverse selection / inventory risk** (for Track A; used from M5 onward). A market maker
quotes both sides to earn the spread. Its fills are not random: it tends to get filled exactly when the price
is about to move against it (adverse selection), and it accumulates positions it did not choose (inventory
risk). The matching engine you just built is where those effects originate.

### 1.2 Computer-science concepts

**Exact discrete state (ADR-0002).** Prices are integer *ticks*, quantities integer *lots*. Floating point
cannot represent 0.1 exactly, so two equal prices could compare unequal and break priority. We go further: at
instrument registration we *prove* that every product and sum the book can form fits in int64, so arithmetic
cannot overflow later. That turns thousands of runtime checks into one check per instrument.

**Determinism.** Same commands → same events, byte for byte, every time. Three enemies we met:
1. *Hash-map iteration order* — never iterate an `unordered_map` to produce output (the generator's session
   map was switched to `std::map` for this reason).
2. *Library-defined random distributions* — `std::uniform_int_distribution` differs between standard
   libraries, so AGORA has its own fully specified PRNG (ADR-0006).
3. *Unspecified argument evaluation order* — `f(rng(), rng())` may evaluate right-to-left on one compiler and
   left-to-right on another. Every draw is its own statement.

**Single writer.** One `Exchange::process` call handles one command completely and alone. No locks, no
interleavings to reason about. Concurrency (queues, shards) comes later and only with measurements (PRD
invariant 2).

**Oracle, invariants, auditor: three different opinions.**
- The **reference book** (`RefBook`) is written to be *obviously* correct: `std::map` of price → `std::list`.
- **Internal invariants** (`check_invariants`) check the book's own data structures agree with each other.
- The **EventAuditor** never looks inside the book. It rebuilds every order's life from events alone and
  checks conservation (`accepted = executed + canceled + replaced_out + open`), plus its own independent
  price-time view: every trade must hit the best-priority maker.
- **Handwritten traces** are the human specification. Two programs can share a wrong idea; the trace is where
  a human wrote down what *should* happen.

**Mutation testing.** To know whether tests are any good, break the code on purpose and see if they notice.
We did (IMPLEMENTATION_STATUS §3): the first round revealed that the property suite could not detect a
missing FOK preflight — the auditor did not know an order's TIF. That negative result improved the design.

**Measurement honesty.** On this machine `steady_clock` ticks every **100 ns**, and an empty timer pair
often reads 0 ns. A "p50 of 400 ns" is a count of clock ticks with that granularity, including the cost of
reading the clock twice. A closed-loop benchmark measures *service time* — it never queues, so it cannot see
the waiting that dominates tail latency under bursty offered load (coordinated omission).

### 1.3 A real trace

Produced by `build/release/tools/agora_trace sweep` (abridged to the last step). Three asks rest at 100,
101, 102 and a bid at 98; then source 3 sends BUY 15 @ 102:

```
>>> src3 BUY 15 @ 102 GTC (marketable: sweeps three levels)
    ev=9  in=5 t=5000 inst=1 src=3 cid=1 | ACCEPT o5 BUY 15@102 GTC
    ev=10 in=5 ... | TRADE x1 taker=o5 maker=o1 BUY 3@100 taker_left=12 maker_left=0
    ev=11 in=5 ... | FILL o1
    ev=12 in=5 ... | TRADE x2 taker=o5 maker=o2 BUY 4@101 taker_left=8 maker_left=0
    ev=13 in=5 ... | FILL o2
    ev=14 in=5 ... | TRADE x3 taker=o5 maker=o3 BUY 5@102 taker_left=3 maker_left=0
    ev=15 in=5 ... | FILL o3
    ev=16 in=5 ... | REST o5 BUY 3@102
        BID qty |   price   | ASK qty   queue (FIFO, front first)
  -------------- + --------- + ---------
              3 |       102 |            o5:3
              2 |        98 |            o4:2
```

Read it like an auditor: 15 accepted = 3 + 4 + 5 executed + 3 resting. Each trade printed at the *maker's*
price (100, 101, 102), never above the limit 102. All eight events share `in=5`: one command, one atomic
outcome. The residual rested at its limit, 102 — and the book is not crossed, because no asks are left.
The taker paid 3×100 + 4×101 + 5×102 = 1214 ticks·lots for 12 lots, an average of 101.17: that difference
from the best ask (100) is *slippage* from walking the book.

Run the other scenarios yourself: `agora_trace replace` (priority loss + idempotent retry) and
`agora_trace session` (expiry on close).

### 1.4 Source reading order (≈ 25 minutes)

1. `core/include/agora/core/types.hpp` — units, enums, why every enum has `is_valid`.
2. `core/include/agora/core/checked.hpp` — overflow-checked arithmetic; trace `mul` with a = −1, b = INT64_MIN.
3. `core/src/instrument.cpp` — `validate`: the registration-time overflow proof.
4. `core/include/agora/core/command.hpp`, then `event.hpp` and `emitter.hpp` — the contract in code.
5. `docs/domain/command-event-contract.md` — the same contract in words; compare with 4.
6. `venue/include/agora/venue/exchange.hpp` — `process`: idempotency → type → instrument → per-type validation.
7. `venue/include/agora/venue/order_book.hpp` — the `OrderBook` concept: what a book promises.
8. `reference/src/ref_book.cpp` — `submit`, `match_against`, `available` (FOK), `replace`, `check_invariants`.
9. `core/src/auditor.cpp` — the independent checker; find the line that caught the FIFO mutant.
10. `tests/unit/matching_traces.inc` (handwritten traces; since M2 compiled once per engine) then
    `tests/property/test_properties.cpp` (+ `tests/support/`).
11. `benchmarks/w0_crossing_pairs.cpp` and one raw file in `experiments/runs/*-w0/raw/`.

### 1.5 Design rationale in one paragraph each

- **Why the venue allocates ids, not the book:** so every book variant produces identical identities and the
  M2 comparison detects *semantic* differences, not numbering differences (ADR-0004).
- **Why replace creates a new id:** an id never changes meaning, and losing priority is visible in identity.
- **Why reject a full-book GTC that would have filled:** admission is one O(1) check before any mutation, so a
  command can never half-execute and then fail to rest. We pay with some refused fillable orders (A7).
- **Why the reference book is slow on purpose:** cancel scans a `std::list`; the reference exists to be
  believed, not to be fast. Speed is M2's job, and M2 must agree with it.

### 1.6 Independent exercises (do these without AI assistance)

1. **Derivation.** For `RefBook` with L price levels on a side and n orders, give the time complexity of:
   adding a non-crossing order, canceling an order, and a taker that sweeps k levels and m orders. Then count
   heap allocations per W0 operation from the code and confirm the benchmark's measured `1.50 allocs/op`.
2. **Trace by hand.** Book: asks 5@100 (o1), 5@100 (o2), 5@101 (o3); bid 3@99 (o4). Write the exact event
   list (in `format_event` form) for: (a) FOK BUY 12 @ 101; (b) then IOC SELL 4 @ 98; (c) then REPLACE o2 to
   5@100 by its owner. Encode your answers as a new `TEST_CASE` and run it.
3. **Mutation.** Change `RefBook::replace` so the replacement keeps the old order's queue position
   (`push_front` into the level). Predict which tests and which auditor check fail, then verify. Revert.
4. **Feature.** Add `TimeInForce::DAY` that behaves like GTC but is the *only* TIF expired at session close
   (GTC survives). Update contract doc §5, the venue, `RefBook::expire_all`, the auditor and tests. Decide
   and write down what replace does to a DAY order.
5. **Measurement.** Run `python scripts/bench_w0.py --replicates 5` twice, an hour apart. Compare medians and
   ranges. Write three sentences on what you may and may not conclude.

### 1.7 Oral defense questions

1. Why integer ticks rather than `double`? What exactly is proven at instrument registration, and what would
   break if `validate` were skipped?
2. Walk through `Exchange::process` for a retried command with the same id but a different quantity. Why does
   a *rejected* command still consume its client id?
3. What makes FIFO within a level different from best-price selection? Which data structure provides each in
   `RefBook`, and at what cost?
4. Why must FOK check liquidity before executing anything? Could you instead execute and roll back?
5. A replace that moves a sell below the best bid: what events appear, in what order, and why?
6. Which iterator/reference invalidations matter in `match_against` and `remove`? (`std::map` erase,
   `std::list` erase.)
7. What happens when the book is full and a crossing GTC arrives? Defend the policy, then argue against it.
8. Name three ways a "deterministic" C++ simulation can silently become non-deterministic.
9. Why can't comparing two engines' outputs alone prove either correct? What does the auditor add?
10. The W0 book boundary shows p50 = 400 ns. List everything that number does and does not include, and why
    a closed-loop p99 is not the p99 a client would see under bursty load.
11. The property suite initially missed the FOK mutant. Why, and what changed?
12. What is undefined behaviour? Explain the `CHECK_EQ` dangling-reference bug and why only `-O3` exposed it.

### 1.8 Status labels

- **Verified (here, Windows/MinGW):** everything in IMPLEMENTATION_STATUS §3 (34 unit + 4 property cases, Debug
  and Release, mutation table); W0 numbers as disclosed.
- **Uncertain:** behaviour on Clang / libc++ / macOS / Linux (not built); sanitizer-clean status (no ASan here);
  whether the golden hash matches on other platforms.
- **Unimplemented:** everything from M2 onward — optimized books, journal/replay, feeds, OMS/risk/ledger,
  simulation, Python, Studio.

---

## Lesson 2 (M2): making the book fast without making it different

### 2.1 Market concepts

**Depth and occupancy.** *Depth* is how much quantity rests near the touch (the best bid and ask). *Occupancy*
is how many orders and price levels exist at all. They differ: a book can hold 100,000 orders spread across
100,000 prices (deep in count, thin at any one price) or the same 100,000 orders on 400 prices. Which of the two
a venue sees is decided by tick size relative to price, and the data structure that wins depends on that shape
(§2.5).

**Order flow is mostly not trading.** On real equity venues, most messages are adds and cancels, and only a
small fraction become trades. Market makers continually re-quote, so the hot paths of a book are *insert into a
FIFO* and *delete from the middle of a FIFO by id*. Matching matters, but cancellation by id must be O(1).
Workload W3 exercises exactly this, with cancels and replaces aimed at recently added orders (a "hot set").

**Sweeps.** A large aggressive order walks several price levels (W4). Cost then scales with the number of
levels and orders consumed. The FOK preflight has to answer "is there enough?" without walking every order,
which is why each level carries an aggregate `total`.

### 2.2 Computer-science concepts

**Pools, intrusive lists and handles.** A `std::list` node is a separate heap allocation holding a pointer
to the next node. `OrderPool` instead allocates all `OrderNode`s up front in one array. `prev`/`next` are
32-bit *slot indices* stored inside the order itself (an *intrusive* list), and freed slots go to a free list.
Insert and delete are O(1) with no allocator calls, the nodes are contiguous, and indices are half the size of
pointers.

**The ABA / stale-handle problem.** If order 7 lives in slot 3, is cancelled, and order 8 then reuses slot 3,
anything still holding "slot 3" for order 7 now silently points at order 8. Every slot therefore carries a
*generation* counter that increases on release, and a `Handle{index, generation}` resolves only while the
generations match. The test `pool_book: hot slot reuse...` reuses one slot 10,000 times and proves that an old
handle never resolves. Mutant P7 (no generation bump) is caught by it.

**Open addressing with backward-shift deletion.** `FixedHashMap` stores entries inline in a power-of-two table,
at most half full, and on collision probes forward (*linear
probing*). Deletion cannot just empty a slot: that would break the probe chain of a later key that collided past
it. Tombstones fix that but accumulate under churn. *Backward shift* closes the gap by moving later entries back
when that is legal, so the table stays as if the deleted key had never been inserted. Mutant P5 (no shift) is
caught.

**Hierarchical bitmaps.** `DenseLevels` keeps one `Level` per tick of the band. Finding the next occupied
tick by scanning would be O(band). Instead, one bit per tick lives in 64-bit words, one bit per word in a summary
level above them, and so on up. `std::countr_zero`/`countl_zero` (a single instruction on x86-64) finds the
lowest or highest set bit of a word, so "next occupied price" takes about three word reads for a 2²²-tick band.
The invariant is that *a summary bit is set if and only if its child word is nonzero*. Mutant P6 broke it, and
the first version of the code then read past a word instead of failing loudly. That is why Debug builds now
check the invariant during descent.

**Sorted vector vs. tree.** `SparseLevels` keeps levels in a sorted contiguous array with the best price at
the back. Contiguity makes binary search and iteration fast and the best price O(1). Inserting or deleting a
level that is not near the back shifts every element behind it, which is O(L). That is cheap when L is a
few hundred, and terrible when L is 50,000 (W2, §2.5).

**Equivalence as the specification.** We did not write new expected outputs for the pool books. The
reference book *is* the specification, and the gate is exact equality of every event and of periodic
snapshots, on every command of 64 random seeds, plus the 27 human-written traces run against every engine.
Three different opinions remain: the reference (written to be believed), each book's own `check_invariants`,
and the `EventAuditor`, which looks only at events.

**Measurement design.** A comparison is only fair if it is *same input, same validation, same process
model, interleaved in time*.
- `agora_bench` replays the identical frozen workload through each engine.
- It checks each run's event checksum and final snapshot against the reference **in the same process**.
- It counts heap allocations inside the timed loop.
- `scripts/bench.py` shuffles the order of all configurations within each replicate, so machine drift does not
  favor whichever engine runs first.

### 2.3 What exists now (reading order, ≈ 40 minutes)

1. `book/include/agora/book/order_pool.hpp`: `OrderNode`, `Handle`, `allocate`, `release`, `get`.
2. `core/include/agora/core/fixed_hash_map.hpp`: `find`, `insert`, and especially `erase` (backward shift).
3. `book/include/agora/book/hier_bitmap.hpp`: `set`, `clear` (upward propagation), `next`/`prev` (go up, then
   down).
4. `book/include/agora/book/price_levels.hpp`: `Level`, `DenseLevels::supports` (the 2²² refusal), and
   `SparseLevels` (why is the best price at the *back*?).
5. `book/include/agora/book/pool_book.hpp`: `submit` → `liquidity` (FOK) → `sweep` → `rest`; `take` (why is
   `idx` read before `ids_.erase`?); `check_invariants`.
6. `venue/include/agora/venue/exchange.hpp`: the bounded idempotency table and `Book::supports`.
7. `tests/oracle/test_equivalence.cpp`, then `tests/unit/test_book_structures.cpp`.
8. `benchmarks/workload.hpp` (how a frozen workload is generated and recorded), `benchmarks/agora_bench.cpp`
   (boundaries, validation, allocation counting), then `scripts/bench.py`.
9. `docs/adr/0008-pool-books.md` and `docs/measurement/m2-engines.md`.

### 2.4 Design rationale

- **Why one template with a pluggable index instead of two books?** The only question W1 vs. W2 asks is
  *which price index*. Keeping storage, lookup and matching identical isolates that variable.
- **Why are capacity bounds hard?** A pre-sized pool cannot grow. The venue already refuses GTC orders when the
  book is full (A7), so the pool running out is a broken invariant, and broken invariants throw instead of
  dropping orders silently.
- **Why refuse wide bands in the dense book instead of falling back?** A silent fallback would make "dense"
  results secretly measure something else. `UnsupportedByBook` makes the limit visible at registration.
- **Why replace the idempotency `unordered_map`?** It allocated per command and rehashed unpredictably (the
  hypothesised cause of W0's 104 ms outlier). The fixed table makes the exchange boundary allocation-free for
  the pool books.

### 2.5 Results (verified: run `20261215T073151Z-m2`, 360/360 runs valid)

> **These numbers predate later changes.** The ratios to the reference were measured before in-place event
> emission (§2.10), which also changes the reference engine, and have not been re-measured.

The full table and disclosures are in `docs/measurement/m2-engines.md`. In short:
- **Pool books never allocate** per operation (0.000 allocs/op, both boundaries, all workloads); the reference
  allocates 1.2–1.7 times per op.
- **Dense beats the reference by 5–21× (median)** at the book boundary on W1, W3 and W4, with
  non-overlapping replicate ranges. The gap grows with depth: 21× at 100k resting orders.
- **Sparse collapses on W2**, about 60× slower than the reference, because a sorted vector with ~50k levels
  shifts memory on every level birth or death. This is the negative result that §2.2 predicts.
- **Dense pays in memory**: 207 MB on the 4M-tick W2 band against 25 MB for sparse.
- **At the exchange boundary, venue work is a large share of the time**: 29–54% of pool_dense's per-command time by
  medians on W1, W3 and W4 (2.7–3.7 M ops/s). W2 is unresolved. That made the venue layer worth measuring next.
- The machine is noisy (1.5–6.6× replicate ranges). Treat medians as orientation, and trust only non-overlapping ranges.

### 2.6 Independent exercises (do these without AI assistance)

1. **Derivation.** For `PoolBook<DenseLevels>` and `PoolBook<SparseLevels>`, give the time complexity of: rest
   at a new price, rest at an existing price, cancel by id, a sweep of k levels and m orders, and the FOK
   preflight. Use L = occupied levels on a side and B = band width. Then explain, from those formulas alone,
   which engine should win on W1, W2 and W4, and check your prediction against §2.5.
2. **Hash map by hand.** Table size 8, hash(k) = k mod 8, linear probing. Insert 3, 11, 19, 4, then erase 11.
   Draw the table after each step with backward shift. Then do it with tombstones, insert 27, and count the
   probes for `find(19)` under each scheme.
3. **Mutation.** In `PoolBook::take`, move `const std::uint32_t idx = h->index;` to after `ids_.erase(id)`.
   Predict whether it is always, sometimes or never wrong, and which test should catch it. Verify, then revert.
4. **Fix the negative result.** Replace `SparseLevels`' vector with a structure that has O(log L) level
   insert/erase (for example a B-tree with fanout 16–64, or a `std::map` over pooled levels as a baseline). It
   must pass `agora_oracle_tests` unchanged. Then run
   `python scripts/bench.py --workloads w1-10k,w2-100k --engines pool_sparse,pool_dense` and report honestly,
   including any workload where you are now *slower*.
5. **Measurement critique.** Pick one cell of the latency tables in which p99.9 is more than 10× p50. List
   three candidate causes, design an experiment that distinguishes them, and say which result would falsify each.

### 2.7 Oral defense questions

1. What exactly does "observationally identical to the reference" mean here, and which three independent
   checks back it? Why not compare hashes only?
2. Explain the ABA problem using slot reuse in `OrderPool`. What does the generation counter cost, and what
   happens when it wraps at 2³²?
3. Why does linear probing need backward-shift deletion or tombstones? What is the load-factor bound here and
   why?
4. How does `HierBitmap::next` find the next occupied price in about three memory reads? What invariant does it
   depend on, and what did mutant P6 teach us about failing loudly?
5. Why is the dense book refused for bands over 2²² ticks? What is its memory footprint per tick per side?
6. The sparse book stores levels worst → best. Why not best → worst? Where does each choice put the shifting
   cost?
7. Defend publishing W2, in which a "fast" engine is far slower than the reference. What would hiding it have
   cost?
8. Why does `agora_bench` check equivalence *after* timing instead of before? Could checking inside the timed
   loop change the result?
9. Why must replicates be interleaved and run as separate processes? What bias does each choice remove?
10. The venue's capacity rule rejects a GTC order that would have filled completely when the book is full (A7).
    Does the pool book change the arguments for or against that rule?
11. "Zero allocations per op". How is it proven, at which boundary, and what still allocates?
12. Name two things the closed-loop p99 of the book boundary does **not** tell a trading firm.

### 2.8 Status labels

- **Verified (here):** equivalence of all pool engines with the reference (oracle, traces, golden hash),
  container model tests, the 7-mutant check (IMPLEMENTATION_STATUS §3), zero allocations per op, and the run above.
- **Uncertain:** whether the ms-scale maxima are OS preemption, and anything on other CPUs or compilers.
- **Unimplemented when this was written:** journal and replay (now lesson 3) and everything after it. `pool_hashed` passes the gates and has
  been benchmarked (§2.9).

### 2.9 Follow-up: two performance changes and how they were justified

**pool_hashed** (`HashedLevels` in `price_levels.hpp`). Dense wins on speed because the bitmap finds the next
price in about three word reads. It loses on memory because it stores a 24-byte `Level` for *every tick*. The
hashed index keeps the bitmap (1 bit per tick: 0.5 MB per side for 4M ticks) and stores `Level`s only for
occupied prices, in a pool sized to capacity, located through a hash map. On W2 it uses 30 MB instead of 207 MB
and its median is over 100× the sorted-vector sparse book's (separate runs, not interleaved). Against dense the
speed is unresolved: ranges overlap on every workload and boundary measured. The memory difference is certain.

**Sequenced idempotency** (ADR-0009, contract §3a). The *method* matters more than the result:
1. *Measure where the time goes.* The exchange boundary was about 107 ns per command slower than the book
   boundary on W1-100k in the M2 run. (In the later pinned run the book median was the slower one, so this gap
   is noisy.)
2. *Form a hypothesis and test it in isolation.* Replaying only the idempotency traffic cost 85–105 ns per
   command (from an isolated probe; raw output not stored): one random probe into a table of 25–50 MB (likely a
   cache miss) plus a payload copy.
3. *Try cheap fixes first, and reject the ones that cheat or don't work.* A locality hash risked pathological
   probe clusters. A payload fingerprint could turn a conflict into a false acknowledgement. Packing entries
   was exact and helped a little.
4. *Recognize when the cost is the specification.* Remembering every command forever is what costs the miss.
   It also created a cliff: after `dedup_capacity` commands, Exact mode refuses every new command.
5. *Change the specification only openly:* an ADR, a contract section, a new reject reason, an opt-in mode,
   and tests proving both the new rules and byte-equality with the old ones wherever they should agree.

The invariant kept unconditionally is **at-most-once execution**. What is given up: a retry older than
`retry_window` commands of its source is refused (`StaleClientId`) instead of acknowledged, and ids must
increase per source. Real order-entry protocols already require both.

Defense questions:
1. Why can't you make the Exact table "fast enough" with a better hash? What does a cache miss cost here, and
   why is the miss intrinsic to the specification?
2. Prove that Sequenced mode never executes a `(source, id)` twice, including after the ring has wrapped.
3. Which streams produce identical events in both modes? Why does the equivalence test skip stale commands
   instead of comparing them?
4. Why is `StaleClientId` appended to the enum rather than inserted next to `DuplicateConflict`?
5. Why is Exact still the default? What evidence would justify flipping it, and how?

### 2.10 Follow-up: the cost that two guesses missed

Two plausible stories about the book's hot path were wrong. "It is cache misses" failed a depth sweep: cancel
cost was flat up to 10,000 orders. "Events are cheap" failed an isolated probe: 36-42 ns each, against 4-5 ns
written in place. All probe timings in this section are from an isolated probe; raw output not stored. Read
`docs/measurement/perf2-emission.md`, then `EventEmitter::append` in `emitter.hpp`.

Three lessons about measuring:
- *The instrument has a cost.* One clock read was 33-60 ns, a large share of the first per-op breakdown.
- *An impossible number is a bug in the benchmark.* 0.2 ns for a 128-byte write meant the compiler had deleted it.
- *Fix the decision rule before the data.* Every median paired ratio was above 1, yet only 4 of 10
  configurations passed the rule.

Defense questions:
1. Why does a flat cost from 500 to 10,000 orders argue against cache misses, and what does the rise at 40k show?
2. Why do paired runs resolve smaller differences than comparing replicate ranges? What can pairing not fix?
3. With ten configurations at p < 0.05, how many false wins would you expect if nothing had changed?
4. `append` returns a reference into a vector. When does it become invalid, and why is the emitter still safe?

### 2.11 Corrections (2026-12-15)

Recomputing the prose from the raw JSON found claims that were too strong. The result tables were right.
- §2.5 said the venue layer dominates the pool books, and gave 2–4× ranges.
- §2.8 said `pool_hashed` was not benchmarked, while §2.9 quoted its results.
- §2.9 said `pool_hashed` is 170× faster than sparse (two separate runs) and slower than dense (unresolved), and gave
  one table size for all workloads.
- §2.10 said every median improved. On W2 `exchange-seq` the "after" median is lower; only the paired ratio is above 1.

---

## Lesson 3 (M3): keeping a promise through a crash

### 3.1 Market concepts

**An acknowledgment is a promise.** When a venue tells you "filled, 3 @ 101", you act on it: you hedge, quote
elsewhere, report a position. If the venue then crashes and forgets the trade, you are hedged against something that
never happened. A lost *order* is an inconvenience. A lost *acknowledged trade* leaves two parties disagreeing about
who owes what. So the rule is not "never lose anything". It is **never lose anything you told someone about**.

**The gap between doing and telling.** The venue may have executed your order and crashed before answering. You cannot
tell that from an order that never arrived. You need a safe way to ask again: send the same command with the same
client command id. If it was recorded, you get `DuplicateAck`. If it was lost, it executes now, once.

**Sequence numbers.** Every event has a number, contiguous from 1. A listener that has seen event 41 and receives 43
knows exactly what is missing. AGORA checks this in its own journal. Public feed protocols rely on the same idea, which
you will meet in M4.

**The audit question.** "Why did my order not fill at 10:02?" must be answerable later, exactly. A record of every
command *and* every resulting event can answer it. A record of final positions cannot.

### 3.2 Computer-science concepts

**State machine replication in one process.** The exchange is deterministic (lesson 1), so its state is a pure function
of its commands. Store the commands and you can rebuild everything: book, queue positions, idempotency table, next ids.
We also store the events, which gives a second property: replay can *check* itself. If a changed engine produces a
different event, `replay_verify` names the first one that differs. With commands only, it would rebuild a different
history and nothing would notice.

**"Written" has three meanings.** Bytes can be (1) in our own buffer, (2) in the operating system's cache, or (3) on the
device. A process crash loses (1). A power failure loses (1) and (2). Only a sync (`fdatasync`, `FlushFileBuffers`)
moves data to (3), and even then we rely on the device being honest. The three durability modes correspond to what has
been reached when the events are released: nothing, (2), or (3).

**Output commit.** The order is: execute in memory, encode, write, sync, *then* release the events. Executing before
logging is safe, because in-memory state that nobody has seen can simply be thrown away. Releasing before the sync is
the bug.

**Group commit.** A commit of 256 commands took 258 µs on the benchmark machine, a commit of one took 143 µs. So
commands share a sync: throughput rises, and the first command of a batch waits longer for its answer (§3.6).

**Torn writes and checksums.** A crash can leave half a record. Each record has a CRC-32C over its body and a separate
one over its header. The separate one matters because the header holds the *length*. If a damaged length were believed,
corruption could look like "the record runs past the end of the file", which is the shape of a harmless crash. A CRC
detects accidents, not attackers: anyone can compute a valid CRC for a forged record.

**Crash or corruption?** Both leave a bad record, but the right reactions are opposite. After a crash, cut the
unfinished tail and continue. After corruption, stop, because acknowledged data may be gone. The file has to contain
evidence to tell them apart. Once a sync succeeds, the next batch begins with a `DURABLE_MARK` that says "everything
before me was synced". Damage before a mark cannot be an unfinished write, so it is refused with no override.

**The limit of that evidence.** A mark cannot cover its own batch: writing "this batch is synced" needs another sync. So
the *last* batch is never proven by the file alone. §3.4 shows a lost acknowledged command that the file cannot reveal.
Only a caller who knows the last acknowledged command can, through `require_ingress`.

**A failed sync is final.** On some systems the cache drops or forgets data after a failed sync, and the next sync then
reports success without it. So the writer never retries; it stops for good. Recovery rewrites the bytes it keeps before
trusting them (`Directory::rewrite`).

**Publishing a file.** A new chunk is written under a temporary name, synced, then renamed. A file with its final name
is therefore always complete, and half-made files can be deleted without thinking.

**Snapshots save time, not truth.** A snapshot is the state after command S, so recovery only replays what follows. The
commands before S are then not checked against the engine, which is why using one is opt-in. An unusable snapshot falls
back to an older one, then to a full replay.

**Testing what you cannot cause.** You cannot cut the power thousands of times, so `SimDirectory` simulates it. After a
simulated power loss, synced bytes stay and any subset of unsynced 512-byte sectors may survive. The test then crashes
at *every* file operation in turn. A simulation is only as good as its model, so a second test kills real processes.

### 3.3 What exists now (reading order, about 60 minutes)

1. `docs/domain/command-event-contract.md` §9: the promise, in one table.
2. `replay/include/agora/replay/frame.hpp`: the 24-byte record header. Why two checksums?
3. `replay/include/agora/replay/journal_format.hpp`, then `JournalEncoder::append` and `ChunkReader::next` in
   `replay/src/journal_format.cpp`. Find where `proven_end_` moves.
4. `replay/include/agora/replay/directory.hpp`: the complete list of file operations, each with its failure rule.
5. `replay/src/journal.cpp`, writer half: `append` (when is the mark written?), `flush`, `finish_chunk`, `guarded`.
6. `replay/include/agora/replay/journaled_exchange.hpp`: `submit`, `commit`, `release`. Check that nothing reaches
   `released` before `commit` succeeds.
7. `replay/src/journal.cpp`, recovery half: `inspect` (read-only, all decisions), `scan_later`, `recover` (repairs).
8. `replay/include/agora/replay/replayer.hpp`: `replay_verify`. It is short; read every line.
9. `tests/support/sim_directory.hpp`, then `tests/replay/test_recovery.cpp`, starting with "crash at every file
   operation".
10. `docs/adr/0010-journal-and-recovery.md` and `docs/measurement/m3-durability.md`.

### 3.4 A real trace

Build the project, then give the tool a directory that does not exist yet:

```sh
build/release/tools/agora_journal_trace trace-out
```

Four commands in batch-fsync mode, with a batch of **two**:

```
>>> command 1: src1 SELL 5 @ 101
    released now: 0 event(s)
>>> command 2: src2 BUY 3 @ 101
    released now: 5 event(s)
    ACCEPT o1 SELL 5@101
    REST o1 SELL 5@101
    ACCEPT o2 BUY 3@101
    TRADE x1 taker=o2 maker=o1 BUY 3@101 taker_left=0 maker_left=2
    FILL o2
```

Command 1 was executed at once, but its sender hears nothing until the batch is synced. Commands 3 and 4 form the second
batch. The process then "dies" without closing the journal. This is the file:

```
  offset  bytes  record
       0     64  file header
      64     83  #1 CONFIG
     147     86  #2 INSTRUMENT
     233    327  #3 TXN            command 1, 2 events
     560    440  #4 TXN            command 2, 3 events
    1000     48  #5 DURABLE_MARK   "bytes before 1000 were synced"
    1048    327  #6 TXN            command 3, 2 events
    1375    327  #7 TXN            command 4, 2 events
```

(The notes on the right are added here.) Check a size: 24 header + 24 prefix + 53 command + 2 × 113 events = 327.

After a restart, the client retries command 4 and gets `DUPACK ingress=4`: recorded, not executed twice. Then the tool
damages copies of this file:

| Damage | Verdict | Why |
|---|---|---|
| a) last 10 bytes missing | recovered up to command 3 | shaped like an interrupted write, after the last mark |
| b) same, caller says command 4 was acknowledged | refused, `MissingCommitted` | the caller knows more than the file |
| c) a bit flipped in command 4 | refused, `UnprovenDamage` | full length but wrong: a crash may or may not explain it |
| d) a bit flipped in command 1 | refused, `Corrupt` | before the mark, so it was certainly synced |

**Look hard at a).** Command 4 *was* acknowledged in step 1, and recovery dropped it and reported success. That is not a
bug in the rule: the file is identical to one left by a crash before the sync. It is the limit from §3.2, and the reason
`require_ingress` exists.

### 3.5 Design rationale

- **Why store events and not only commands?** They cost about three times the bytes, and they turn replay from
  "rebuild and hope" into "rebuild and prove".
- **Why no default durability mode?** Either default would mislead someone: a fast one loses data, a safe one hides its
  cost. The caller must choose.
- **Why refuse instead of repairing?** A wrong repair silently loses a trade. A wrong refusal costs an operator some
  time. We choose the error that someone notices.
- **Why save the cut tail to a `.bad` file?** Cutting is a judgment, so the evidence is kept.
- **Why a chunk chain?** Each chunk records the checksum of the previous chunk's CLOSE, so a missing, swapped or foreign
  file is noticed even when every file is valid on its own.
- **Why put files behind an interface?** It has ten operations: eight on the directory, two on an open file. That is
  small enough to simulate, and to fail at every single one.

### 3.6 Results (verified: raw data in `experiments/runs/20261215-linux-journal/`)

Rented virtual machine, w1-10k, `pool_dense`, medians of 5. The storage is virtual and unidentified, so these sync costs
do not transfer to other machines.

| Setup | Commands/s | Share of in-memory speed |
|---|---:|---:|
| Memory only | 4.49 M | 100% |
| Buffered, batch 256 | 0.72 M | 16% |
| BatchFsync, batch 256 | 0.42 M | 9% |
| BatchFsync, batch 1 | 0.0065 M | 0.15% |

- **The surprise is the second row.** Without any sync, writing the journal already costs five sixths of the speed. The
  sync was the obvious suspect, and it is not the largest cost at a batch of 256. Why encoding is this slow has not been
  measured.
- Two earlier mutation runs each let one injected bug through: a missing check for command-number gaps, and a CLOSE
  written before its data was synced. The tests were weak, not the code. Both gaps are closed, and 40 of 40 are caught.

### 3.7 Independent exercises (do these without AI assistance)

1. **Predict recovery.** Using only the file map in §3.4, write down the verdict and the last recovered command for:
   cut at 1375, 1200, 1040, 900, 100; flip a bit at 1010, 1050, 570. Then check each one, with a new directory name each
   time: `build/release/tools/agora_journal_trace out1 cut 1375`, then `... out2 flip 1010`. In which of them is an acknowledged
   command lost *without* a refusal?
2. **Find the cost of a sync.** Let one command cost `a + s/B` seconds at batch size B. Use the Buffered and BatchFsync
   rows of `m3-durability.md` to estimate `s` at B = 1, 16, 256 and 4096. Compare with the measured commit p50. Is `s`
   constant? Explain what you see.
3. **Mutation.** In `JournalWriter::flush`, delete `if (!file_->sync()) return false;`. Predict, before running: does
   `agora_replay_tests` notice? Does `agora_kill_tests`? Explain the difference, verify, then revert.
4. **Build the missing measurement.** The benchmark does not measure how long a command waits for its acknowledgment.
   Write down what you would measure, including how commands arrive. Then implement it and report the wait for batches
   of 1, 16, 256 and 4096.
5. **Extend the proof.** Design a change that closes the gap in §3.4 a) without the caller's help. State what it costs
   per batch, and which crash would still leave an unproven batch.

### 3.8 Oral defense questions

1. State the durability promise in one sentence. What may still be lost, and why is that acceptable?
2. Why is it safe to execute a command before logging it? What exactly must not happen before the sync?
3. What does each durability mode survive, and which layer holds the data in each case?
4. Why does the record header have its own checksum? Describe the failure that a single checksum would allow.
5. Why can a `DURABLE_MARK` not cover its own batch? What follows for the last batch in a file?
6. A client can choose the numbers in its commands. How could it try to forge a `DURABLE_MARK`, and what stops it?
7. Why is a failed sync never retried? What does recovery do differently because of this?
8. What does replay verification detect that a CRC cannot, and the reverse?
9. Why are snapshots opt-in? What would be lost if they were the default?
10. The simulator passes thousands of crash cases. Name two things it cannot tell you. What does the kill test add, and
    what does it still not cover?
11. A crash happens after the sync but before the events are released. What does the client see, and what happens on
    retry?
12. Someone says "just make fsync the default and the system is safe". What is missing from that claim?

### 3.9 Status labels

- **Verified (here):** checked replay on four engines; recovery after simulated process crash, power loss and I/O error
  at each file operation; 22,154 damaged bytes with none accepted; 40 real process kills on Linux with no acknowledged
  command lost; 40 of 40 injected bugs caught; the trace above and the answers to exercise 1.
- **Uncertain:** behavior after a *real* power cut, which was never tested; whether the benchmark machine's storage
  honors a flush; why encoding is slow.
- **Unimplemented:** deleting old chunks, streaming large chunks instead of loading them whole, protection against
  deliberately forged files, and the other limits in IMPLEMENTATION_STATUS A12. Market data (M4) and everything after it.

---

## Lesson 4 (M4): knowing what you do not know

### 4.1 Market concepts

**A feed is a story, and you rebuild the book from it.** The exchange does not send you its book. It sends what changed:
an order was added, traded, reduced, deleted or replaced. If you apply every message in order, you hold the same book
as the exchange, down to each order's place in the queue. Miss one, and you may hold a book that looks fine and is wrong.

**A stale book is worse than no book.** Suppose the best ask was taken and you did not hear about it. You still see a
cheap offer that is gone, so you "find" an opportunity exactly where you are blind. Research has the same trap: a
backtest on a book with silent holes earns money from errors. So the important output of a feed handler is not the book.
It is the answer to **may I believe this book right now?**

**What the public sees, and what it does not.** In the trace below, src4 buys 7 and takes two resting orders. The feed
reports two executions against `o1` and `o2`. It never says who bought, or that one order did both. The order src5 sends
and loses at once (immediate or cancel) leaves no message at all. A feed shows *displayed* orders and trades, so two
different markets can produce the same feed. That limits what any study of public data can claim.

**A print is not a book change.** ITCH reports trades against hidden orders (type `P`) and auctions (`Q`). Shares
changed hands, but no displayed order did, so the book stays as it is. Count them for volume, not for the book. An
execution can also be marked not printable: it changes the book and must be left out of the volume, because it is
counted again elsewhere. Mixing the two up gives a right book with wrong volumes, or the reverse.

**A replace gives up your place.** A new price or size through replace means a new order at the back of the queue. A
partial cancel (`X`) keeps the place. If you estimate queue position, which M6 and later will need, this difference is
the whole game.

### 4.2 Computer-science concepts

**Layers, each with one question.** Framing: where does each message start, and what number has it? Decoder: what does
it say? Books: can that be true of what I hold? Handler: may anyone believe the result? When ITCH arrived, only the
decoder was new.

**Datagrams promise nothing.** Feeds are usually multicast over UDP: one packet to many receivers, with no
acknowledgment. Packets can be lost, repeated or overtaken. The sender adds sequence numbers so that the *receiver* can
notice. MoldUDP64 numbers only the first message of a packet, and the rest are counted.

**Silence is ambiguous.** If the last packet of the day is lost, nothing follows that could reveal it. So a quiet sender
keeps saying "my next number is 10": a heartbeat. The end-of-session packet says the same. Both carry the *next*
number, which is why loss at the very end shows too.

**What to do after a gap.** Three honest choices: get the missing messages, start again from a snapshot, or stop. We stop
at the gap. The book stays right *as of* the last applied message and is marked `Gapped`. Continuing "for the other
orders" is not safe, because the missing message may have touched any of them. Skipping repeats by number is the same
idea as idempotency in lesson 1: each message counts once, however often it arrives.

**Three answers, not two.** A decoder can say: understood and applied; understood and irrelevant to the book; or *not
understood*. The third must stop everything. "Ignore what I do not know" is a good rule for a web page and a bad one
for a ledger, because the unknown message may have changed the book.

**Nothing here proves the bytes are right.** MoldUDP64 has no checksum of its own. In our fuzz test 377,664 damaged ITCH
messages were tried, and 258,963 of them, about two thirds, were still possible messages. Below us, Ethernet
frames have a checksum and UDP can carry one, and they catch most damage. Our code can only notice a *contradiction*, such as executing more than is
open, and perhaps much later.

**Independence is the test.** The reconstructor shares no code with the engines and never matches. If it agrees with the
exchange after every command, two different programs reached the same book. Had it used the engine's book, a shared bug
would agree with itself. The same idea was used again when the books were rewritten for speed: the slow, obvious version
became the reference for the fast one.

**Deleting from an open-addressing table.** Colliding keys sit in the next free slots, and a search stops at the first
empty one. If you just empty a slot, every key behind it in that run becomes invisible. So `OrderIndex::erase` moves
later entries back into the hole, but only those whose home slot allows it.

**Sorted blocks.** A sorted array is quick to search and slow to insert into; a tree is the reverse, because every step
waits for memory. `PriceLadder` keeps blocks of at most 128 sorted prices, and a sorted list of where each block starts.
An insert moves part of one block only. Asks are stored as `~price`, so that for both sides the best price is the
largest key. Why not `-price`? Because the smallest 64-bit integer has no negative.

**Overlapping the waits.** A load from main memory takes far longer than an addition, but a processor can wait for
several at once. One message at a time is a chain: slot, then order, then price level, each address known only after the
last load. A packet holds about 40 messages, so we run the first step for 16 of them, then the second step, and so on.

### 4.3 What exists now (reading order, about 60 minutes)

1. `feed/include/agora/feed/market_data.hpp`: `MdKind`, everything a feed can say. Then `publish` in
   `feed/src/market_data.cpp`: what the public is *not* told.
2. `feed/include/agora/feed/mold.hpp`: the packet layout, in nine lines of comment.
3. `feed/src/handler.cpp`, `on_packet`: the heart of this milestone. For each `return`, say what the receiver may believe.
4. `feed/src/reconstructor.cpp`: `add`, `take`, `apply`. Why does a replace add the new order *before* removing the old one?
5. `feed/include/agora/feed/order_index.hpp` (`erase`) and `price_ladder.hpp` (`find`, `insert`, `split`).
6. `docs/design/itch50-support.md`, then `ItchDecoder::decode` in `feed/src/itch.cpp`: what state must a decoder keep?
7. `tests/feed/test_feed.cpp`, "a channel that loses, repeats and reorders never yields a wrong book"; then
   `tests/feed/test_books.cpp`.
8. `docs/adr/0011-market-data-feed.md`, `docs/adr/0012-flat-books-for-the-feed.md` and
   `docs/measurement/perf4-feed-books.md`.

### 4.4 A real trace

```sh
build/release/tools/agora_feed_trace
```

Seven commands, and what the public is told:

```
src1 sells 5 @ 101
    message 1: ADD o1 SELL 5@101
src2 sells 4 @ 101
    message 2: ADD o2 SELL 4@101
src3 bids 3 @ 99
    message 3: ADD o3 BUY 3@99
src4 buys 7 @ 101
    message 4: EXECUTE o1 5 (x1)
    message 5: EXECUTE o2 2 (x2)
src5 buys 2 @ 100, immediate or cancel
    nothing is published
src2 moves its order to 2 @ 102
    message 6: REPLACE o2 -> o6 2@102
src3 moves its bid to 3 @ 102
    message 7: DELETE o3
    message 8: EXECUTE o6 2 (x3)
    message 9: ADD o7 BUY 1@102
```

The last two commands are both replaces. The first only rests, so it is published as one replace. The second trades, so
the public sees a deletion, an execution and what is left over as a new order.

The messages travel in six packets and an end-of-session packet (`E`). Packet 3 is overtaken by packet 4, and packet 5
arrives twice:

```
1   Live    applied up to 1 of 1 known   bids -  asks 101: o1x5;
2   Live    applied up to 2 of 2 known   bids -  asks 101: o1x5 o2x4;
4   Gapped  applied up to 2 of 5 known   bids -  asks 101: o1x5 o2x4;
3   Gapped  applied up to 3 of 5 known   bids 99: o3x3;  asks 101: o1x5 o2x4;
4   Live    applied up to 5 of 5 known   bids 99: o3x3;  asks 101: o2x2;
5   Live    applied up to 6 of 6 known   bids 99: o3x3;  asks 102: o6x2;
5   Live    applied up to 6 of 6 known   bids 99: o3x3;  asks 102: o6x2;
6   Live    applied up to 9 of 9 known   bids 102: o7x1;  asks -
E   Ended   applied up to 9 of 9 known   bids 102: o7x1;  asks -
```

Look at the fourth line. Packet 3 has arrived, yet the state is still `Gapped`: packet 4 was not kept, and the handler
remembers that messages 4 and 5 exist. `Live` would have been a lie.

Now flip **one bit** in packet 3, in the quantity (`agora_feed_trace 1 2 3q 4 5 6 E`):

```
3q  Live    applied up to 3 of 3 known   bids 99: o3x2;  asks 101: o1x5 o2x4;   <- NOT the exchange's book
4   Live    applied up to 5 of 5 known   bids 99: o3x2;  asks 101: o2x2;   <- NOT the exchange's book
5   Live    applied up to 6 of 6 known   bids 99: o3x2;  asks 102: o6x2;   <- NOT the exchange's book
6   Live    applied up to 9 of 9 known   bids 102: o7x1;  asks -
E   Ended   applied up to 9 of 9 known   bids 102: o7x1;  asks -
```

**The state says `Live` and the book is wrong.** Then `o3` is deleted, the error goes with it, and nothing is left to
find. The tool can mark these lines only because it also has the exchange's book. A real receiver does not. `Live`
means "no message is known to be missing". It does not mean "every byte was right". This is a documented limit
(IMPLEMENTATION_STATUS A15), and the reason the layers below must have checksums.

### 4.5 Design rationale

- **Why stop the whole channel after an impossible message?** It proves that the sender, the bytes or our understanding is
  wrong. Nothing limits that to one instrument.
- **Why not keep packets that arrive after a gap?** It would save retransmissions, and it needs a bounded buffer with its own
  failure rules. No measured workload asks for it yet.
- **Why two steps for ITCH?** The parser returns the fields exactly as sent and has no state, so it can be tested against
  the document byte by byte. Interpretation, with the symbol directory and the halts, is a separate and smaller problem.
- **Why no restart from a snapshot for ITCH?** A book image does not contain the directory or the halts, so the result would
  claim more than it knows. Nasdaq's snapshot service has its own document, which we have not read.
- **Why may our own format not be called ITCH?** It is simpler, so it never meets the cases that make ITCH hard. Calling it
  ITCH would be a false claim about what was tested.
- **Why keep prices sorted if a hash would be faster?** A book that cannot name its best price is not useful. Dropping that
  would win the benchmark by removing a feature.

### 4.6 Results (verified: raw data in `experiments/runs/20261216T1*-feed/`)

Rented virtual machine, one thread, one instrument, synthetic messages in memory. Full feed, million messages per
second, median of 10 processes. The target is 5.

| Workload | First books | Current books | Target |
|---|---:|---:|---|
| w1-10k | 7.3 | 14.0 | met |
| w1-100k | 4.1 | 9.7 | met |
| w2-100k, about 50,000 price levels a side | 1.6 | 4.95 | narrowly missed |

(Our own format. ITCH is slower on every workload here: 11.8, 8.6 and 4.82 now. The two columns come from different runs on a
machine whose speed drifts; the paired ratios are in `perf4-feed-books.md`.)

- **The guess was wrong.** Memory allocation looked like the cause of the slow books. A profile showed 9 to 18% for
  allocation, and 71 to 80% for finding orders and prices. Pools alone would have fixed the smallest part.
- **Two predictions failed, and are reported.** Prefetching was predicted to pass 5 M/s on w2-100k and reached 4.95. A
  refinement meant to help small books made them 6 to 8% slower, and was removed.
- The 20 M/s stretch goal allows 50 ns per message. Decoding alone takes about 35 ns (47 for ITCH).

### 4.7 Independent exercises (do these without AI assistance)

1. **Be the handler.** For each list of arrivals, write down the final state, "applied up to", and what is missing. Then
   run `build/release/tools/agora_feed_trace` with it.
   a) `1 2 3 4 E` b) `1 2 3 4 5` c) `6 1 2 3 4 5` d) `1 2 3s 4 3 4` e) `1 2 3 4k 5 4` f) `1 2 4k 3 4` g) `1q 2 3 4 5 6 E`
   (`s` cuts a byte, `k` damages the kind, `q` the quantity.) In b), packet 6 was sent and lost. What does the
   receiver know? Why do e) and f) end differently, although the same damaged packet arrives in both?
2. **Read the bytes.** The tool prints packet 1 in hex. Mark every field by hand, with its byte order. There are two byte
   orders in this packet: which layer uses which? Then write the 20 bytes of packet `E` yourself.
3. **Two copies of one feed.** Exchanges often send every packet twice, on separate routes A and B. Use the trace tool to
   show one arrival order in which a loss on A is invisible, and one in which the handler is `Gapped` for a while. Which
   change to the handler would shorten that time?
4. **Mutation.** In `FeedHandler::on_packet`, delete `if (highest_ >= next_) return state_ = FeedState::Gapped;`. Predict
   the output for `1 2 4 3 4` and for `1 2 3 4 E`, and which tests fail. Verify, then revert.
5. **A cheap alarm.** `agora_feed_trace 1 2 3 4 5q 6 E` ends with a bid of 102 and an ask of 102. Design a check that
   notices. When may it run, what would it miss, and why should it be an alarm and not a repair?
6. **Plan the next speedup.** At 4.95 M/s a w2-100k message takes about 202 ns, and decoding about 35 of them. How fast
   would the full feed be if decoding cost nothing? And if the rest became twice as fast? What does that tell you
   about where to work?

### 4.8 Oral defense questions

1. What exactly does `Live` promise, and what does it not promise?
2. Why does nothing after a gap get applied, even for other instruments?
3. Why do heartbeats carry the *next* sequence number instead of the last one sent?
4. A message type is unknown to your decoder. Why not skip it? When is skipping right?
5. What can two people who watch the same public feed never find out about the traders?
6. A trade against a hidden order and an execution marked not printable: what does each do to the book and to the volume?
7. Why does the reconstructor never match orders, even if the book looks crossed?
8. Your feed has no checksum. How can a flipped bit be noticed, and how can it never be noticed?
9. Why is it evidence that the reconstructor agrees with the exchange? What would that evidence still miss?
10. Explain deletion in an open-addressing table. What goes wrong if you only mark the slot empty?
11. Prefetching helped on w2-100k (about 50,000 price levels a side) and not on w1-100k (about 890). Suggest why, and
    say how you would test your explanation.
12. Someone says "AGORA supports Nasdaq ITCH 5.0 at 12 million messages per second". Correct every part of that sentence.

### 4.9 Status labels

- **Verified (here):** rebuilt books equal the exchange's in 35,003 comparisons (own format) and 36,404 (ITCH); no wrong
  book in 9,869 comparisons on a channel with loss, repeats and reordering; fast and simple books agree on 360,000
  messages; 83 of 83 injected bugs caught; the trace above, and the answers marked so.
- **Uncertain:** agreement with real Nasdaq data, because none was read; speed with many instruments; whether w2-100k
  reaches 5 M/s on a quiet machine.
- **Unimplemented:** any network code, retransmission requests, A/B feed handling beyond what exercise 3 shows, buffering
  after a gap, snapshots for ITCH, Nasdaq's other transports and file format. Everything from M5 on.
