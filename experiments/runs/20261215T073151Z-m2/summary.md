# M2 benchmark matrix — run 20261215T073151Z-m2

CPU: 11th Gen Intel(R) Core(TM) i5-1135G7 @ 2.40GHz  
OS: Windows-11-10.0.22631-SP0  
Build: Release, GNU 16.2.0, flags `-O3 -DNDEBUG`  
Source tree SHA-256: `bd07686bafa0c030…`, git `05e2f3c6a148262a2c5d184ee590c8f62ff85605`  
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
| w0 | 3.673 [3.169–5.726] | 10.063 [5.330–12.530] | 6.874 [3.148–12.945] | 1.500 | 0.000 | 0.000 |
| w1-10k | 1.264 [0.375–2.239] | 6.218 [2.414–7.647] | 6.384 [2.630–11.313] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.180 [0.122–0.569] | 3.018 [2.607–4.596] | 3.827 [1.390–6.092] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.496 [0.423–0.635] | 0.008 [0.005–0.013] | 1.312 [0.958–3.533] | 1.676 | 0.000 | 0.000 |
| w3-10k | 0.962 [0.510–1.963] | 5.574 [2.497–8.452] | 6.686 [3.037–12.743] | 1.302 | 0.000 | 0.000 |
| w4-10k | 1.272 [0.428–1.827] | 2.302 [1.894–6.892] | 7.301 [2.603–9.384] | 1.607 | 0.000 | 0.000 |

## Throughput — `exchange` boundary (median M ops/s, [min–max] over replicates)

| workload | ref | pool_sparse | pool_dense | ref allocs/op | pool_sparse allocs/op | pool_dense allocs/op |
|---|---:|---:|---:|---:|---:|---:|
| w0 | 2.029 [1.096–2.798] | 3.458 [1.522–4.482] | 2.752 [1.491–4.217] | 1.500 | 0.000 | 0.000 |
| w1-10k | 0.943 [0.413–1.440] | 2.371 [1.806–2.640] | 3.711 [1.212–4.600] | 1.226 | 0.000 | 0.000 |
| w1-100k | 0.287 [0.221–0.495] | 1.994 [1.239–2.235] | 2.720 [1.407–3.166] | 1.214 | 0.000 | 0.000 |
| w2-100k | 0.366 [0.182–0.528] | 0.009 [0.003–0.013] | 1.964 [0.454–2.356] | 1.676 | 0.000 | 0.000 |
| w3-10k | 0.681 [0.293–1.372] | 2.920 [1.432–4.013] | 3.445 [1.871–4.647] | 1.302 | 0.000 | 0.000 |
| w4-10k | 0.515 [0.385–1.051] | 2.753 [0.530–3.523] | 3.363 [0.922–3.735] | 1.607 | 0.000 | 0.000 |

## Service time — `book` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|
| w0 | ref | 300 | 1400 | 4500 | 46336500 |
| w0 | pool_sparse | 100 | 300 | 1400 | 453700 |
| w0 | pool_dense | 100 | 300 | 1000 | 46381500 |
| w1-10k | ref | 600 | 3000 | 5200 | 5700200 |
| w1-10k | pool_sparse | 300 | 1200 | 4100 | 12483400 |
| w1-10k | pool_dense | 200 | 700 | 3100 | 73052500 |
| w1-100k | ref | 1300 | 11100 | 26300 | 41656500 |
| w1-100k | pool_sparse | 300 | 1000 | 5300 | 6788300 |
| w1-100k | pool_dense | 200 | 800 | 3800 | 4544300 |
| w2-100k | ref | 2100 | 9200 | 30500 | 1342799400 |
| w2-100k | pool_sparse | 35800 | 1061800 | 1568000 | 212923200 |
| w2-100k | pool_dense | 500 | 1300 | 4600 | 13528000 |
| w3-10k | ref | 1100 | 7200 | 26100 | 31542600 |
| w3-10k | pool_sparse | 200 | 700 | 2500 | 4329300 |
| w3-10k | pool_dense | 100 | 400 | 2600 | 92890800 |
| w4-10k | ref | 500 | 3700 | 13300 | 36142000 |
| w4-10k | pool_sparse | 200 | 1600 | 4400 | 752200 |
| w4-10k | pool_dense | 200 | 1600 | 4700 | 13420400 |

## Service time — `exchange` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)

| workload | engine | p50 | p99 | p99.9 | max |
|---|---|---:|---:|---:|---:|
| w0 | ref | 500 | 3600 | 7700 | 22950500 |
| w0 | pool_sparse | 400 | 800 | 7500 | 18752700 |
| w0 | pool_dense | 400 | 1200 | 6200 | 8914400 |
| w1-10k | ref | 900 | 5700 | 18400 | 4871600 |
| w1-10k | pool_sparse | 300 | 800 | 4500 | 7672900 |
| w1-10k | pool_dense | 300 | 1000 | 4700 | 33331400 |
| w1-100k | ref | 1900 | 13400 | 27300 | 57471600 |
| w1-100k | pool_sparse | 500 | 3100 | 11700 | 16080000 |
| w1-100k | pool_dense | 400 | 1400 | 8500 | 1624500 |
| w2-100k | ref | 2000 | 7600 | 23100 | 41069300 |
| w2-100k | pool_sparse | 32900 | 820400 | 1551700 | 626257800 |
| w2-100k | pool_dense | 500 | 1500 | 12400 | 32853900 |
| w3-10k | ref | 1200 | 6500 | 18600 | 33172900 |
| w3-10k | pool_sparse | 700 | 3200 | 13300 | 17855400 |
| w3-10k | pool_dense | 300 | 900 | 4900 | 13955100 |
| w4-10k | ref | 700 | 4800 | 13100 | 22588100 |
| w4-10k | pool_sparse | 400 | 1500 | 5300 | 17390000 |
| w4-10k | pool_dense | 300 | 1600 | 5100 | 3064800 |

## Memory (book boundary, throughput runs; median bytes)

| workload | engine | book static bytes (declared) | heap peak since engine construction |
|---|---|---:|---:|
| w0 | ref | n/a (node-based) | 524,744 |
| w0 | pool_sparse | 200,704 | 725,416 |
| w0 | pool_dense | 4,936,016 | 5,460,904 |
| w1-10k | ref | n/a (node-based) | 1,609,608 |
| w1-10k | pool_sparse | 2,787,984 | 3,312,696 |
| w1-10k | pool_dense | 6,423,296 | 6,948,184 |
| w1-100k | ref | n/a (node-based) | 11,251,784 |
| w1-100k | pool_sparse | 24,943,008 | 25,467,720 |
| w1-100k | pool_dense | 18,678,320 | 19,203,208 |
| w2-100k | ref | n/a (node-based) | 17,551,816 |
| w2-100k | pool_sparse | 24,943,008 | 25,467,720 |
| w2-100k | pool_dense | 206,868,800 | 207,393,688 |
| w3-10k | ref | n/a (node-based) | 1,590,176 |
| w3-10k | pool_sparse | 2,787,984 | 3,312,696 |
| w3-10k | pool_dense | 6,423,296 | 6,948,184 |
| w4-10k | ref | n/a (node-based) | 1,590,176 |
| w4-10k | pool_sparse | 2,787,984 | 3,312,696 |
| w4-10k | pool_dense | 6,423,296 | 6,948,184 |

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
