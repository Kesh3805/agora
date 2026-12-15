# W0 baseline — methodology and first results

Run: `experiments/runs/20261215T063040Z-w0/` (manifest, raw replicates, summary).

## Hypothesis
None to test. W0 is a **control**: it shows the cost of the shortest path through each boundary and
validates the measurement harness itself (clock, allocation counter, validation, manifest).

## Workload
Alternating BUY 1@100 GTC (rests) and SELL 1@100 GTC (crosses, both fill). At most one resting order, one
price level. Warmup 200,000 ops; measured 2,000,000 (throughput) or 1,000,000 (latency) ops.

## Boundaries
- `book`: `RefBook::submit` + event construction + consumption. Excludes venue validation, idempotency, ids.
- `exchange`: `Exchange::process` (idempotency, validation, ids, book) + consumption.
Neither includes I/O, persistence, network, strategy or a UI.

## Method
Throughput: one `steady_clock` pair around the whole loop. Latency: one pair per operation, closed loop.
Separate processes per replicate (5 each). Event consumption folds fields into a printed checksum to prevent
dead-code elimination. After each run: book invariants hold, the book is empty, trades = ops/2. Heap
allocations are counted by replacing global `operator new` in the benchmark binary only.

## Clock
`steady_clock` resolution measured at **100 ns** (smallest nonzero delta of 1M back-to-back reads). Between 33%
and 66% of empty timer pairs read 0 (20 processes, median 50%). Per-op latency numbers are therefore
100-ns-quantized and include two clock reads. No overhead is subtracted. A cycle counter (e.g. calibrated TSC)
is a candidate M9 experiment.

## Results (median of 5; full data in the run directory)

| boundary | M ops/s (min–max) | allocs/op | p50 / p99 / p99.9 ns |
|---|---|---|---|
| book | 3.26 (1.54–3.52) | 1.50 | 400 / 1200 / 5300 |
| exchange | 0.74 (0.60–0.95) | 2.50 | 700 / 4100 / 22700 |

## Interpretation limits
- The reference engine is intentionally simple (node allocations per order); these numbers are a floor for
  comparison in M2, not a performance claim.
- Dispersion is large (book throughput 1.54–3.52): shared laptop, no pinning, turbo/power not controlled.
- In the code measured here, the exchange boundary's idempotency table grew by one entry per op (since `cc2fa04`
  it is fixed-capacity and allocated up front). Its 104 ms worst-case sample is *hypothesised* to be a
  hash-table rehash; not verified (would need per-sample timestamps or a pre-reserved table as a controlled
  variant).
- Nothing here is comparable to the PRD's quoted Stage 0 numbers (different code, hardware, OS, timer; the
  original is absent — ADR-0007).

## Corrections (2026-12-15)
No results table or raw file changed.
- The clock section said 62% of empty timer pairs read 0. The 20 raw files give 33–66%, median 50%.
- The growing idempotency table was described as current. It was replaced in `cc2fa04`, after this run.
