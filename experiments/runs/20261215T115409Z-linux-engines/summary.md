# M2 benchmark matrix — run 20261215T115409Z-linux-engines

CPU: AMD EPYC  
OS: Linux-6.18.60-instabox-x86_64-with-glibc2.41  
Build: Release, GNU 14.2.0, flags `-O3 -DNDEBUG`  
Source tree SHA-256: `b8967afcd2a48808…`, git `f26255c6b77d6506d9e40386d5a68bcc059edbcf-dirty`  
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
| w0 | 16.348 [16.277–16.528] | 20.959 [20.876–21.131] | 19.862 [19.657–20.166] | 1.500 | 0.000 | 0.000 |
| w1-10k | 3.320 [3.298–3.334] | 9.760 [9.566–9.810] | 14.157 [13.722–14.213] | 1.226 | 0.000 | 0.000 |
| w1-100k | 1.109 [0.979–1.203] | 5.747 [5.485–6.269] | 8.546 [6.196–9.647] | 1.214 | 0.000 | 0.000 |
| w2-100k | 1.020 [0.860–1.203] | 0.193 [0.193–0.195] | 3.830 [3.423–4.113] | 1.676 | 0.000 | 0.000 |
| w3-10k | 3.158 [3.154–3.185] | 9.732 [9.695–9.828] | 15.788 [15.300–15.981] | 1.302 | 0.000 | 0.000 |
| w4-10k | 3.419 [3.381–3.436] | 9.701 [9.640–9.742] | 11.779 [11.492–11.832] | 1.607 | 0.000 | 0.000 |

## Throughput — `exchange` boundary (median M ops/s, [min–max] over replicates)

| workload | ref | pool_sparse | pool_dense | ref allocs/op | pool_sparse allocs/op | pool_dense allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 4.187 [4.136–4.227] | 4.091 [3.983–4.470] | 3.975 [3.745–4.217] | 1.500 | 0.000 | 0.000 |
| w1-10k | 2.060 [2.007–2.091] | 4.463 [4.050–4.644] | 5.167 [4.874–5.495] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.800 [0.605–0.862] | 2.851 [2.580–3.221] | 3.252 [2.901–3.720] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.857 [0.723–0.878] | 0.188 [0.182–0.188] | 2.534 [2.487–2.566] | 1.676 | 0.000 | 0.000 |
| w3-10k | 1.809 [1.725–1.862] | 4.199 [4.021–4.341] | 4.703 [4.427–4.911] | 1.302 | 0.000 | 0.000 |
| w4-10k | 1.969 [1.956–2.012] | 3.941 [3.090–4.104] | 3.996 [3.841–4.465] | 1.607 | 0.000 | 0.000 |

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
| w0 | pool_sparse | 217,088 | 741,800 |
| w0 | pool_dense | 4,952,400 | 5,477,288 |
| w1-10k | ref | n/a (node-based) | 1,609,608 |
| w1-10k | pool_sparse | 3,050,128 | 3,574,840 |
| w1-10k | pool_dense | 6,685,440 | 7,210,328 |
| w1-100k | ref | n/a (node-based) | 11,251,784 |
| w1-100k | pool_sparse | 27,040,160 | 27,564,872 |
| w1-100k | pool_dense | 20,775,472 | 21,300,360 |
| w2-100k | ref | n/a (node-based) | 17,551,816 |
| w2-100k | pool_sparse | 27,040,160 | 27,564,872 |
| w2-100k | pool_dense | 208,965,952 | 209,490,840 |
| w3-10k | ref | n/a (node-based) | 1,590,176 |
| w3-10k | pool_sparse | 3,050,128 | 3,574,840 |
| w3-10k | pool_dense | 6,685,440 | 7,210,328 |
| w4-10k | ref | n/a (node-based) | 1,590,176 |
| w4-10k | pool_sparse | 3,050,128 | 3,574,840 |
| w4-10k | pool_dense | 6,685,440 | 7,210,328 |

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
