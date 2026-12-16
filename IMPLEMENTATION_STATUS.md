# AGORA implementation status

Last updated: **2026-12-15** · Spec: `AGORA_PRD_v1.0.md` (v1.0, 14 Dec 2026) · Phase: **P0 in progress**

Legend: ✅ done and verified here · 🟡 partial / verified with stated limits · ⛔ not met · ⬜ not started.
"Verified" means a command below was actually run and its output observed on the machine in §5.

## 1. Milestone summary

| ID | Deliverable | Status | Gate result |
|---|---|---|---|
| M0 | Scaffold, core contracts, test harness, baseline harness, lesson 1 | 🟡 | Build/tests ✅, disclosed W0 control ✅, lesson ✅. **Open:** Stage 0 starter absent (A1); macOS passes in CI (A3). Linux and sanitizer builds pass in CI (A2). |
| M1 | Complete reference exchange semantics and lifecycle | ✅ | Handwritten traces, property suite, invalid/capacity/overflow coverage, mutation check — all pass. |
| M2 | Pool, dense/sparse optimized books, benchmark framework | ✅ | Equivalence vs reference on all seeds + traces (3 pool engines), 0 allocs/op proved by counter, 7/7 mutants detected, W0–W4 × 5 interleaved replicates all valid; W2 sparse negative result published. Limits: noisy shared machine (§4). |
| M3 | Codec, journal, snapshot, replay | ✅ | Checked replay on 4 engines, crash at every simulated file operation, real process kills, corruption matrix, snapshot + tail (§3, M3 evidence); lesson 3 ✅. **Not claimed:** real power loss (simulated only); known limits in A12. |
| M4 | Synthetic feed, documented ITCH 5.0 subset, reconstructor | ✅ | Done: MoldUDP64 framing, synthetic feed, reconstructor, gap handling, dataset registry, ITCH 5.0 subset ([matrix](docs/design/itch50-support.md)), decode+apply benchmark, owner-guide lesson 4; see §3, M4 evidence. Limits: A14 (no real Nasdaq data), A15 |
| M5 | OMS, risk, ledger, local gateway | ⬜ | — |
| M6 | Scheduler, agents, shadow fill models, educational strategies | ⬜ | — |
| M7 | Python/CLI end-to-end workflows | ⬜ | — |
| M8 | Local Studio (learning + evidence modes) | ⬜ | — |
| M9 | Performance and scaling research | ⬜ | — |
| M10 | OSS release and owner defense | ⬜ | License chosen: Apache-2.0 (A4 resolved). |

Nothing in M5–M10 exists yet. Empty directories `execution/ research/ python/ studio/`
are placeholders from the PRD layout and contain no code.

## 2. Staged plan M0–M10 (requirements → acceptance tests → evidence)

| ID | Requirements | Acceptance tests (gate) | Evidence to produce |
|---|---|---|---|
| M0 | §2 stack, §4 types, FR-PERF W0 | Clean Debug/Release (+ASan/UBSan where supported); W0 run with manifest | build logs, `experiments/runs/*-w0/` |
| M1 | FR-EX-01, FR-EX-02, FR-EX-03 (reference), §4 events, §11 matching/property rows | Handwritten traces for every order type & reject; seeded property flows; invariants after every command; conservation auditor | `ctest` output, property statistics, mutation table |
| M2 | FR-EX-03 variants 1–3, §9 W1–W4, invariant 7 | Event-for-event + snapshot equality vs reference on all property seeds and handwritten traces; zero hot-path allocations proved by counter; capacity exhaustion atomic | equivalence report, W1 raw replicates on identical hardware, allocation counts |
| M3 | §4 codecs, FR-REP | Round-trip codec fuzz; replay equality from snapshot + journal; truncated tail recovery; corrupt committed record fails closed; crash between stages | replay verification logs, corruption matrix |
| M4 | FR-FEED-01..04 | Fixtures per supported ITCH message type against pinned spec revision; malformed/truncated fuzz; gap policy; dataset manifest | supported-message matrix, fuzz corpus stats, manifests |
| M5 | FR-EXEC-02, -03, -04, -05 | OMS transition table tests incl. cancel/fill race and late reports; worst-case reservations; kill switch quiescence; ledger reconciliation long/short/reversal with fees | reconciliation reports |
| M6 | FR-SIM-01..04, FR-EXEC-01 | No-lookahead tests; seed determinism; causal ordering; fill-model sensitivity incl. negative results | experiment manifests and preregistrations |
| M7 | FR-UX CLI + Python | One-command synthetic demo; repeatable run; export; CLI error classes | demo transcript, run directory |
| M8 | FR-UX Studio | Runs real artifacts end-to-end; no fake metrics; keyboard/a11y checks | E2E test output, screenshots |
| M9 | FR-PERF full, §13 reports 1–2 | Frozen suite, disjoint seeds, ≥5 replicates, same-environment comparisons | reports with raw data, negative results |
| M10 | §12 release, §14 defense | Clean builds on all targets, license/data audit, reproducible demo | release checklist, audit |

## 3. M0/M1 gate evidence (commands actually run, 2026-12-15)

```text
cmake --preset debug   && cmake --build --preset debug   && ctest --preset debug     -> 100% tests passed out of 2
cmake --preset release && cmake --build --preset release && ctest --preset release   -> 100% tests passed out of 2
(both presets use -Werror; 0 warnings)
build/*/tests/agora_unit_tests      -> 34 test case(s) run, 0 failed
build/*/tests/agora_property_tests  -> 4 test case(s) run, 0 failed
  property: 64 seeds x 3000 commands -> 384314 events, 39884 trades, 26553 rejects
  reject breakdown covers 13 reasons; all 5 cancel reasons exercised
  golden: seed 2026 x 5000 commands -> 10591 events, hash 0x084ce0dac06cbdf9 (Debug == Release)
```

The event, trade and reject totals above were read from console output; no log is stored.

### M3 gate evidence (2026-12-15, commit `c534edf`, Linux x86-64, GCC 14.2 Release)

```text
agora_replay_tests -> 46 test case(s) run, 0 failed
  replay: 23172 recorded events reproduced by each of 4 engines
  process crash: 109 recovered and continued        power loss: 872 (41 first refused as unproven)
  buffered: 246 recovered and continued             I/O error: 220
  corruption matrix: 22154 damaged bytes -> 20657 Corrupt, 1497 UnprovenDamage, 0 accepted
  snapshot + tail: 90 snapshot points, each on 4 engines
  crashes with snapshots: 1092 recovered, 408 of them from a snapshot
agora_kill_tests -> 40 of 40 real process kills recovered, no acknowledged command lost
```

Read from console output; no log is stored. Crashes and power loss in the first block are simulated
(`tests/support/sim_directory.hpp`). In CI all 7 builds pass, Linux and macOS,
sanitizers included ([run](https://github.com/Kesh3805/agora/actions/runs/49540937246)), and 40 of 40 injected bugs
are caught ([run](https://github.com/Kesh3805/agora/actions/runs/49540937089)). Two earlier runs each let one
through; both exposed test gaps, now closed.
Costs: [m3-durability](docs/measurement/m3-durability.md).

### M4 evidence so far (2026-12-16, branch `m4-feed`)

```text
agora_feed_tests -> 35 test case(s) run, 0 failed
  rebuilt books equal the exchange's: 35003 comparisons over 24 seeds (16726 adds, 10642 executions, 5174 replaces)
  lossy channel: 583 gaps, 521 refilled, 570 restarts, 9869 comparisons, 0 wrong books
  ITCH: hand-written fixture for all 23 message types in the document; every truncation and extension refused
  ITCH books equal the exchange's: 36404 comparisons over 24 seeds
  fast books do exactly what the simple ones do: 360000 messages, 187000 of them refused by both, up to 1547 levels a side
  ITCH fuzz: 377664 damaged messages: 258963 were still possible messages, 118701 refused
agora_dataset_fixtures -> 2 datasets match their manifests and generate to the same bytes
```

All 7 CI builds pass on commit `d552648` ([run](https://github.com/Kesh3805/agora/actions/runs/49741908648)), so the
datasets generate to the same bytes on Linux and macOS as on Windows, where they were made. Mutation check on that commit:
75 of 75 injected bugs caught ([run](https://github.com/Kesh3805/agora/actions/runs/49741908710)).
With the faster books: 83 of 83, commit `157e458` ([run](https://github.com/Kesh3805/agora/actions/runs/49775171084)), and all 7 CI
builds pass on `d6e2b91` ([run](https://github.com/Kesh3805/agora/actions/runs/49775479366)).

Read from console output; no log is stored. The venue never reduces an order in place and has no undisplayed trades, so
`Reduce` and `Trade` messages are tested by hand only, not against the exchange.

Decode+apply speed on Linux ([perf4](docs/measurement/perf4-feed-books.md), 2,700 measurements, all valid; first
version: [m4-feed](docs/measurement/m4-feed.md)): after replacing the books (ADR-0012) the 5 M messages/s hypothesis is
**met on four of five workloads** (medians 8.6 to 14.0 M/s) and **narrowly missed on w2-100k**, about 50,000 price levels a
side (4.95 and 4.82 M/s). The 20 M/s stretch is missed everywhere. The old books are now the test reference.

### What the M1 tests cover

| PRD requirement | Where |
|---|---|
| FIFO and price priority, maker-price execution | handwritten `match:*`; auditor checks every trade hits best-priority maker |
| Partial and multiple fills, rest and crossing | `match:*`, `tif:*` |
| IOC / FOK / market (bounded) | `tif:*`, `market:*` |
| Cancel / replace (priority loss, new identity, crossing replace) | `cancel:*`, `replace:*` |
| Invalid ids, ownership, malformed enums, bounds | `validation:*`, `replace: validation order`, property flow |
| Arithmetic bounds / overflow | `checked:*` (200k pairs vs 128-bit), `instrument:*`, `market: collar ... int64 limits` |
| Capacity exhaustion (book, idempotency table, id space) | `capacity:*`, `idempotency: bounded table`, `identity:*` |
| Idempotent retries / conflicting duplicates | `idempotency:*` |
| Conservation, no duplicate application, unique exec ids | `EventAuditor` on every event of every test |
| Order lookup / levels / aggregates / best prices agree | `RefBook::check_invariants` after every command; auditor vs snapshot |
| Book never crossed after a command | invariants + auditor "rested while marketable" |
| Determinism | `determinism:*` |

### Mutation check (does the suite catch real bugs?)

Six deliberate bugs were injected one at a time into `reference/src/ref_book.cpp`, then reverted
(file verified byte-identical afterwards). Property suite run alone with 16 seeds:

| Mutant | Handwritten unit tests | Property suite alone |
|---|---|---|
| M1 trade at taker's limit instead of maker price | 7 cases fail | detected, shrunk to 2 commands |
| M2 FOK without preflight | 1 case fails | detected, shrunk to 5 commands (*) |
| M3 LIFO instead of FIFO | 2 cases fail | detected ("price-time priority violated: expected maker o6") |
| M4 cancel leaves a stale index entry | 6 cases fail | detected |
| M5 IOC residual rests instead of canceling | 2 cases fail | detected, shrunk to 1 command |
| M6 worst price matched first | 6 cases fail | detected, shrunk to 3 commands |

(*) In the first round M2 **survived** the property suite: the auditor did not know time-in-force. Fix:
`OrderAccepted` now carries TIF and the auditor maintains its own price-time view (FOK liquidity check,
exhaustive-matching check, best-maker check). This is a real negative result that changed the design.

### M2 gate evidence (2026-12-15)

```text
ctest --preset debug / --preset release        -> 100% tests passed out of 3 (unit, oracle, property),
                       Windows, before 6df2ceb
agora_unit_tests    -> 135 cases (counted in the source at 6df2ceb): 27 handwritten traces x 4 engines,
                       10 container/pool tests, 10 Sequenced idempotency tests, 7 core tests
agora_oracle_tests  -> 2 cases. 64 seeds x 4000 commands, lockstep ref / pool_sparse / pool_dense / pool_hashed:
                       every event equal per command, snapshots every 32 commands, invariants + auditor per command
                       Linux, GCC 14.2 Release, 6df2ceb or later: 256,000 commands, 485,170 events,
                       45,176 trades identical across 4 engines
agora_property_tests -> 4 cases; golden hash 0x084ce0dac06cbdf9 on Linux, same as on Windows
```

The Linux totals were read from console output; no log is stored.

**Old oracle limitation.** Until `6df2ceb` the oracle's prices stayed inside one 64-tick bitmap word. Its earlier
passes (480,784 events and 45,934 trades on Windows, 122 unit cases at that time) therefore did not test crossings
between bitmap words or summary levels. The oracle now cycles through five price profiles: one word, word edge,
summary edge, negative band, and wide band with large quantities. A quarter of the seeds also run the engines in
Sequenced idempotency mode.

Mutation check on the M2 code (each injected alone, then reverted byte-identical; oracle at 16 seeds, before
`6df2ceb` widened it; not re-run since; no log stored):

| Mutant | Unit tests | Oracle |
|---|---|---|
| P1 sweep leaves level aggregate stale | 16 cases fail | detected, shrunk to 2 commands |
| P2 rest links at FIFO front (LIFO) | 8 cases fail | detected (snapshot), shrunk to 2 |
| P3 unlink forgets tail update | **0 fail** | detected (self-check), shrunk to 19 |
| P4 dense bids iterate worst first | 4 cases fail | detected, shrunk to 2 |
| P5 hash erase without backward shift | 1 case fails | detected, shrunk to 8 |
| P6 bitmap clear never propagates up | 1 case fails | **first round: crashed (segfault), no diagnosis** → added Debug invariant check in descent; now detected and shrunk to 2 |
| P7 pool generation not bumped | 2 cases fail | not detected (the id map never holds stale handles; only the dedicated reuse test sees it) |
| Ex.3 (lesson) read slot index after `erase` | **0 fail** | detected, shrunk to 8 |

Every mutant is caught by at least one layer; P3 and Ex.3 *only* by the oracle, P7 *only* by unit tests.

## 4. Benchmarks (exploratory; see disclosures)

**M2 matrix** (`experiments/runs/20261215T073151Z-m2/`, 360 runs, all valid; full analysis in
`docs/measurement/m2-engines.md`). Book boundary, median M ops/s with replicate range:

| workload | ref | pool_sparse | pool_dense |
|---|---|---|---|
| w1-10k | 1.26 [0.38–2.24] | 6.22 [2.41–7.65] | 6.38 [2.63–11.31] |
| w1-100k | 0.18 [0.12–0.57] | 3.02 [2.61–4.60] | 3.83 [1.39–6.09] |
| w2-100k | 0.50 [0.42–0.64] | **0.008** [0.005–0.013] | 1.31 [0.96–3.53] (207 MB) |
| w3-10k | 0.96 [0.51–1.96] | 5.57 [2.50–8.45] | 6.69 [3.04–12.74] |
| w4-10k | 1.27 [0.43–1.83] | 2.30 [1.89–6.89] | 7.30 [2.60–9.38] |

Pool books: 0.000 heap allocs/op at both boundaries. Exchange boundary, pool_dense on W1–W4: medians 2.0–3.7 M
ops/s. Without W2, venue work is 29–54% of pool_dense's per-command time by medians; W2 is unresolved. Replicate
ranges are 1.5–6.6× wide (12 of 36 configurations exceed 4×) on an unpinned shared laptop.

**Performance step 1** (`experiments/runs/20261215T092823Z-perf1/`, 540 pinned runs, all valid; analysis in
`docs/measurement/perf1-idempotency.md`). Opt-in Sequenced idempotency (ADR-0009) vs Exact, pool_dense,
exchange boundary: **1.9× on W1-10k and 1.4× on W1-100k (non-overlapping ranges)**; 1.3–2.0× median elsewhere.
Whole venue (pool_dense + Sequenced vs reference + Exact): **3.4–11× on W1–W4, all non-overlapping**;
p99.9 service time 2.4–4.6 µs vs 10–27 µs. pool_hashed vs pool_dense: unresolved (overlapping ranges).

**Performance step 2** (`experiments/runs/20261215T104357Z-perf2-emission/`, 200 paired runs, all valid;
`docs/measurement/perf2-emission.md`). Events are built in place instead of copied in. pool_dense, paired median
1.02-1.23x; by the pre-set rule **4 wins, 6 unresolved, 0 losses** over 10 configurations. The ratios to the
reference above predate this change, which also affects the reference engine.

**All engines re-measured on Linux** ([linux-engines](docs/measurement/linux-engines.md), 5 replicates): `pool_dense`
runs at 3.2-9.8x the reference for the book and 2.0-4.7x for the whole exchange with Exact idempotency on W1-W4,
non-overlapping ranges. On W0 it is 1.2x for the book and no different for the exchange.

**Durability** ([m3-durability](docs/measurement/m3-durability.md)): journaling without sync runs at about a sixth of
in-memory speed; with one sync per 256 commands at about a tenth.

**W0 (M0 control):**

W0 crossing-pairs control, reference engine, run `experiments/runs/20261215T063040Z-w0/`
(manifest, 20 raw JSON files, summary). Median of 5 separate-process replicates, Release `-O3 -DNDEBUG`:

| Boundary | Throughput, M ops/s (min–max) | Heap allocs/op | p50 / p99 / p99.9 service time (ns, incl. timer) |
|---|---|---|---|
| book | 3.26 (1.54–3.52) | 1.50 | 400 / 1200 / 5300 |
| exchange | 0.74 (0.60–0.95) | 2.50 | 700 / 4100 / 22700 |

Disclosures: one price, ≤ 1 resting order, not a market; closed loop (service time, not latency under load);
`steady_clock` resolution here is **100 ns**, so latency values are quantised to 100 ns and include two clock
reads; shared laptop, no pinning, power plan not controlled, wide dispersion; the reference engine is
intentionally unoptimized. Not comparable to the PRD's Stage 0 figures (A1). The 104 ms worst case on the
exchange boundary is *hypothesised* to be idempotency-table rehashing — not verified.

## 5. Environment where verification ran

Windows 11 Pro 10.0.22631 x86-64 · Intel Core i5-1135G7 (4C/8T) · MinGW-w64 GCC 16.2.0 (WinLibs UCRT,
posix threads) · CMake 4.4.4 · Ninja 1.13.2 · Python 3.12.9. Not a PRD target platform (macOS ARM64 / Linux
x86-64); see A3.

## 6. Unresolved assumptions and limitations

| ID | Item | Impact | Next action |
|---|---|---|---|
| A1 | **Stage 0 starter and logs not present** in the workspace | W0 "reproduce starter" gate not met | Owner to supply; ADR-0007 |
| A2 | ASan/UBSan are unavailable on MinGW GCC. **Resolved for Linux:** GCC 14 and Clang 18 ASan+UBSan builds pass all suites in CI ([run](https://github.com/Kesh3805/agora/actions/runs/49531814600), commit `f26255c`) | Sanitizer findings appear only after a push. TSan not applicable yet (single-threaded) | Keep the CI jobs green |
| A3 | macOS ARM64: **resolved 2026-12-15.** AppleClang release and ASan+UBSan builds pass all suites in CI ([run](https://github.com/Kesh3805/agora/actions/runs/49535719037), commit `456465b`). Linux x86-64 passes in CI (GCC 14 Debug/Release, Clang 18 Debug; [run](https://github.com/Kesh3805/agora/actions/runs/49531814600)) with the same golden hash as Windows | No macOS benchmarks | Keep the CI jobs green |
| A4 | ~~License not chosen~~ **Resolved 2026-12-15:** owner chose Apache-2.0 (`LICENSE`) | — | Third-party data/spec terms still audited per dataset (M4, M10) |
| A5 | ~~No git repository~~ **Resolved 2026-12-15:** public repo https://github.com/Kesh3805/agora. The W0 run predates it and records only a source-tree SHA-256; new runs record the git revision too | — | — |
| A6 | No self-trade prevention (by design, V1) | Same-source orders match | Separate spec later |
| A7 | Conservative capacity admission refuses fillable GTC orders when full | Documented behaviour; pool books rely on it (fixed pools) | Revisit only with a measured need |
| A8 | Shared venue layer is not cross-checked by engine comparison | Validation bugs rely on handwritten tests | ADR-0004 |
| A9 | Logical time is carried but not validated (monotonicity, bounds) | Scheduler (M6) must own this | M6 |
| A10 | Benchmark machine is a shared laptop. M2 ran unpinned with 1.5–6.6× replicate dispersion; perf steps 1 and 2 were pinned to one CPU and are still noisy | M2 and perf step 1 claim only non-overlapping ranges; perf step 2 uses a paired sign test | Pinned/dedicated Linux host (M9) |
| A11 | M2 (unpinned) worst service times per configuration: 4.9–1,343 ms ref, 0.45–626 ms pool_sparse, 1.6–93 ms pool_dense. In the pinned perf1 run, 49 of 54 configurations stay below 4 ms | Hypothesised OS preemption; not verified | Measure with ETW/perf on a quiet host |

| A12 | Known limits of recovery, from an independent review: a file can ask for very large allocations (dedup table, books) before it is rejected; whole chunks are read into memory; a directory-entry sync that failed and then succeeds is trusted; Windows documents no way to sync a directory; a tail cut exactly between records is not reported; faults during recovery after a failed sync, and during writes after a resume, are only partly tested; old chunks cannot be removed yet | Trusted local files only; supply `require_ingress` where acknowledgements are tracked | Before any multi-user use |
| A13 | ~~Raw Linux benchmark files only on the rented machine~~ **Resolved 2026-12-15:** in `experiments/runs/`, checked against every published table | - | - |
| A14 | ~~ITCH 5.0 specification could not be read~~ **Resolved 2026-12-16:** supplied by the owner, pinned in ADR-0011. **No real Nasdaq data has been read:** every ITCH fixture is invented values in the documented layout | Agreement with the real feed is untested | A licensed or freely offered sample, with its terms checked first |
| A15 | MoldUDP64 has no checksum, and two different messages with one sequence number cannot be told apart. Packets that arrive after a gap are not kept. Gaps and damage are injected in memory; no network was involved | A flipped bit that forms another possible message is applied | By design, see ADR-0011 |

## 7. Next step

Done: `pool_hashed` measured; idempotency overhead measured, then reduced by opt-in Sequenced mode (ADR-0009);
event emission made in-place (perf step 2); order id map made compact (16-byte slots). Filling it at most 1/4
was tried and reverted: slower at 100k resting orders ([perf3](docs/measurement/perf3-id-map.md)). All engines re-measured on Linux. M3
done, with the limits in A12. M4
done, with the limits in A14 and A15. Next: M5 (order management, risk, ledger, local gateway), starting with a design draft.

## Corrections (2026-12-15)
No results table changed. §4 said the venue layer is the dominant cost, gave 2.0–3.7 M ops/s for all pool books
(pool_sparse on W2 is 0.0088) and gave 2–4× ranges. A11 gave 4–93 ms maxima for all engines. §3 gave 122 unit
cases, which was true before the Sequenced tests. All now match the raw data or the source.
