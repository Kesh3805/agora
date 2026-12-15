# Performance step 2: building events in place

Evidence: `experiments/runs/20261215T104357Z-perf2-emission/` (200 runs, all valid; before and after produced
identical checksums in every pair). Before: `bce7af7`. After: `7999dd6`. Release -O3, GCC 16.2.0, i5-1135G7,
pinned to CPU 2. Probe sources: `experiments/probes/` (not part of the build).

## How the cost was found
Every timing in this section is from an isolated probe; raw output not stored.

1. **Hypothesis: cache misses dominate.** Tested by varying depth on the W1-10k price shape. Cancel cost was flat from
   500 to 10,000 resting orders (121-127 ns as timed), then 205 ns at 40k and 278 ns at 100k. So the hypothesis
   holds only for deep books; at 10k and below a fixed cost dominates.
2. **The instrument was a large part of it.** One `steady_clock` read costs about 33-60 ns here, and every
   per-op timing above includes one. The per-op figures are therefore upper bounds.
3. **Fixed costs in isolation** (median of 7 loops of 2M iterations, two executions):

   | part | ns |
   |---|---:|
   | emit one event: build on the stack, then `push_back` | 36-42 |
   | write the same event directly in the buffer | 4-5 |
   | id map find + erase + insert, capacity 13,524 | about 41 |

   The id map row is for the layout before `6df2ceb` (24-byte slots, at most 1/2 full). The in-place probe
   writes slightly fewer envelope fields than the real emitter, so 4-5 ns is a little optimistic. A first
   version of this probe reported 0.2 ns because the compiler removed the work; it was discarded and repeated
   with an optimization barrier.

Suspected mechanism: store-forwarding stalls when the copy reloads bytes just written by narrower stores.
**Not verified** (no hardware counters available on this setup).

## End-to-end result (paired A/B, pool_dense, 10 pairs)
Rule fixed before the run: WIN needs p < 0.05 on a two-sided sign test, i.e. at least 9 of 10 pairs.

| workload | boundary | before | after (M ops/s) | paired ratio, median [range] | faster | verdict |
|---|---|---:|---:|---|---|---|
| w1-10k | book | 8.80 | 9.30 | 1.18x [0.74-1.55] | 7/10 | unresolved |
| w1-10k | exchange-seq | 6.23 | 7.35 | 1.20x [0.86-1.65] | 9/10 | **win** |
| w1-100k | book | 4.21 | 4.99 | 1.23x [0.89-1.61] | 8/10 | unresolved |
| w1-100k | exchange-seq | 3.71 | 4.64 | 1.17x [0.48-2.08] | 8/10 | unresolved |
| w2-100k | book | 2.82 | 3.11 | 1.09x [0.84-1.27] | 8/10 | unresolved |
| w2-100k | exchange-seq | 2.47 | 2.41 | 1.02x [0.80-1.18] | 5/10 | unresolved |
| w3-10k | book | 8.75 | 10.89 | 1.21x [1.01-2.47] | 10/10 | **win** |
| w3-10k | exchange-seq | 6.91 | 8.31 | 1.21x [0.69-1.42] | 8/10 | unresolved |
| w4-10k | book | 6.60 | 8.09 | 1.20x [1.04-1.99] | 10/10 | **win** |
| w4-10k | exchange-seq | 4.92 | 5.92 | 1.23x [0.95-1.89] | 9/10 | **win** |

**4 wins, 6 unresolved, 0 losses.** Ten configurations were tested without correction. Under a Bonferroni
correction (p < 0.005) only the two 10/10 rows (W3 and W4, book boundary) remain.

## Caveats
- The reference engine uses the same emitter and should also be faster. It was not measured here, so the
  ratios to the reference in `m2-engines.md` and `perf1-idempotency.md` describe the code **before** this change
  and must not be combined with these numbers.
- Synthetic workloads, closed loop, shared laptop, one compiler.

## Corrections (2026-12-15)
No result changed. The probe timings are now marked as having no stored raw output, and the id map row as describing
the layout before `6df2ceb`.
