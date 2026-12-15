# Lesson 1 — model answers (read after attempting OWNER_GUIDE §1.6–1.7)

## Exercise 1 (complexity, allocations)
- Add non-crossing order: `std::map` lookup/insert of the level O(log L), `list::push_back` O(1), index
  insert O(log n). Total O(log L + log n).
- Cancel: index lookup O(log n), level lookup O(log L), **linear scan of that level's list O(q)** where q is
  the queue length, then erases. Worst case O(n) if everything is at one price. (An optimized book replaces
  the scan with an O(1) handle — that is M2.)
- Sweep of k levels, m orders: each maker O(1) to fill + O(log n) index erase; each emptied level O(1)
  amortized erase from `begin()`. Total O(m log n + k).
- W0 allocations: BUY rests → new level node (map) + list node + index node = 3; SELL crosses, frees all,
  allocates nothing. (3 + 0) / 2 = **1.5 per op** — matching the measured 1.50. On the exchange boundary
  each op also inserts one idempotency-table node: 2.5 per op, measured 2.50.

## Exercise 2 (hand trace)
(a) FOK BUY 12@101: acceptable liquidity = 5+5+5 = 15 ≥ 12 → executes:
`ACCEPT o5 BUY 12@101`, `TRADE x1 taker=o5 maker=o1 BUY 5@100 taker_left=7 maker_left=0`, `FILL o1`,
`TRADE x2 taker=o5 maker=o2 BUY 5@100 taker_left=2 maker_left=0`, `FILL o2`,
`TRADE x3 taker=o5 maker=o3 BUY 2@101 taker_left=0 maker_left=3`, `FILL o5`.
(b) IOC SELL 4@98: bids are o4 3@99 → `ACCEPT o6 SELL 4@98`,
`TRADE x4 taker=o6 maker=o4 SELL 3@99 taker_left=1 maker_left=0`, `FILL o4`, `CANCEL o6 SELL 1@98 IocResidual`.
(c) o2 no longer exists (filled in (a)) → `REJECT UnknownOrder o2`. If you expected a REPLACE, re-read (a).

## Defense answers (key points)
1. Exactness of equality and sums; `validate` proves `|price|×max_qty`, `capacity×max_qty` and `max−min` fit
   in int64, so no later product/sum overflows. Skipping it allows silent wrap-around (UB for signed ints).
2. Key `(source, cid)` is found, payloads differ → `REJECT DuplicateConflict`; nothing else changes. A rejected
   command consumes its id so a client can never have one id mean two different requests over time; a retry
   of the rejected command returns `DUPACK` referencing the original outcome.
3. Price selection picks the level (`map::begin()` thanks to the comparator); FIFO picks within the level
   (`list::front()`). Price is O(1) at `begin()` after O(log L) maintenance; FIFO is O(1).
4. FOK is all-or-nothing; executing first would emit trades and mutate makers that you would then have to
   "un-trade" — events already published cannot be retracted, and a rollback path is a second, rarely
   exercised code path. Preflight keeps the operation atomic.
5. `REPLACE old->new`, then `TRADE`s against bids from the highest while bid ≥ new price, maker `FILL`s, then
   `FILL new` or `REST new`. The replacement is a fresh GTC with new priority.
6. `std::map::erase(it)` invalidates only `it`; `match_against` erases a level after its loop, and takes
   `begin()` again each iteration. `std::list::pop_front/erase` invalidates only the erased node; `maker` is a
   reference to the front node and is not used after `pop_front`. `remove` copies the order before erasing.
7. Rejected (`BookCapacityExhausted`). For: one O(1) pre-mutation check, atomic, simple to reason about. Against:
   refuses orders that would not need a slot; a preflight (like FOK's) could admit them at O(levels) cost.
8. Unordered container iteration; implementation-defined distributions; unspecified argument evaluation order;
   (also) uninitialized memory, wall-clock time, thread scheduling, floating-point contraction/FMA differences.
9. Two engines can share the same misconception; equality proves agreement, not correctness. The auditor
   derives state from events by different logic (conservation, independent price-time view), and handwritten
   traces encode human intent.
10. Includes: `RefBook::submit`, event construction, consumption loop, two clock reads, 100 ns quantization.
    Excludes: validation/idempotency (book boundary), I/O, persistence, network, strategy, queueing. Closed
    loop never waits behind earlier work, so queueing delay — the main source of tail latency under bursts —
    is absent (coordinated omission).
11. The auditor did not know TIF or liquidity, so "FOK partially executed then residual-canceled" looked like a
    valid IOC. Now Accepted carries TIF and the auditor checks FOK liquidity from its own book view.
12. Behaviour the standard leaves undefined; the compiler may assume it never happens. `const auto& x =
    *f();` binds to storage inside a temporary `optional` that dies at the end of the declaration; reading
    `x` afterwards is UB. Debug happened to leave the bytes intact; `-O3` reused them.
