# Perf step 3: the order id map

**Result: the version first committed made the engine slower at 100k resting orders, and was reverted. What
remains saves memory and is at best slightly faster.**

| Version | Slot | At most full | Table for 126,024 orders |
|---|---|---|---|
| before (`6b5532f`) | 24 B | ½ | 6.3 MB |
| quarter (`6df2ceb`, measured at `f26255c`) | 16 B | ¼ | 8.4 MB |
| half (now) | 16 B | ½ | 4.2 MB |

Sizes are computed from slot size and count.

## Why a quarter was tried
In an isolated probe (raw output not stored) collisions, not hash arithmetic, dominated the map's cost, and the
quarter-full table cut map time by about 26–38%. The probe touched only the map. In the engine, the map shares the
caches with orders and price levels.

## Method
`scripts/bench_ab.py`, engine `pool_dense`, 10 pairs, order alternated within pairs, pinned to one CPU. Machine: a
rented virtual machine (4 vCPU, Debian 13, GCC 14.2), shared with unknown neighbours. Absolute rates moved between
runs by almost 2× (the same "before" binary gave 5.06 and 9.20 M ops/s on w1-100k), so only ratios within a pair
are used.

**Rule, fixed before the comparisons were read.** A control run of one binary against itself gave median ratios of
0.97–1.06× and one false LOSS at 1 of 10 pairs. So a difference counts only if all 10 pairs agree *and* the median
lies outside 0.97–1.06×. The script's own verdict column uses the weaker sign test alone; it is not used here.

## Results
Median paired ratio [range], pairs in which the new version was faster. Above 1 is faster.

| Workload | Boundary | quarter / before | half / before | half / quarter |
|---|---|---|---|---|
| w1-10k | book | 1.09 [0.99–1.13] 9/10 | **1.07 [1.04–1.10] 10/10** | 0.97 [0.94–1.03] 1/10 |
| w1-10k | exchange-seq | 1.09 [0.93–2.33] 8/10 | 1.02 [1.01–1.05] 10/10 | 0.94 [0.92–1.01] 1/10 |
| w1-100k | book | **0.78 [0.39–0.96] 0/10** | 1.04 [0.96–1.76] 7/10 | **1.32 [1.05–2.29] 10/10** |
| w1-100k | exchange-seq | 0.95 [0.45–1.10] 2/10 | 1.19 [0.88–1.53] 9/10 | 1.17 [0.80–1.68] 8/10 |
| w2-100k | book | 0.97 [0.86–1.05] 4/10 | 1.04 [0.89–1.15] 6/10 | 1.09 [0.96–1.41] 9/10 |
| w2-100k | exchange-seq | 1.06 [0.76–1.86] 6/10 | 1.02 [0.90–1.08] 8/10 | 1.12 [0.95–1.40] 9/10 |
| w3-10k | book | 1.08 [0.86–1.13] 8/10 | 1.03 [1.00–1.05] 9/10 | 0.92 [0.90–1.13] 1/10 |
| w3-10k | exchange-seq | 1.07 [0.88–1.15] 8/10 | 1.01 [0.99–1.15] 9/10 | 0.94 [0.91–1.01] 1/10 |
| w4-10k | book | 1.09 [1.00–1.16] 9/10 | 1.02 [1.01–1.03] 10/10 | 0.92 [0.90–1.17] 1/10 |
| w4-10k | exchange-seq | 1.05 [0.87–1.13] 7/10 | 1.01 [0.98–1.02] 7/10 | 0.94 [0.91–1.05] 1/10 |

Bold: meets the rule.

## Reading
- Quarter full met the rule once, as a loss. The third column repeats that finding on fresh data.
- Half full met it once, as a gain just outside the control's range, and lost nowhere.
- At 10k orders a quarter full may well be 3–8% faster: all six medians point that way. No single one meets the
  rule. Choosing the fill by capacity was not tried.
- The likely cause is cache and TLB misses in the larger table. No hardware counters were read, so this is a
  hypothesis.

## Limits
- "Half" was chosen after the quarter-full result was known; its two comparisons are new runs.
- One machine, one engine, throughput only.
- Raw files in `experiments/runs/`: `20261215T114324Z-linux-aa` (control), `20261215T114838Z-perf3-id-map` (quarter /
  before), `20261215T120502Z-perf3-room2` (half / before), `20261215T120915Z-perf3-room2-vs-room4` (half / quarter).
  "Room=2" is half full and "Room=4" a quarter; the half-full binary was `f26255c` with that one constant changed.
