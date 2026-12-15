# Performance step 1: Sequenced idempotency and pool_hashed (pinned run)

Evidence: `experiments/runs/20261215T092823Z-perf1/` (manifest, 540 raw JSON files, summary). Git `bb8df65`,
Release `-O3 -DNDEBUG`, GCC 16.2.0, i5-1135G7, Windows 11. Every process pinned to CPU 2 with
`HIGH_PRIORITY_CLASS` (process-local; no system setting changed). 5 interleaved replicates per configuration.
**540/540 runs valid**: events and final snapshot equal the reference engine's (same input, same mode, same
process), and book invariants held.

> **These numbers predate later changes.** Every ratio to the reference was measured before in-place event
> emission (`7999dd6`), which also changes the reference engine, and has not been re-measured. Memory figures
> also predate the order id map change in `6df2ceb` (ADR-0008 amendment).

Rule used below: a difference is a **win** only if the replicate **ranges do not overlap**. Other median
differences are reported as "median only".

## 1. Sequenced vs Exact idempotency (pool_dense, M ops/s, median [min–max])

| workload | `exchange` (Exact) | `exchange-seq` (Sequenced) | median ratio | verdict |
|---|---|---|---:|---|
| w0 | 3.98 [1.65–4.36] | 6.87 [3.08–7.56] | 1.7× | median only |
| w1-10k | 4.02 [1.64–4.37] | 7.53 [4.55–7.60] | 1.9× | **win** |
| w1-100k | 3.05 [1.41–3.39] | 4.33 [3.43–4.99] | 1.4× | **win** |
| w2-100k | 2.27 [1.45–2.41] | 2.94 [2.27–3.06] | 1.3× | median only (touching ranges) |
| w3-10k | 3.55 [1.61–4.81] | 7.22 [3.89–8.41] | 2.0× | median only |
| w4-10k | 3.68 [2.91–3.88] | 4.76 [1.75–6.44] | 1.3× | median only |

Sequenced mode removes a per-command random probe into a table of 1–2M slots (about 25 MB on W1-10k, W3 and W4;
about 50 MB on W0, W1-100k and W2). The predicted saving was 85–105 ns per command (from an isolated probe; raw
output not stored). The medians above give 97 ns on W1-100k, 100 on W2 and 105 on W0, which agree; 116 on W1-10k
and 143 on W3, which are larger; and 62 on W4, which is smaller. On pool_dense, the exchange boundary in this
run keeps **81% of book-boundary throughput on W1-10k and 70% on W3** (7.53 / 9.25 and 7.22 / 10.35), against
43% and 34% with Exact.

## 2. Optimized venue vs reference venue (exchange boundary, M ops/s)

The reference engine with the default Exact mode is the M1 baseline; it is compared with pool_dense in
Sequenced mode. **Different idempotency modes:** this is a whole-venue comparison, labelled as such.

| workload | ref, Exact | pool_dense, Sequenced | median ratio | verdict |
|---|---|---|---:|---|
| w1-10k | 1.07 [0.41–1.41] | 7.53 [4.55–7.60] | 7.0× | **win** |
| w1-100k | 0.39 [0.27–0.50] | 4.33 [3.43–4.99] | 11× | **win** |
| w2-100k | 0.40 [0.17–0.56] | 2.94 [2.27–3.06] | 7.3× | **win** |
| w3-10k | 1.25 [1.01–1.34] | 7.22 [3.89–8.41] | 5.8× | **win** |
| w4-10k | 1.39 [1.15–1.42] | 4.76 [1.75–6.44] | 3.4× | **win** |

Zero heap allocations per command for pool_dense and pool_hashed at every boundary.

## 3. Service time (closed loop, ns, median of per-replicate p50 / p99 / p99.9; 100 ns clock)

| workload | ref, `exchange` | pool_dense, `exchange-seq` |
|---|---|---|
| w1-10k | 700 / 3,000 / 10,000 | 300 / 1,100 / 3,500 |
| w1-100k | 1,100 / 8,100 / 27,400 | 200 / 700 / 2,900 |
| w2-100k | 1,900 / 6,000 / 22,900 | 400 / 1,400 / 4,600 |
| w3-10k | 800 / 4,900 / 10,300 | 200 / 400 / 2,400 |
| w4-10k | 700 / 6,200 / 13,700 | 200 / 900 / 3,300 |

## 4. pool_hashed vs pool_dense
Ranges overlap on every workload and boundary, so there is **no speed claim either way**. W1-100k book-boundary
medians favour hashed (4.55 vs 2.55) and W3/W4 exchange medians favour dense in Exact mode, but W4 reverses in
Sequenced mode (hashed 5.41 vs dense 4.76). None of these is resolved here.
The memory difference *is* certain (W2: 30 MB vs 207 MB; see the `20261215T082412Z-hashed` run).

## Caveats
- Still a shared laptop. Pinning narrowed some reference ranges, but pool-engine ranges remain 1.2–4.2× wide.
- Some of these medians are higher than the unpinned M2 run's (pool_dense W1-10k book: 9.25 vs 6.38) and some
  are lower (W1-100k book: 2.55 vs 3.83; W4 book: 6.51 vs 7.30). The two runs were not interleaved, so **no
  claim is made that pinning caused any difference.**
- Synthetic workloads, closed loop, no I/O, journal, network or risk (see `m2-engines.md`).
- Sequenced mode's benefit assumes increasing per-source ids (true for these workloads, which contain no
  retries). Retry-heavy flows are covered for *correctness* by the tests, not measured here.

## Corrections (2026-12-15)
No results table or raw file changed. Corrected after recomputing the prose from the raw JSON:
- Section 1 said the gain matches the probe's prediction. It does on W0, W1-100k and W2 only; all six savings are
  now listed.
- Section 1 gave the table as ~48 MB for every workload. It is about 25 MB at 10k depth.
- Section 1 said ~70–80% and ~35–45% of book throughput. It now gives 81% and 70%, against 43% and 34%.
- Section 4 said W3/W4 exchange medians favour dense. On W4 that holds in Exact mode only.
- Caveats said pool ranges were 1.5–3× wide (now 1.2–4.2×) and that medians were higher than M2's (now: some are).
