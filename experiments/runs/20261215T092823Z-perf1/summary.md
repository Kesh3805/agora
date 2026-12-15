# M2 benchmark matrix — run 20261215T092823Z-perf1

CPU: 11th Gen Intel(R) Core(TM) i5-1135G7 @ 2.40GHz  
OS: Windows-11-10.0.22631-SP0  
Build: Release, GNU 16.2.0, flags `-O3 -DNDEBUG`  
Source tree SHA-256: `65027574586e2729…`, git `bb8df65e8de1656b638a998303c2088a883aa495`  
Replicates: 5 interleaved processes per configuration (order seed 20261215); no pinning; shared machine.  
Workload seed 1001, workload definition version 1.

## Workloads as realized (from the generator; identical for every engine)

| workload | measured ops | new / cancel / replace / aggressive % | IOC / FOK / market | FOK unfillable | trades per aggressive | resting p50 (min–max) | end levels bid / ask |
|---|---:|---|---|---:|---:|---|---|
| w0 | 1,000,000 | 0.0 / 0.0 / 0.0 / 0.0 | 0 / 0 / 0 | 0 | 0.00 | 1 (1–1) | 0 / 0 |
| w1-10k | 500,000 | 42.6 / 32.4 / 15.0 / 10.0 | 29,786 / 12,634 / 7,494 | 9,373 | 1.30 | 10,199 (9,965–10,201) | 175 / 171 |
| w1-100k | 500,000 | 42.6 / 32.4 / 15.0 / 10.0 | 29,662 / 12,585 / 7,622 | 9,184 | 1.25 | 101,999 (99,712–102,001) | 894 / 876 |
| w2-100k | 500,000 | 41.5 / 33.5 / 15.0 / 10.0 | 29,776 / 12,586 / 7,602 | 10,238 | 0.95 | 101,999 (100,000–102,001) | 50,154 / 49,869 |
| w3-10k | 500,000 | 38.3 / 34.7 / 23.2 / 3.9 | 11,656 / 4,742 / 2,871 | 3,597 | 1.19 | 9,800 (9,793–9,999) | 177 / 176 |
| w4-10k | 500,000 | 56.5 / 14.5 / 7.3 / 21.7 | 65,193 / 27,288 / 16,141 | 26,493 | 1.97 | 9,801 (9,765–9,999) | 96 / 92 |

Descriptions:

- **w0**: alternating BUY/SELL 1 lot at one price; <=1 resting order (educational control)
- **w1-10k**: dense balanced: ~10k resting orders, passive prices uniform within 200 ticks of mid; nominal mix 50/25/15/10
- **w1-100k**: dense balanced: ~100k resting orders, passive prices uniform within 1000 ticks of mid; nominal mix 50/25/15/10
- **w2-100k**: sparse wide band: ~100k resting orders uniform over 2x1.5M possible prices (band 4M ticks); nominal mix 50/25/15/10
- **w3-10k**: cancel/replace heavy, hot ids: nominal mix 20/45/30/5; 80% of cancels/replaces target the 64 most recently rested orders
- **w4-10k**: sweep heavy: nominal mix 40/20/10/30; aggressive qty 100-2000 reaching up to 20 ticks past the opposite best

## Throughput — `book` boundary (median M ops/s, [min–max] over replicates)

| workload | ref | pool_dense | pool_hashed | ref allocs/op | pool_dense allocs/op | pool_hashed allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 4.366 [2.316–5.746] | 9.467 [4.263–11.000] | 9.190 [5.110–9.576] | 1.500 | 0.000 | 0.000 |
| w1-10k | 1.793 [1.422–2.152] | 9.252 [2.492–10.549] | 8.453 [5.966–9.565] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.480 [0.223–0.567] | 2.550 [1.731–6.125] | 4.548 [1.928–5.073] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.513 [0.245–0.624] | 2.568 [1.150–3.439] | 2.347 [1.183–3.033] | 1.676 | 0.000 | 0.000 |
| w3-10k | 1.868 [1.547–2.015] | 10.348 [3.441–10.563] | 8.780 [2.678–10.203] | 1.302 | 0.000 | 0.000 |
| w4-10k | 1.793 [0.573–2.002] | 6.511 [5.949–8.528] | 6.478 [3.675–7.534] | 1.607 | 0.000 | 0.000 |

## Throughput — `exchange` boundary (median M ops/s, [min–max] over replicates)

| workload | ref | pool_dense | pool_hashed | ref allocs/op | pool_dense allocs/op | pool_hashed allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 2.414 [1.332–3.061] | 3.984 [1.647–4.357] | 3.448 [1.994–4.163] | 1.500 | 0.000 | 0.000 |
| w1-10k | 1.074 [0.414–1.413] | 4.019 [1.639–4.372] | 3.775 [1.886–4.342] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.391 [0.272–0.503] | 3.052 [1.405–3.389] | 3.026 [2.561–3.158] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.402 [0.170–0.561] | 2.270 [1.452–2.413] | 1.744 [0.903–2.267] | 1.676 | 0.000 | 0.000 |
| w3-10k | 1.247 [1.006–1.343] | 3.549 [1.605–4.810] | 2.493 [1.486–4.713] | 1.302 | 0.000 | 0.000 |
| w4-10k | 1.393 [1.151–1.418] | 3.677 [2.907–3.884] | 2.585 [1.061–3.878] | 1.607 | 0.000 | 0.000 |

## Throughput — `exchange-seq` boundary (median M ops/s, [min–max] over replicates)

| workload | ref | pool_dense | pool_hashed | ref allocs/op | pool_dense allocs/op | pool_hashed allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 3.988 [1.664–4.608] | 6.868 [3.084–7.557] | 7.058 [5.996–7.471] | 1.500 | 0.000 | 0.000 |
| w1-10k | 1.368 [0.460–1.642] | 7.532 [4.550–7.603] | 6.436 [2.175–7.372] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.460 [0.318–0.520] | 4.332 [3.426–4.994] | 2.992 [2.379–4.343] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.552 [0.228–0.589] | 2.940 [2.269–3.059] | 2.444 [1.055–2.704] | 1.676 | 0.000 | 0.000 |
| w3-10k | 1.384 [0.475–1.505] | 7.222 [3.888–8.406] | 6.545 [2.052–7.746] | 1.302 | 0.000 | 0.000 |
| w4-10k | 1.451 [1.034–1.674] | 4.760 [1.748–6.436] | 5.413 [1.893–5.863] | 1.607 | 0.000 | 0.000 |

## Service time — `book` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|
| w0 | ref | 200 | 400 | 3500 | 629200 |
| w0 | pool_dense | 100 | 300 | 800 | 785000 |
| w0 | pool_hashed | 100 | 200 | 300 | 411400 |
| w1-10k | ref | 600 | 3500 | 7600 | 542600 |
| w1-10k | pool_dense | 200 | 600 | 3100 | 157800 |
| w1-10k | pool_hashed | 200 | 800 | 3000 | 1910400 |
| w1-100k | ref | 900 | 9400 | 26600 | 639700 |
| w1-100k | pool_dense | 300 | 1300 | 4600 | 648000 |
| w1-100k | pool_hashed | 500 | 1500 | 3700 | 838100 |
| w2-100k | ref | 1700 | 6300 | 23500 | 16850000 |
| w2-100k | pool_dense | 400 | 1100 | 4300 | 477800 |
| w2-100k | pool_hashed | 400 | 1100 | 7400 | 439500 |
| w3-10k | ref | 600 | 2700 | 5900 | 676100 |
| w3-10k | pool_dense | 100 | 400 | 2500 | 132600 |
| w3-10k | pool_hashed | 200 | 700 | 3300 | 145400 |
| w4-10k | ref | 500 | 6700 | 19300 | 3337100 |
| w4-10k | pool_dense | 200 | 900 | 3300 | 1502300 |
| w4-10k | pool_hashed | 200 | 900 | 3100 | 158600 |

## Service time — `exchange` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|
| w0 | ref | 400 | 2600 | 4900 | 678100 |
| w0 | pool_dense | 300 | 700 | 4100 | 162500 |
| w0 | pool_hashed | 300 | 700 | 4900 | 360300 |
| w1-10k | ref | 700 | 3000 | 10000 | 658000 |
| w1-10k | pool_dense | 300 | 800 | 9200 | 8203300 |
| w1-10k | pool_hashed | 300 | 700 | 4500 | 183400 |
| w1-100k | ref | 1100 | 8100 | 27400 | 692700 |
| w1-100k | pool_dense | 300 | 900 | 5900 | 421100 |
| w1-100k | pool_hashed | 400 | 1000 | 6700 | 151300 |
| w2-100k | ref | 1900 | 6000 | 22900 | 714400 |
| w2-100k | pool_dense | 500 | 1800 | 7700 | 2108400 |
| w2-100k | pool_hashed | 600 | 2900 | 10500 | 559900 |
| w3-10k | ref | 800 | 4900 | 10300 | 605600 |
| w3-10k | pool_dense | 300 | 1100 | 5700 | 155900 |
| w3-10k | pool_hashed | 300 | 700 | 4000 | 107300 |
| w4-10k | ref | 700 | 6200 | 13700 | 19563800 |
| w4-10k | pool_dense | 300 | 1000 | 4500 | 1138200 |
| w4-10k | pool_hashed | 300 | 1200 | 4700 | 191000 |

## Service time — `exchange-seq` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|
| w0 | ref | 300 | 500 | 4100 | 3573200 |
| w0 | pool_dense | 200 | 400 | 1900 | 508600 |
| w0 | pool_hashed | 200 | 400 | 1300 | 1847000 |
| w1-10k | ref | 600 | 2700 | 6800 | 1224000 |
| w1-10k | pool_dense | 300 | 1100 | 3500 | 363700 |
| w1-10k | pool_hashed | 200 | 500 | 2500 | 98500 |
| w1-100k | ref | 1200 | 10100 | 26300 | 1625700 |
| w1-100k | pool_dense | 200 | 700 | 2900 | 82000 |
| w1-100k | pool_hashed | 300 | 900 | 4300 | 286700 |
| w2-100k | ref | 1900 | 6400 | 22800 | 16428800 |
| w2-100k | pool_dense | 400 | 1400 | 4600 | 6763200 |
| w2-100k | pool_hashed | 400 | 1800 | 5300 | 520100 |
| w3-10k | ref | 800 | 4400 | 16800 | 633800 |
| w3-10k | pool_dense | 200 | 400 | 2400 | 505200 |
| w3-10k | pool_hashed | 200 | 400 | 2500 | 410200 |
| w4-10k | ref | 500 | 3500 | 10700 | 382400 |
| w4-10k | pool_dense | 200 | 900 | 3300 | 171000 |
| w4-10k | pool_hashed | 200 | 1700 | 5300 | 153700 |

## Memory (book boundary, throughput runs; median bytes)

| workload | engine | book static bytes (declared) | heap peak since engine construction |
|---|---|---:|---:|
| w0 | ref | n/a (node-based) | 524,744 |
| w0 | pool_dense | 4,936,016 | 5,460,904 |
| w0 | pool_hashed | 258,896 | 783,928 |
| w1-10k | ref | n/a (node-based) | 1,609,608 |
| w1-10k | pool_dense | 6,423,296 | 6,948,184 |
| w1-10k | pool_hashed | 3,429,216 | 3,954,248 |
| w1-100k | ref | n/a (node-based) | 11,251,784 |
| w1-100k | pool_dense | 18,678,320 | 19,203,208 |
| w1-100k | pool_hashed | 29,324,272 | 29,849,304 |
| w2-100k | ref | n/a (node-based) | 17,551,816 |
| w2-100k | pool_dense | 206,868,800 | 207,393,688 |
| w2-100k | pool_hashed | 30,314,752 | 30,839,784 |
| w3-10k | ref | n/a (node-based) | 1,590,176 |
| w3-10k | pool_dense | 6,423,296 | 6,948,184 |
| w3-10k | pool_hashed | 3,429,216 | 3,954,248 |
| w4-10k | ref | n/a (node-based) | 1,590,176 |
| w4-10k | pool_dense | 6,423,296 | 6,948,184 |
| w4-10k | pool_hashed | 3,429,216 | 3,954,248 |

## Disclosures

- Clock: steady_clock, measured resolution 100.0 ns; empty timer pair p50 0.0 ns. Latency values are multiples of the resolution; nothing was subtracted.
- Closed loop: service time, not latency under offered load (no coordinated-omission correction applies).
- Every run's events were folded into a checksum and compared, with the final snapshot hash, to the
  reference engine replaying the same input in the same process; book invariants were checked after the
  timed region. Rows include only runs where all of that held.
- `book` boundary: recorded book operations (venue ids, already validated) + event production + consumption.
  `exchange` boundary: `Exchange::process` (idempotency, validation, id allocation, book) + consumption.
  Neither includes I/O, persistence, network, risk or strategy.
- Workloads are synthetic (uniform passive placement, i.i.d. command choice). They exercise data-structure
  regimes; they are not models of any real market and say nothing about one.
- 'heap peak since engine construction' includes the engine's pre-allocated storage and the prefill.
- Shared, unpinned workstation; dispersion columns show what that cost. Exploratory evidence only.
