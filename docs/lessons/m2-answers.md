# Lesson 2 (M2): model answers

Attempt the exercises and questions in `OWNER_GUIDE.md` §2.6–2.7 first. Answers marked **(verified)** were
checked by running code; all others are derivations you should be able to reproduce.

## Exercises

### 1. Complexity
L = occupied levels on the side, B = band width in ticks, m = orders consumed, k = levels consumed.

| Operation | Dense (bitmap) | Sparse (sorted vector) |
|---|---|---|
| rest at a new price | O(log₆₄ B) bitmap set + O(1) link | O(log L) search + **O(L) shift** |
| rest at an existing price | O(1) array index + O(1) link | O(log L) search + O(1) link |
| cancel by id | O(1) hash + O(1) unlink (+ O(log₆₄ B) if the level empties) | O(1) hash + O(log L) search + **O(L) shift** if the level empties |
| sweep k levels / m orders | O(m + k·log₆₄ B) | O(m + k·log L), and erasing the best level is O(1) because it is at the back |
| FOK preflight | O(k) aggregate reads (each next level found via the bitmap) | O(k) reverse iteration |

Prediction: on W1 (a few hundred levels near the touch) both are fast, and dense wins on constant factors. On
W2 (about 50k levels, uniform insert positions), sparse pays an average shift of about L/2 entries on every
level birth or death, so it collapses. On W4 (sweeps), both do O(m) node work and dense's array indexing beats
sparse's binary search.

### 2. Hash map by hand (h(k) = k mod 8)
Inserts: 3→slot 3, 11→4 (3 taken), 19→5, 4→6 (4, 5 taken).
Erase 11 with backward shift: hole = 4. Slot 5 holds 19 (home 3), and 3 is not in (4, 5], so it moves to 4 and
the hole becomes 5. Slot 6 holds 4 (home 4), and 4 is not in (5, 6], so it moves to 5 and the hole becomes 6.
Slot 7 is empty, so stop. Final: `3:3, 4:19, 5:4`.
Then insert 27 (home 3): it lands in slot 6, and `find(19)` probes slots 3 and 4, **2 probes**.
With tombstones: after erase, `3:3, 4:TOMB, 5:19, 6:4`. Insert 27 lands in 4 if tombstones are reused, otherwise
in 7. Either way `find(19)` probes 3, 4 and 5, **3 probes**, and the extra probe never goes away until a rebuild.

### 3. Reading `idx` after `ids_.erase`
`h` points *into the hash table's slot array*. `erase` may backward-shift another entry into that slot, or mark
it unused. Reading `h->index` afterwards therefore returns **another order's slot** (if a shift happened) or a
leftover value (if not). It is **sometimes wrong**: only when the erased key's cluster has a later entry that
moves back. When wrong, `pool_.release` frees the wrong slot. `check_invariants` then reports "dead node linked"
or "pool slots in use != resting orders", and the oracle shrinks it. See the verification note at the end of
this file.

### 4–5
Open-ended. Exercise 4 is acceptable only if `agora_oracle_tests` passes unchanged and every slower result is
reported.

## Oral defense questions

1. The same events, field for field, for every command, and the same snapshots, checked every 32 commands
   and at the end. It is backed by (a) the lockstep comparison against `RefBook`, (b) each book's
   `check_invariants`, and (c) the `EventAuditor`, plus the 27 handwritten traces per engine. Hashes only say
   *that* two streams differ, while field comparison with `first_divergence` says *where*, which is what makes
   shrinking and diagnosis possible.
2. Slot reuse lets an old reference silently denote a new object. The cost is 4 bytes per node, plus one compare
   per resolve. The generation wraps only after 2³² reuses of *one* slot while an old handle is still held. The
   book never keeps handles past release (the id map entry is erased first), and lookups also compare
   `OrderId`, so a wrap would need two independent failures.
3. Removing an entry from a probe chain would make later keys in the chain unreachable. The table is at most
   half full (size is the next power of two ≥ 2 × capacity), which keeps expected probe lengths short and
   guarantees an empty slot exists, so every probe loop terminates.
4. It climbs from the word containing i to the first summary level that has a set bit at or after i's position,
   then descends, taking the lowest set bit at each level (`countr_zero`). It depends on *summary bit set ⇔ child
   word nonzero*. P6 broke that invariant, and the descent then computed a garbage index and crashed with no
   diagnosis. Debug builds now check the invariant and throw, so the failure is reported and shrunk.
5. The memory is about 24 bytes per tick per side for `Level` (three uint32 + pad + int64) plus about 1 bit for
   the bitmap. At 2²² ticks that is ≈ 100 MB per side. More would be silently enormous, and a silent fallback would
   make "dense" results measure a different structure.
6. Matching consumes the best level most often, and erasing the *last* element of a vector is O(1), so the best
   goes at the back. Best → worst would make every level a sweep consumes cost a full O(L) shift.
7. The PRD requires negative results. Hiding W2 would let a reader believe "pool books are faster" in general,
   when the truth is conditional on book shape. It would also erase the evidence motivating exercise 4.
8. Checking inside the loop would add work that differs between engines and is not part of the operation, which
   distorts exactly what is being compared. The checksum fold of every event is inside the loop (event
   consumption is part of the boundary). The comparison and invariant walk come after.
9. Separate processes give each run a fresh heap, allocator state and caches. Interleaving spreads slow drift
   (thermal throttling, background jobs, power-plan changes) across all engines instead of biasing whichever
   ran last.
10. Not directly. The rule protects command atomicity, and a pool cannot grow either, so the pool book
    *depends* on the rule. A preflight that admits fillable GTC orders when full would need the FOK-style
    liquidity sum, which the pool book has in O(k).
11. The global `operator new` is replaced, and the bench reports the number of calls inside the timed loop
    divided by measured ops. It is 0.000 for both pool books at both boundaries. Construction, prefill,
    `snapshot()` and the reference expectation all allocate and are outside the timed region.
12. Latency under offered load (queueing; coordinated omission), and the cost of everything outside the book
    boundary: network, kernel, serialization, journal, risk checks and strategy.

## Verification note
Exercise 3 **(verified)** on 2026-12-15: with the read moved after `ids_.erase`, all 122 unit test cases still
passed. The lockstep oracle failed on seed 1 at command 148 ("pool_sparse self-check") and shrank it to
**8 commands**, failing with `PoolBook: stale handle in id map`. The file was restored byte-identical. Lesson:
bugs that depend on hash-table layout appear only under varied interleavings, which is why the oracle exists.
