# All engines on Linux, after perf steps 1 to 3

Commit `fd4b1c1`. `scripts/bench.py --replicates 5 --modes throughput --pin 2`. Rented virtual machine: 4 vCPU,
Debian 13, GCC 14.2, shared with unknown neighbours. M operations per second, median [min-max] of 5 interleaved
replicates. Higher is better. "Ratio" is `pool_dense` median / `ref` median.

**Book only**

| Workload | ref | pool_sparse | pool_dense | Ratio |
|---|---|---|---|---|
| w0 | 16.43 [15.98-16.51] | 20.84 [20.56-21.36] | 19.92 [19.23-19.98] | 1.2 |
| w1-10k | 3.31 [3.23-3.33] | 9.15 [9.12-9.23] | 13.53 [13.51-13.55] | 4.1 |
| w1-100k | 1.01 [0.65-1.20] | 6.58 [5.29-6.60] | 9.91 [6.88-10.38] | 9.8 |
| w2-100k | 0.89 [0.66-1.06] | 0.19 [0.19-0.20] | 4.06 [3.17-4.24] | 4.6 |
| w3-10k | 3.16 [3.08-3.17] | 9.12 [9.10-9.17] | 14.43 [14.09-14.58] | 4.6 |
| w4-10k | 3.43 [3.36-3.45] | 8.97 [8.53-9.07] | 10.96 [10.68-10.98] | 3.2 |

**Whole exchange, Exact idempotency**

| Workload | ref | pool_sparse | pool_dense | Ratio |
|---|---|---|---|---|
| w0 | 3.90 [3.63-3.94] | 4.18 [3.69-4.23] | 3.97 [3.61-4.19] | 1.0 |
| w1-10k | 2.03 [1.98-2.08] | 4.09 [3.53-4.45] | 4.77 [4.07-5.22] | 2.4 |
| w1-100k | 0.73 [0.48-0.83] | 2.85 [2.38-3.01] | 3.42 [2.78-3.82] | 4.7 |
| w2-100k | 0.80 [0.59-0.86] | 0.19 [0.18-0.19] | 2.31 [2.20-2.55] | 2.9 |
| w3-10k | 1.80 [1.74-1.86] | 3.66 [3.56-3.98] | 4.44 [4.03-4.63] | 2.5 |
| w4-10k | 1.88 [1.80-1.98] | 3.45 [3.12-3.70] | 3.76 [3.45-3.91] | 2.0 |

- On W1 to W4 the ranges of `pool_dense` and `ref` do not overlap. On w0 they overlap for the whole exchange: no
  difference is shown there.
- `pool_sparse` is still slower than the reference on W2 (many price levels), as on Windows.
- Sequenced mode, `pool_hashed` and latency were not part of this run.
- Do not compare with the Windows tables: other machine, other compiler.
- Raw files: `experiments/runs/20261215T122207Z-linux-engines-final/`. An earlier run with the rejected id map is
  kept as `20261215T115409Z-linux-engines/`. Both manifests mark the revision "dirty" because untracked result
  folders were present; the tracked source was unchanged.
- The manifests contain fixed notes written for the Windows laptop
  ("interactive workstation", "HIGH_PRIORITY_CLASS"); they do not apply to this machine.
