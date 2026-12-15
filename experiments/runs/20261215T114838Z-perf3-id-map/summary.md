# Paired A/B — 20261215T114838Z-perf3-id-map

before `6b5532f` vs after `f26255c`; 10 pairs, pinned to CPU 2; 10 configurations, no multiple-comparison correction; failures: 0

| workload | engine | boundary | before M ops/s | after M ops/s | paired ratio median [range] | after faster | p | verdict |
|---|---|---|---:|---:|---|---|---:|---|
| w1-10k | pool_dense | book | 12.54 | 13.11 | 1.09x [0.99-1.13] | 9/10 | 0.021 | WIN |
| w1-10k | pool_dense | exchange-seq | 10.20 | 11.18 | 1.09x [0.93-2.33] | 8/10 | 0.109 | UNRESOLVED |
| w1-100k | pool_dense | book | 5.06 | 3.37 | 0.78x [0.39-0.96] | 0/10 | 0.002 | LOSS |
| w1-100k | pool_dense | exchange-seq | 3.56 | 3.16 | 0.95x [0.45-1.10] | 2/10 | 0.109 | UNRESOLVED |
| w2-100k | pool_dense | book | 2.68 | 2.56 | 0.97x [0.86-1.05] | 4/10 | 0.754 | UNRESOLVED |
| w2-100k | pool_dense | exchange-seq | 1.97 | 2.23 | 1.06x [0.76-1.86] | 6/10 | 0.754 | UNRESOLVED |
| w3-10k | pool_dense | book | 14.00 | 14.80 | 1.08x [0.86-1.13] | 8/10 | 0.109 | UNRESOLVED |
| w3-10k | pool_dense | exchange-seq | 11.03 | 11.92 | 1.07x [0.88-1.15] | 8/10 | 0.109 | UNRESOLVED |
| w4-10k | pool_dense | book | 10.29 | 11.40 | 1.09x [1.00-1.16] | 9/10 | 0.021 | WIN |
| w4-10k | pool_dense | exchange-seq | 7.88 | 8.24 | 1.05x [0.87-1.13] | 7/10 | 0.344 | UNRESOLVED |

