# Paired A/B — 20261215T104357Z-perf2-emission

before `bce7af7` vs after `7999dd66a14a522c52d29b98a787bd20c831b822`; 10 pairs, pinned to CPU 2; 10 configurations, no multiple-comparison correction; failures: 0

| workload | engine | boundary | before M ops/s | after M ops/s | paired ratio median [range] | after faster | p | verdict |
|---|---|---|---:|---:|---|---|---:|---|
| w1-10k | pool_dense | book | 8.80 | 9.30 | 1.18x [0.74-1.55] | 7/10 | 0.344 | UNRESOLVED |
| w1-10k | pool_dense | exchange-seq | 6.23 | 7.35 | 1.20x [0.86-1.65] | 9/10 | 0.021 | WIN |
| w1-100k | pool_dense | book | 4.21 | 4.99 | 1.23x [0.89-1.61] | 8/10 | 0.109 | UNRESOLVED |
| w1-100k | pool_dense | exchange-seq | 3.71 | 4.64 | 1.17x [0.48-2.08] | 8/10 | 0.109 | UNRESOLVED |
| w2-100k | pool_dense | book | 2.82 | 3.11 | 1.09x [0.84-1.27] | 8/10 | 0.109 | UNRESOLVED |
| w2-100k | pool_dense | exchange-seq | 2.47 | 2.41 | 1.02x [0.80-1.18] | 5/10 | 1.000 | UNRESOLVED |
| w3-10k | pool_dense | book | 8.75 | 10.89 | 1.21x [1.01-2.47] | 10/10 | 0.002 | WIN |
| w3-10k | pool_dense | exchange-seq | 6.91 | 8.31 | 1.21x [0.69-1.42] | 8/10 | 0.109 | UNRESOLVED |
| w4-10k | pool_dense | book | 6.60 | 8.09 | 1.20x [1.04-1.99] | 10/10 | 0.002 | WIN |
| w4-10k | pool_dense | exchange-seq | 4.92 | 5.92 | 1.23x [0.95-1.89] | 9/10 | 0.021 | WIN |

