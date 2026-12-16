# AGORA — Computational Markets Research Laboratory

An open, reproducible laboratory for studying market mechanisms, matching-engine data structures and
performance measurement. **Simulation only**: no real orders, no exchange connectivity, no investment advice,
no claim of profitability.

> Ambition is unlimited. Claims are bounded by evidence.

**Current state (2026-12-16): M0 and M4 partial, M1, M2 and M3 complete.** A reference exchange (price-time
priority; GTC, IOC, FOK, bounded market; cancel; replace; sessions; idempotent retries; explicit capacity
limits) with handwritten trace tests, seeded property tests, an independent event auditor and a disclosed W0
control benchmark. Three pool-based order books (dense, sparse and hashed price indexes) are checked event for
event against the reference and benchmarked on synthetic workloads ([results and
limits](docs/measurement/m2-engines.md)). A checksummed journal with crash recovery, snapshots and checked replay is
tested against simulated power loss and real process kills, not against a real power cut ([cost](docs/measurement/m3-durability.md)). A synthetic
market data feed can be rebuilt into books that match the exchange, with gaps detected
([speed](docs/measurement/perf4-feed-books.md)). A
[documented subset](docs/design/itch50-support.md) of Nasdaq TotalView-ITCH 5.0 can be read; it has been tested on
invented messages only, never on real data. Everything else in the PRD is **not implemented yet** — see
[IMPLEMENTATION_STATUS.md](IMPLEMENTATION_STATUS.md).

## Build and test

Requires CMake ≥ 3.23, Ninja and a C++20 GCC or Clang. No other dependencies.

```sh
cmake --preset debug   && cmake --build --preset debug   && ctest --preset debug
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset asan    && cmake --build --preset asan    && ctest --preset asan     # Linux/macOS only
```

Verified mainly on Windows 11 x86-64 with MinGW-w64 GCC 16.2 (Debug and Release). Linux x86-64
builds with GCC 14 and Clang 18, including ASan+UBSan, run in CI ([workflow](.github/workflows/ci.yml)); see
IMPLEMENTATION_STATUS for what has been confirmed. macOS is not verified.

## Try it

```sh
build/release/tools/agora_trace sweep      # a marketable order sweeping three levels, event by event
build/release/tools/agora_trace replace    # replace loses priority; idempotent retry
build/release/tools/agora_trace session    # session close expires resting orders
python scripts/bench_w0.py --replicates 5  # W0 control benchmark -> experiments/runs/<id>/
AGORA_PROP_SEEDS=500 build/release/tests/agora_property_tests   # longer property run
```

## Map

| Path | What |
|---|---|
| `core/` | units, checked arithmetic, commands, events, emitter, snapshot, canonical hash, PRNG, event auditor |
| `venue/` | `Exchange<Book>` venue state machine and the `OrderBook` concept |
| `reference/` | `RefBook`, the deliberately simple oracle book |
| `book/` | `PoolBook`: order pool, matching, and dense, sparse and hashed price indexes |
| `tests/` | handwritten traces (`unit/`), engine equivalence (`oracle/`), property tests (`property/`), harness and generators (`support/`) |
| `benchmarks/`, `scripts/` | W0 control and W0–W4 engine benchmarks, evidence-bundle runners |
| `experiments/runs/` | run manifests and raw benchmark output |
| `docs/domain/` | the V1 command/event/matching contract |
| `docs/adr/` | architectural decision records |
| `docs/lessons/` | model answers for the owner guide |
| [OWNER_GUIDE.md](OWNER_GUIDE.md) | lessons, reading order, exercises, defense questions |

## License

[Apache License 2.0](LICENSE). Applies to AGORA's original code and documentation. Third-party material,
including any future datasets or specifications such as Nasdaq ITCH, keeps its own terms and is not
relicensed by this repository.
