# M2 benchmark matrix — run 20261215T122207Z-linux-engines-final

CPU: AMD EPYC  
OS: Linux-6.18.60-instabox-x86_64-with-glibc2.41  
Build: Release, GNU 14.2.0, flags `-O3 -DNDEBUG`  
Source tree SHA-256: `066194c0ac659c15…`, git `fd4b1c197567b0b19ac7b492b0ba3479fd8b691d-dirty`  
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

| workload | ref | pool_sparse | pool_dense | ref allocs/op | pool_sparse allocs/op | pool_dense allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 16.425 [15.980–16.512] | 20.836 [20.556–21.355] | 19.916 [19.233–19.979] | 1.500 | 0.000 | 0.000 |
| w1-10k | 3.310 [3.229–3.334] | 9.154 [9.120–9.231] | 13.534 [13.505–13.552] | 1.226 | 0.000 | 0.000 |
| w1-100k | 1.012 [0.653–1.195] | 6.578 [5.290–6.595] | 9.907 [6.884–10.382] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.887 [0.662–1.057] | 0.192 [0.191–0.195] | 4.061 [3.166–4.237] | 1.676 | 0.000 | 0.000 |
| w3-10k | 3.163 [3.081–3.170] | 9.116 [9.097–9.168] | 14.428 [14.087–14.581] | 1.302 | 0.000 | 0.000 |
| w4-10k | 3.430 [3.363–3.446] | 8.974 [8.526–9.073] | 10.959 [10.680–10.975] | 1.607 | 0.000 | 0.000 |

## Throughput — `exchange` boundary (median M ops/s, [min–max] over replicates)

| workload | ref | pool_sparse | pool_dense | ref allocs/op | pool_sparse allocs/op | pool_dense allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 3.900 [3.634–3.936] | 4.183 [3.693–4.232] | 3.970 [3.610–4.188] | 1.500 | 0.000 | 0.000 |
| w1-10k | 2.027 [1.980–2.081] | 4.090 [3.530–4.448] | 4.773 [4.069–5.215] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.728 [0.482–0.827] | 2.854 [2.377–3.008] | 3.418 [2.783–3.818] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.804 [0.588–0.864] | 0.186 [0.182–0.190] | 2.306 [2.202–2.552] | 1.676 | 0.000 | 0.000 |
| w3-10k | 1.803 [1.739–1.857] | 3.658 [3.559–3.984] | 4.441 [4.034–4.630] | 1.302 | 0.000 | 0.000 |
| w4-10k | 1.877 [1.797–1.984] | 3.453 [3.120–3.703] | 3.763 [3.452–3.910] | 1.607 | 0.000 | 0.000 |

## Service time — `book` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|

## Service time — `exchange` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|

## Memory (book boundary, throughput runs; median bytes)

| workload | engine | book static bytes (declared) | heap peak since engine construction |
|---|---|---:|---:|
| w0 | ref | n/a (node-based) | 524,744 |
| w0 | pool_sparse | 184,320 | 709,032 |
| w0 | pool_dense | 4,919,632 | 5,444,520 |
| w1-10k | ref | n/a (node-based) | 1,609,608 |
| w1-10k | pool_sparse | 2,525,840 | 3,050,552 |
| w1-10k | pool_dense | 6,161,152 | 6,686,040 |
| w1-100k | ref | n/a (node-based) | 11,251,784 |
| w1-100k | pool_sparse | 22,845,856 | 23,370,568 |
| w1-100k | pool_dense | 16,581,168 | 17,106,056 |
| w2-100k | ref | n/a (node-based) | 17,551,816 |
| w2-100k | pool_sparse | 22,845,856 | 23,370,568 |
| w2-100k | pool_dense | 204,771,648 | 205,296,536 |
| w3-10k | ref | n/a (node-based) | 1,590,176 |
| w3-10k | pool_sparse | 2,525,840 | 3,050,552 |
| w3-10k | pool_dense | 6,161,152 | 6,686,040 |
| w4-10k | ref | n/a (node-based) | 1,590,176 |
| w4-10k | pool_sparse | 2,525,840 | 3,050,552 |
| w4-10k | pool_dense | 6,161,152 | 6,686,040 |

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
