# W0 crossing pairs — run 20261215T063040Z-w0

**Educational control, not a market.** One price, at most one resting order, every pair
crosses. Engine: reference oracle (std::map + std::list). Not a claim about realistic flow.

CPU: 11th Gen Intel(R) Core(TM) i5-1135G7 @ 2.40GHz  
OS: Windows-11-10.0.22631-SP0  
Build: Release, GNU 16.2.0, flags `-O3 -DNDEBUG`  
Source tree SHA-256: `7bb804b9d7f7f7e3…`  
Replicates: 5 processes per configuration; no pinning; shared machine.

## Throughput (one timer around the loop; includes event consumption)

| boundary | median M ops/s | min | max | median M events/s | heap allocs/op | valid |
|---|---:|---:|---:|---:|---:|---|
| book | 3.26 | 1.54 | 3.52 | 6.51 | 1.50 | True |
| exchange | 0.74 | 0.60 | 0.95 | 2.23 | 2.50 | True |

## Per-operation service time (closed loop; timer pair per op; INCLUDES timer overhead)

| boundary | n per replicate | median p50 ns | median p99 ns | median p99.9 ns | worst max ns | clock resolution ns | empty timer pair p50 ns |
|---|---:|---:|---:|---:|---:|---:|---:|
| book | 1000000 | 400 | 1200 | 5300 | 5673100 | 100 | 100 |
| exchange | 1000000 | 700 | 4100 | 22700 | 104440200 | 100 | 0 |

## Disclosures

- Closed-loop: each operation starts when the previous one ends. This is service time,
  not latency under offered load, and is immune to queueing (coordinated omission).
- Latency samples include the cost of two clock reads; see the empty-timer-pair column.
  No overhead was subtracted.
- `book` boundary excludes venue validation, idempotency and id allocation;
  `exchange` includes them. Neither includes I/O, persistence, network or strategy.
- The exchange boundary's idempotency table grows by one entry per op (allocation per op).
- Not comparable to the PRD's quoted Stage 0 figures: that starter and its logs were not
  present in this workspace (see IMPLEMENTATION_STATUS.md, assumption A1).
