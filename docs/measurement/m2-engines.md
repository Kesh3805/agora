# M2 engine comparison: reference vs pool_sparse vs pool_dense

Evidence bundle: `experiments/runs/20261215T073151Z-m2/` (manifest, 360 raw JSON files, summary). Git
`05e2f3c`, Release `-O3 -DNDEBUG`, GCC 16.2.0, Intel i5-1135G7, Windows 11. 5 interleaved separate-process
replicates per configuration. **360/360 runs valid**: each run's events and final snapshot matched the reference
engine on the identical input, and book invariants held.

> **These numbers predate later changes.** Every ratio to the reference was measured before in-place event
> emission (`7999dd6`), which also changes the reference engine, and has not been re-measured. Memory figures
> also predate the order id map change in `6df2ceb` (ADR-0008 amendment).

**Read this first: the machine is noisy.** Min–max ranges across replicates are often 2–4× (shared
interactive laptop, no pinning, power plan not controlled). Below, a difference is called a "win" only when the
**ranges do not overlap**. Medians are given for orientation, not as precise ratios.

## Findings

1. **Zero heap allocations per operation** for both pool books, at both boundaries, on every workload
   (counted by a replaced global `operator new` inside the timed loop). The reference allocates
   1.2–1.7 times per op. Exchange-boundary runs are allocation-free because the idempotency table is now
   fixed-capacity.
2. **Book boundary: pool_dense beats the reference on every realistic-shape workload, with non-overlapping
   ranges:**

   | workload | ref median [range] M ops/s | pool_dense median [range] | median ratio |
   |---|---|---|---:|
   | w1-10k | 1.26 [0.38–2.24] | 6.38 [2.63–11.31] | 5.0× |
   | w1-100k | 0.18 [0.12–0.57] | 3.83 [1.39–6.09] | 21× |
   | w2-100k | 0.50 [0.42–0.64] | 1.31 [0.96–3.53] | 2.6× |
   | w3-10k | 0.96 [0.51–1.96] | 6.69 [3.04–12.74] | 7.0× |
   | w4-10k | 1.27 [0.43–1.83] | 7.30 [2.60–9.38] | 5.7× |

   The gap grows with depth (w1-10k → w1-100k): the reference's `std::list` cancel scan and tree walks degrade
   with occupancy, while the pool book's O(1) id lookup does not. The W1-100k ratio is the largest and also
   the least precise (reference range 0.12–0.57).
3. **Negative result: pool_sparse on W2 is ~60× slower than the reference** (0.008 vs 0.50 M ops/s; p99 service
   time about 1.06 ms against 9.2 µs). W2 has about 50k occupied levels per side at uniformly random positions,
   so most level births and deaths shift tens of thousands of vector entries. In isolation, an insert plus
   erase on a 50k-entry vector costs about 362 µs on this machine (from an isolated probe; raw output not stored). On
   the five narrow-band workloads (W0 included), pool_sparse and pool_dense ranges overlap everywhere, so
   neither wins. The medians differ most on W4: dense 7.30 [2.60–9.38] vs sparse 2.30 [1.89–6.89].
4. **Memory is the dense book's price.** W2 costs pool_dense **207 MB** (96 MB of `Level` per side for a
   4M-tick band), against 25 MB for pool_sparse and an 18 MB heap peak for the reference. Of these three,
   dense is the only engine whose footprint scales with band width instead of order count.
5. **At the exchange boundary, venue work is a large share of pool_dense's time, but not shown to be the larger
   share.** Excluding W2, pool_dense medians fall from 3.8–7.3 (book) to 2.7–3.7 (exchange) M ops/s on W1, W3 and
   W4. From those medians, venue work is 29–54% of per-command time (W1-100k 29%, W1-10k 42%, W3 48%, W4 54%).
   Replicate ranges overlap, so these shares are orientation only. W2 is unresolved: its exchange median (1.96) is
   above its book median (1.31). The reference falls by 25–60%, except on W1-100k, where its exchange median is
   the higher one. The hypothesis that the idempotency table (one random probe per command into a table of 1–2M
   slots) is a main term was tested later; see `perf1-idempotency.md`.
6. **Tails.** The worst sample over the 5 replicates of a configuration ranges from 4.9 to 1,343 ms for the
   reference, 0.45 to 626 ms for pool_sparse and 1.6 to 93 ms for pool_dense, which does not allocate in the
   loop. These are consistent with OS preemption on a shared machine, but that cause is **not verified**. The
   p99.9 columns are the more meaningful tail numbers here. W0 is not informative between pool engines
   (ranges overlap almost completely).

## What these numbers are not
Closed-loop service time on a synthetic, uniformly placed workload. Not latency under offered load, not a
model of any market, not comparable to the PRD's Stage 0 figures (A1). Clock resolution is 100 ns, so most p50
values are 1–5 clock ticks.

## Follow-ups (done)
- `pool_hashed`: a band-wide occupancy bitmap plus a price→level hash, aimed at W2 without dense's memory cost.
  Measured in `20261215T082412Z-hashed` and `20261215T092823Z-perf1`.
- Exchange-boundary overhead: measured in `perf1-idempotency.md`.

## Corrections (2026-12-15)
No results table or raw file changed. Corrected after recomputing the prose from the raw JSON:
- Finding 3 said dense wins W4 against sparse. The ranges overlap, so it now says neither wins.
- Finding 4 said 96 MiB per side. It is 96 MB (4,000,000 × 24 bytes).
- Finding 5 said the venue layer dominates the pool books, compared different workload sets, and said the reference
  changes much less. It now gives 29–54% for pool_dense without W2, and the reference's own drop.
- Finding 6 said maxima were 4–93 ms for every engine. It now gives each engine's range, up to 1,343 ms.
