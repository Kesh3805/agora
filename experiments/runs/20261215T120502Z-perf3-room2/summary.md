# Paired A/B — 20261215T120502Z-perf3-room2

before `6b5532f` vs after `f26255c+Room=2`; 10 pairs, pinned to CPU 2; 10 configurations, no multiple-comparison correction; failures: 0

| workload | engine | boundary | before M ops/s | after M ops/s | paired ratio median [range] | after faster | p | verdict |
|---|---|---|---:|---:|---|---|---:|---|
| w1-10k | pool_dense | book | 12.68 | 13.56 | 1.07x [1.04-1.10] | 10/10 | 0.002 | WIN |
| w1-10k | pool_dense | exchange-seq | 10.43 | 10.58 | 1.02x [1.01-1.05] | 10/10 | 0.002 | WIN |
| w1-100k | pool_dense | book | 9.20 | 9.95 | 1.04x [0.96-1.76] | 7/10 | 0.344 | UNRESOLVED |
| w1-100k | pool_dense | exchange-seq | 5.92 | 7.27 | 1.19x [0.88-1.53] | 9/10 | 0.021 | WIN |
| w2-100k | pool_dense | book | 3.58 | 3.90 | 1.04x [0.89-1.15] | 6/10 | 0.754 | UNRESOLVED |
| w2-100k | pool_dense | exchange-seq | 3.10 | 3.15 | 1.02x [0.90-1.08] | 8/10 | 0.109 | UNRESOLVED |
| w3-10k | pool_dense | book | 14.19 | 14.51 | 1.03x [1.00-1.05] | 9/10 | 0.021 | WIN |
| w3-10k | pool_dense | exchange-seq | 11.18 | 11.33 | 1.01x [0.99-1.15] | 9/10 | 0.021 | WIN |
| w4-10k | pool_dense | book | 10.66 | 10.89 | 1.02x [1.01-1.03] | 10/10 | 0.002 | WIN |
| w4-10k | pool_dense | exchange-seq | 8.28 | 8.36 | 1.01x [0.98-1.02] | 7/10 | 0.344 | UNRESOLVED |

