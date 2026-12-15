# Performance step 1: Sequenced idempotency and pool_hashed (pinned run)

Evidence: `experiments/runs/20261215T092823Z-perf1/` (manifest, 540 raw JSON files, summary). Git `bb8df65`,
Release `-O3 -DNDEBUG`, GCC 16.2.0, i5-1135G7, Windows 11. Every process pinned to CPU 2 with
`HIGH_PRIORITY_CLASS` (process-local; no system setting changed). 5 interleaved replicates per configuration.
**540/540 runs valid**: events and final snapshot equal the reference engine's (same input, same mode, same
process), and book invariants held.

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

The gain matches the isolated probe's prediction: removing the per-command random probe into a ~48 MB table.
On pool_dense, the exchange boundary now keeps **~70–80% of book-boundary throughput on W1-10k and W3**
(7.53 / 9.25 and 7.22 / 10.35), against ~35–45% with Exact.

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
medians favour hashed (4.55 vs 2.55) and W3/W4 exchange medians favour dense, but neither is resolved here.
The memory difference *is* certain (W2: 30 MB vs 207 MB; see the `20261215T082412Z-hashed` run).

## Caveats
- Still a shared laptop. Pinning narrowed some reference ranges, but pool-engine ranges remain 1.5–3× wide.
- These medians are higher than the unpinned M2 run's (e.g. pool_dense W1-10k book: 9.25 vs 6.38), but the
  two runs were not interleaved, so **no claim is made that pinning caused the difference.**
- Synthetic workloads, closed loop, no I/O, journal, network or risk (see `m2-engines.md`).
- Sequenced mode's benefit assumes increasing per-source ids (true for these workloads, which contain no
  retries). Retry-heavy flows are covered for *correctness* by the tests, not measured here.
