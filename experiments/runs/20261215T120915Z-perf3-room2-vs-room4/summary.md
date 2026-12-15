# Paired A/B — 20261215T120915Z-perf3-room2-vs-room4

before `f26255c` vs after `f26255c+Room=2`; 10 pairs, pinned to CPU 2; 10 configurations, no multiple-comparison correction; failures: 0

| workload | engine | boundary | before M ops/s | after M ops/s | paired ratio median [range] | after faster | p | verdict |
|---|---|---|---:|---:|---|---|---:|---|
| w1-10k | pool_dense | book | 14.01 | 13.56 | 0.97x [0.94-1.03] | 1/10 | 0.021 | LOSS |
| w1-10k | pool_dense | exchange-seq | 11.21 | 10.54 | 0.94x [0.92-1.01] | 1/10 | 0.021 | LOSS |
| w1-100k | pool_dense | book | 4.62 | 7.00 | 1.32x [1.05-2.29] | 10/10 | 0.002 | WIN |
| w1-100k | pool_dense | exchange-seq | 5.49 | 6.94 | 1.17x [0.80-1.68] | 8/10 | 0.109 | UNRESOLVED |
| w2-100k | pool_dense | book | 3.01 | 3.55 | 1.09x [0.96-1.41] | 9/10 | 0.021 | WIN |
| w2-100k | pool_dense | exchange-seq | 2.69 | 3.00 | 1.12x [0.95-1.40] | 9/10 | 0.021 | WIN |
| w3-10k | pool_dense | book | 15.80 | 14.45 | 0.92x [0.90-1.13] | 1/10 | 0.021 | LOSS |
| w3-10k | pool_dense | exchange-seq | 12.01 | 11.16 | 0.94x [0.91-1.01] | 1/10 | 0.021 | LOSS |
| w4-10k | pool_dense | book | 11.67 | 10.77 | 0.92x [0.90-1.17] | 1/10 | 0.021 | LOSS |
| w4-10k | pool_dense | exchange-seq | 8.89 | 8.33 | 0.94x [0.91-1.05] | 1/10 | 0.021 | LOSS |

