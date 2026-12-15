#!/usr/bin/env python3
"""Run the M2 benchmark matrix (W0-W4 x engines x boundaries x modes) and write
an evidence bundle.

Design:
  * Every measurement is a separate process (fresh heap and caches).
  * Replicates are INTERLEAVED: replicate r runs every configuration once, in
    an order shuffled with a recorded seed, before replicate r+1 starts. Slow
    drift on a shared machine (thermals, background work) then spreads over
    all engines instead of biasing whichever ran last.
  * A run whose `valid` is false (output differs from the reference engine, or
    the book's invariants fail) is kept in raw/ and reported as INVALID; it is
    never summarized as a result.

Writes experiments/runs/<run_id>/{manifest.json, raw/*.json, summary.md}.

Usage: python scripts/bench.py [--replicates 5] [--workloads w0,w1-10k,...]
       [--engines ref,pool_sparse,pool_dense] [--boundaries book,exchange]
       [--modes throughput,latency]
Only the Python standard library is used.
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import platform
import random
import statistics
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_w0 import ROOT, cpu_name, git_revision, source_tree_hash  # noqa: E402

ALL_WORKLOADS = ["w0", "w1-10k", "w1-100k", "w2-100k", "w3-10k", "w4-10k"]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build/release")
    ap.add_argument("--replicates", type=int, default=5)
    ap.add_argument("--workloads", default=",".join(ALL_WORKLOADS))
    ap.add_argument("--engines", default="ref,pool_sparse,pool_dense")
    ap.add_argument("--boundaries", default="book,exchange")
    ap.add_argument("--modes", default="throughput,latency")
    ap.add_argument("--workload-seed", type=int, default=1001)
    ap.add_argument("--order-seed", type=int, default=20261215)
    ap.add_argument("--out", default="experiments/runs")
    ap.add_argument("--tag", default="m2")
    ap.add_argument("--pin", type=int, default=-1, help="pin each benchmark process to this CPU, high priority")
    args = ap.parse_args()

    exe = ROOT / args.build / "benchmarks" / ("agora_bench.exe" if sys.platform == "win32" else "agora_bench")
    if not exe.exists():
        print(f"benchmark binary not found: {exe}", file=sys.stderr)
        return 2

    configs = [(w, e, b, m) for w in args.workloads.split(",") for e in args.engines.split(",")
               for b in args.boundaries.split(",") for m in args.modes.split(",")]
    started = dt.datetime.now(dt.timezone.utc)
    run_id = started.strftime("%Y%m%dT%H%M%SZ") + f"-{args.tag}"
    run_dir = ROOT / args.out / run_id
    (run_dir / "raw").mkdir(parents=True, exist_ok=False)
    # Hash the sources BEFORE running, so the manifest describes what was built.
    tree_hash, revision = source_tree_hash(), git_revision()

    rng = random.Random(args.order_seed)
    results: dict[tuple, list] = {c: [] for c in configs}
    failures, orders = [], []
    for rep in range(1, args.replicates + 1):
        order = configs[:]
        rng.shuffle(order)
        orders.append(["/".join(c) for c in order])
        for c in order:
            w, e, b, m = c
            cmd = [str(exe), "--workload", w, "--engine", e, "--boundary", b, "--mode", m,
                   "--seed", str(args.workload_seed), "--pin", str(args.pin)]
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
            name = f"{w}-{e}-{b}-{m}-r{rep}.json"
            (run_dir / "raw" / name).write_text(proc.stdout, encoding="utf-8")
            try:
                rec = json.loads(proc.stdout)
            except json.JSONDecodeError:
                rec = None
            if rec is None or proc.returncode not in (0, 1):
                failures.append(f"{name}: rc={proc.returncode} stderr={proc.stderr.strip()[:300]}")
                print(f"r{rep} {'/'.join(c)}: CRASHED rc={proc.returncode}", flush=True)
                continue
            if not rec["valid"]:
                failures.append(f"{name}: INVALID (equivalent={rec['equivalent_to_reference']}, invariants={rec['invariants']})")
            results[c].append(rec)
            print(f"r{rep} {'/'.join(c)}: {rec['ops_per_s']/1e6:.3f} M ops/s valid={rec['valid']}", flush=True)

    first = next((rs[0] for rs in results.values() if rs), None)
    manifest = {
        "schema_version": 1,
        "run_id": run_id,
        "purpose": "M2 engine comparison: reference vs pool_sparse vs pool_dense on W0-W4",
        "started_utc": started.isoformat(),
        "finished_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "replicates_per_config": args.replicates,
        "replicate_unit": "separate process; interleaved across configurations",
        "order_seed": args.order_seed,
        "execution_order": orders,
        "workload_seed": args.workload_seed,
        "workload_version": first["workload_version"] if first else None,
        "source_tree_sha256": tree_hash,
        "git_revision": revision,
        "environment": {
            "cpu": cpu_name(),
            "logical_cpus": os.cpu_count(),
            "os": platform.platform(),
            "python": platform.python_version(),
            "cpu_pinning": first["pinning"] if first and "pinning" in first else "none",
            "priority": "HIGH_PRIORITY_CLASS (Windows) per process" if args.pin >= 0 else "default",
            "turbo_power_plan": "not controlled / not recorded",
            "machine_dedicated": False,
            "notes": "Interactive workstation; other processes running. Exploratory evidence only.",
        },
        "build": first["build"] if first else None,
        "binary": os.path.relpath(exe, ROOT),
        "configurations": ["/".join(c) for c in configs],
        "failures": failures,
    }
    (run_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    (run_dir / "summary.md").write_text(summarize(manifest, results, args), encoding="utf-8")
    print(f"\nwrote {run_dir}; failures: {len(failures)}")
    return 0 if not failures else 1


def summarize(manifest: dict, results: dict, args) -> str:
    med = statistics.median
    out = [f"# M2 benchmark matrix — run {manifest['run_id']}", "",
           f"CPU: {manifest['environment']['cpu']}  ", f"OS: {manifest['environment']['os']}  ",
           f"Build: {manifest['build']['type']}, {manifest['build']['compiler']}, flags `{manifest['build']['flags']}`  ",
           f"Source tree SHA-256: `{manifest['source_tree_sha256'][:16]}…`, git `{manifest['git_revision']}`  ",
           f"Replicates: {args.replicates} interleaved processes per configuration (order seed {args.order_seed}); "
           "no pinning; shared machine.  ",
           f"Workload seed {args.workload_seed}, workload definition version {manifest['workload_version']}.", ""]
    if manifest["failures"]:
        out += ["## FAILURES (excluded from every table)", ""] + [f"- {f}" for f in manifest["failures"]] + [""]

    workloads = list(dict.fromkeys(c[0] for c in results))
    engines = list(dict.fromkeys(c[1] for c in results))
    boundaries = list(dict.fromkeys(c[2] for c in results))

    def valid(c):
        return [r for r in results.get(c, []) if r["valid"]]

    out += ["## Workloads as realized (from the generator; identical for every engine)", "",
            "| workload | measured ops | new / cancel / replace / aggressive % | IOC / FOK / market | FOK unfillable | trades per aggressive | resting p50 (min–max) | end levels bid / ask |",
            "|---|---:|---|---|---:|---:|---|---|"]
    for w in workloads:
        rs = next((valid(c) for c in results if c[0] == w and valid(c)), None)
        if not rs:
            continue
        r = rs[0]
        s, n = r["workload_stats"], r["ops"]
        mix = " / ".join(f"{100 * s[k] / n:.1f}" for k in ("cmd_new_passive", "cmd_cancel", "cmd_replace", "cmd_aggressive"))
        out.append(f"| {w} | {n:,} | {mix} | {s['aggr_ioc']:,} / {s['aggr_fok']:,} / {s['aggr_market']:,} | "
                   f"{s['fok_unfillable']:,} | {s['trades_per_aggressive']:.2f} | {s['resting_p50']:,} "
                   f"({s['resting_min']:,}–{s['resting_max']:,}) | {s['end_bid_levels']:,} / {s['end_ask_levels']:,} |")
    out += ["", "Descriptions:", ""]
    for w in workloads:
        rs = next((valid(c) for c in results if c[0] == w and valid(c)), None)
        if rs:
            out.append(f"- **{w}**: {rs[0]['description']}")

    for b in boundaries:
        out += ["", f"## Throughput — `{b}` boundary (median M ops/s, [min–max] over replicates)", "",
                "| workload | " + " | ".join(engines) + " | " + " | ".join(f"{e} allocs/op" for e in engines) + " |",
                "|---|" + "---:|" * (2 * len(engines))]
        for w in workloads:
            cells, allocs = [], []
            for e in engines:
                rs = valid((w, e, b, "throughput"))
                if not rs:
                    cells.append("—")
                    allocs.append("—")
                    continue
                v = [r["ops_per_s"] / 1e6 for r in rs]
                cells.append(f"{med(v):.3f} [{min(v):.3f}–{max(v):.3f}]")
                allocs.append(f"{med(r['heap_allocs_per_op'] for r in rs):.3f}")
            out.append(f"| {w} | " + " | ".join(cells) + " | " + " | ".join(allocs) + " |")

    for b in boundaries:
        out += ["", f"## Service time — `{b}` boundary (closed loop, ns; median over replicates of each percentile; max = worst replicate)", "",
                "| workload | engine | p50 | p99 | p99.9 | max |", "|---|---|---:|---:|---:|---:|"]
        for w in workloads:
            for e in engines:
                rs = valid((w, e, b, "latency"))
                if not rs:
                    continue
                L = [r["latency_ns"] for r in rs]
                out.append(f"| {w} | {e} | {med(x['p50'] for x in L):.0f} | {med(x['p99'] for x in L):.0f} | "
                           f"{med(x['p999'] for x in L):.0f} | {max(x['max'] for x in L):.0f} |")

    out += ["", "## Memory (book boundary, throughput runs; median bytes)", "",
            "| workload | engine | book static bytes (declared) | heap peak since engine construction |", "|---|---|---:|---:|"]
    for w in workloads:
        for e in engines:
            rs = valid((w, e, "book", "throughput"))
            if not rs:
                continue
            sb = [r["book_static_bytes"] for r in rs if "book_static_bytes" in r]
            out.append(f"| {w} | {e} | {f'{med(sb):,.0f}' if sb else 'n/a (node-based)'} | "
                       f"{med(r['heap_peak_bytes_since_construction'] for r in rs):,.0f} |")

    clocks = [r["clock"] for rs in results.values() for r in rs if "clock" in r]
    out += ["", "## Disclosures", "",
            f"- Clock: steady_clock, measured resolution {med(c['resolution_ns'] for c in clocks) if clocks else '?'} ns; "
            f"empty timer pair p50 {med(c['empty_pair_p50_ns'] for c in clocks) if clocks else '?'} ns. "
            "Latency values are multiples of the resolution; nothing was subtracted.",
            "- Closed loop: service time, not latency under offered load (no coordinated-omission correction applies).",
            "- Every run's events were folded into a checksum and compared, with the final snapshot hash, to the",
            "  reference engine replaying the same input in the same process; book invariants were checked after the",
            "  timed region. Rows include only runs where all of that held.",
            "- `book` boundary: recorded book operations (venue ids, already validated) + event production + consumption.",
            "  `exchange` boundary: `Exchange::process` (idempotency, validation, id allocation, book) + consumption.",
            "  Neither includes I/O, persistence, network, risk or strategy.",
            "- Workloads are synthetic (uniform passive placement, i.i.d. command choice). They exercise data-structure",
            "  regimes; they are not models of any real market and say nothing about one.",
            "- 'heap peak since engine construction' includes the engine's pre-allocated storage and the prefill.",
            "- Shared, unpinned workstation; dispersion columns show what that cost. Exploratory evidence only.", ""]
    return "\n".join(out)


if __name__ == "__main__":
    sys.exit(main())
