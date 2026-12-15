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
10. `tests/unit/test_reference_matching.cpp` then `tests/property/test_properties.cpp` (+ `tests/support/`).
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
