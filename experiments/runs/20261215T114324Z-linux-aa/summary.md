# Paired A/B — 20261215T114324Z-linux-aa

before `6b5532f` vs after `6b5532f`; 10 pairs, pinned to CPU 2; 10 configurations, no multiple-comparison correction; failures: 0

| workload | engine | boundary | before M ops/s | after M ops/s | paired ratio median [range] | after faster | p | verdict |
|---|---|---|---:|---:|---|---|---:|---|
| w1-10k | pool_dense | book | 12.44 | 12.23 | 0.99x [0.97-1.02] | 2/10 | 0.109 | UNRESOLVED |
| w1-10k | pool_dense | exchange-seq | 10.29 | 10.32 | 1.00x [0.94-1.07] | 5/10 | 1.000 | UNRESOLVED |
| w1-100k | pool_dense | book | 4.00 | 4.79 | 1.06x [0.75-1.44] | 7/10 | 0.344 | UNRESOLVED |
| w1-100k | pool_dense | exchange-seq | 3.81 | 3.41 | 0.99x [0.73-1.16] | 5/10 | 1.000 | UNRESOLVED |
| w2-100k | pool_dense | book | 2.55 | 2.46 | 0.97x [0.86-1.08] | 1/10 | 0.021 | LOSS |
| w2-100k | pool_dense | exchange-seq | 2.20 | 2.45 | 0.98x [0.87-1.21] | 4/10 | 0.754 | UNRESOLVED |
| w3-10k | pool_dense | book | 14.04 | 14.10 | 1.01x [0.96-1.06] | 6/10 | 0.754 | UNRESOLVED |
| w3-10k | pool_dense | exchange-seq | 11.02 | 10.97 | 0.99x [0.90-1.06] | 4/10 | 0.754 | UNRESOLVED |
| w4-10k | pool_dense | book | 10.57 | 10.63 | 1.00x [0.97-1.03] | 4/10 | 0.754 | UNRESOLVED |
| w4-10k | pool_dense | exchange-seq | 8.22 | 8.20 | 1.00x [0.96-1.01] | 5/10 | 1.000 | UNRESOLVED |

