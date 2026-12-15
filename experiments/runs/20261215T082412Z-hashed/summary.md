# M2 benchmark matrix — run 20261215T082412Z-hashed

CPU: 11th Gen Intel(R) Core(TM) i5-1135G7 @ 2.40GHz  
OS: Windows-11-10.0.22631-SP0  
Build: Release, GNU 16.2.0, flags `-O3 -DNDEBUG`  
Source tree SHA-256: `d4ef21c0a034bd4a…`, git `852b000f0c4610947a82ccd86c1b6989572b08c0`  
Replicates: 5 interleaved processes per configuration (order seed 20261215); no pinning; shared machine.  
Workload seed 1001, workload definition version 1.

## Workloads as realized (from the generator; identical for every engine)

| workload | measured ops | new / cancel / replace / aggressive % | IOC / FOK / market | FOK unfillable | trades per aggressive | resting p50 (min–max) | end levels bid / ask |
|---|---:|---|---|---:|---:|---|---|
| w1-100k | 500,000 | 42.6 / 32.4 / 15.0 / 10.0 | 29,662 / 12,585 / 7,622 | 9,184 | 1.25 | 101,999 (99,712–102,001) | 894 / 876 |
| w2-100k | 500,000 | 41.5 / 33.5 / 15.0 / 10.0 | 29,776 / 12,586 / 7,602 | 10,238 | 0.95 | 101,999 (100,000–102,001) | 50,154 / 49,869 |
| w4-10k | 500,000 | 56.5 / 14.5 / 7.3 / 21.7 | 65,193 / 27,288 / 16,141 | 26,493 | 1.97 | 9,801 (9,765–9,999) | 96 / 92 |

Descriptions:

- **w1-100k**: dense balanced: ~100k resting orders, passive prices uniform within 1000 ticks of mid; nominal mix 50/25/15/10
- **w2-100k**: sparse wide band: ~100k resting orders uniform over 2x1.5M possible prices (band 4M ticks); nominal mix 50/25/15/10
- **w4-10k**: sweep heavy: nominal mix 40/20/10/30; aggressive qty 100-2000 reaching up to 20 ticks past the opposite best

## Throughput — `book` boundary (median M ops/s, [min–max] over replicates)

| workload | pool_dense | pool_hashed | pool_dense allocs/op | pool_hashed allocs/op |
|---|---:|---:|---:|---:|
| w1-100k | 2.854 [2.303–4.303] | 2.242 [1.768–4.067] | 0.000 | 0.000 |
| w2-100k | 2.263 [1.715–2.572] | 1.395 [1.302–2.306] | 0.000 | 0.000 |
| w4-10k | 4.528 [2.516–6.213] | 4.477 [2.517–6.223] | 0.000 | 0.000 |

## Throughput — `exchange` boundary (median M ops/s, [min–max] over replicates)

| workload | pool_dense | pool_hashed | pool_dense allocs/op | pool_hashed allocs/op |
|---|---:|---:|---:|---:|
| w1-100k | 2.451 [1.445–2.555] | 1.360 [1.207–2.184] | 0.000 | 0.000 |
| w2-100k | 1.858 [0.753–2.054] | 1.470 [0.939–1.839] | 0.000 | 0.000 |
| w4-10k | 2.214 [1.243–3.220] | 2.007 [1.115–3.036] | 0.000 | 0.000 |

## Service time — `book` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|

## Service time — `exchange` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|

## Memory (book boundary, throughput runs; median bytes)

| workload | engine | book static bytes (declared) | heap peak since engine construction |
|---|---|---:|---:|
| w1-100k | pool_dense | 18,678,320 | 19,203,208 |
| w1-100k | pool_hashed | 29,324,272 | 29,849,304 |
| w2-100k | pool_dense | 206,868,800 | 207,393,688 |
| w2-100k | pool_hashed | 30,314,752 | 30,839,784 |
| w4-10k | pool_dense | 6,423,296 | 6,948,184 |
| w4-10k | pool_hashed | 3,429,216 | 3,954,248 |

## Disclosures

- Clock: steady_clock, measured resolution ? ns; empty timer pair p50 ? ns. Latency values are multiples of the resolution; nothing was subtracted.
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
