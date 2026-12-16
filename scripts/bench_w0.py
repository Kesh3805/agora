#!/usr/bin/env python3
"""Run the W0 crossing-pairs control benchmark and write an evidence bundle.

Each replicate is a separate process (fresh heap, fresh caches), so dispersion
across replicates includes process-level variation. Writes:

  experiments/runs/<run_id>/manifest.json   environment, build, source hash, commands
  experiments/runs/<run_id>/raw/*.json      one JSON object per replicate (unmodified)
  experiments/runs/<run_id>/summary.md      medians, min/max, and the disclosures

Usage:  python scripts/bench_w0.py [--build build/release] [--replicates 5]
Only the Python standard library is used.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import platform
import statistics
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE_DIRS = ["core", "reference", "venue", "book", "replay", "feed", "benchmarks", "tests", "tools", "scripts", "CMakeLists.txt", "CMakePresets.json"]


def source_tree_hash() -> str:
    """SHA-256 over sorted (path, content) of the source tree: a code revision
    for an unversioned checkout. Equal hash => identical sources."""
    h = hashlib.sha256()
    files: list[Path] = []
    for entry in SOURCE_DIRS:
        p = ROOT / entry
        if p.is_file():
            files.append(p)
        elif p.is_dir():
            files.extend(f for f in p.rglob("*") if f.is_file() and f.suffix in {".hpp", ".cpp", ".inc", ".txt", ".json", ".py"})
    for f in sorted(files, key=lambda x: x.relative_to(ROOT).as_posix()):
        h.update(f.relative_to(ROOT).as_posix().encode())
        h.update(b"\0")
        h.update(f.read_bytes())
        h.update(b"\0")
    return h.hexdigest()


def git_revision() -> str | None:
    try:
        out = subprocess.run(["git", "rev-parse", "HEAD"], cwd=ROOT, capture_output=True, text=True, timeout=10)
        if out.returncode == 0:
            dirty = subprocess.run(["git", "status", "--porcelain"], cwd=ROOT, capture_output=True, text=True).stdout
            return out.stdout.strip() + ("-dirty" if dirty.strip() else "")
    except (OSError, subprocess.SubprocessError):
        pass
    return None


def cpu_name() -> str:
    if sys.platform == "win32":
        try:
            out = subprocess.run(
                ["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_Processor).Name"],
                capture_output=True, text=True, timeout=30)
            if out.stdout.strip():
                return out.stdout.strip()
        except (OSError, subprocess.SubprocessError):
            pass
    elif sys.platform == "darwin":
        out = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True)
        if out.stdout.strip():
            return out.stdout.strip()
    else:
        try:
            for line in Path("/proc/cpuinfo").read_text().splitlines():
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
        except OSError:
            pass
    return platform.processor() or "unknown"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build/release")
    ap.add_argument("--replicates", type=int, default=5)
    ap.add_argument("--ops", type=int, default=2_000_000)
    ap.add_argument("--latency-ops", type=int, default=1_000_000)
    ap.add_argument("--out", default="experiments/runs")
    args = ap.parse_args()

    exe = ROOT / args.build / "benchmarks" / ("agora_bench_w0.exe" if sys.platform == "win32" else "agora_bench_w0")
    if not exe.exists():
        print(f"benchmark binary not found: {exe}", file=sys.stderr)
        return 2

    started = dt.datetime.now(dt.timezone.utc)
    run_id = started.strftime("%Y%m%dT%H%M%SZ") + "-w0"
    run_dir = ROOT / args.out / run_id
    (run_dir / "raw").mkdir(parents=True, exist_ok=False)

    configs = []
    for boundary in ("book", "exchange"):
        configs.append((boundary, "throughput", args.ops))
        configs.append((boundary, "latency", args.latency_ops))

    commands, results = [], {}
    for boundary, mode, ops in configs:
        key = f"{boundary}-{mode}"
        results[key] = []
        for rep in range(1, args.replicates + 1):
            cmd = [str(exe), "--boundary", boundary, "--mode", mode, "--ops", str(ops), "--warmup", "200000"]
            commands.append(" ".join(Path(c).name if i == 0 else c for i, c in enumerate(cmd)))
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
            raw_path = run_dir / "raw" / f"{key}-r{rep}.json"
            raw_path.write_text(proc.stdout, encoding="utf-8")
            if proc.returncode != 0:
                print(f"{key} r{rep}: FAILED rc={proc.returncode}\n{proc.stderr}", file=sys.stderr)
                return 1
            rec = json.loads(proc.stdout)
            results[key].append(rec)
            print(f"{key} r{rep}: {rec['ops_per_s']/1e6:.2f} M ops/s valid={rec['valid']}")

    manifest = {
        "schema_version": 1,
        "run_id": run_id,
        "workload": "W0-crossing-pairs (educational control; one price; max one resting order)",
        "started_utc": started.isoformat(),
        "finished_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "replicates_per_config": args.replicates,
        "replicate_unit": "separate process",
        "source_tree_sha256": source_tree_hash(),
        "git_revision": git_revision(),
        "environment": {
            "cpu": cpu_name(),
            "logical_cpus": os.cpu_count(),
            "os": platform.platform(),
            "python": platform.python_version(),
            "cpu_pinning": "none",
            "priority": "default",
            "turbo_power_plan": "not controlled / not recorded",
            "machine_dedicated": False,
            "notes": "Interactive laptop-class workstation; other processes running. Exploratory evidence only.",
        },
        "build": results["book-throughput"][0]["build"],
        "binary": str(exe.relative_to(ROOT)),
        "commands": commands,
        "raw_files": sorted(p.name for p in (run_dir / "raw").iterdir()),
    }
    (run_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    def stats(vals):
        return statistics.median(vals), min(vals), max(vals)

    lines = [f"# W0 crossing pairs — run {run_id}", "",
             "**Educational control, not a market.** One price, at most one resting order, every pair",
             "crosses. Engine: reference oracle (std::map + std::list). Not a claim about realistic flow.", "",
             f"CPU: {manifest['environment']['cpu']}  ", f"OS: {manifest['environment']['os']}  ",
             f"Build: {manifest['build']['type']}, {manifest['build']['compiler']}, flags `{manifest['build']['flags']}`  ",
             f"Source tree SHA-256: `{manifest['source_tree_sha256'][:16]}…`  ",
             f"Replicates: {args.replicates} processes per configuration; no pinning; shared machine.", "",
             "## Throughput (one timer around the loop; includes event consumption)", "",
             "| boundary | median M ops/s | min | max | median M events/s | heap allocs/op | valid |",
             "|---|---:|---:|---:|---:|---:|---|"]
    for b in ("book", "exchange"):
        rs = results[f"{b}-throughput"]
        med, lo, hi = stats([r["ops_per_s"] / 1e6 for r in rs])
        ev = statistics.median(r["events_per_s"] / 1e6 for r in rs)
        al = statistics.median(r["heap_allocs_per_op"] for r in rs)
        lines.append(f"| {b} | {med:.2f} | {lo:.2f} | {hi:.2f} | {ev:.2f} | {al:.2f} | {all(r['valid'] for r in rs)} |")
    lines += ["", "## Per-operation service time (closed loop; timer pair per op; INCLUDES timer overhead)", "",
              "| boundary | n per replicate | median p50 ns | median p99 ns | median p99.9 ns | worst max ns | clock resolution ns | empty timer pair p50 ns |",
              "|---|---:|---:|---:|---:|---:|---:|---:|"]
    for b in ("book", "exchange"):
        rs = results[f"{b}-latency"]
        L = [r["latency_ns"] for r in rs]
        lines.append(
            f"| {b} | {L[0]['n']} | {statistics.median(x['p50'] for x in L):.0f} | {statistics.median(x['p99'] for x in L):.0f} | "
            f"{statistics.median(x['p999'] for x in L):.0f} | {max(x['max'] for x in L):.0f} | "
            f"{statistics.median(r['clock']['resolution_ns'] for r in rs):.0f} | {statistics.median(r['clock']['empty_pair_p50_ns'] for r in rs):.0f} |")
    lines += ["", "## Disclosures", "",
              "- Closed-loop: each operation starts when the previous one ends. This is service time,",
              "  not latency under offered load, and is immune to queueing (coordinated omission).",
              "- Latency samples include the cost of two clock reads; see the empty-timer-pair column.",
              "  No overhead was subtracted.",
              "- `book` boundary excludes venue validation, idempotency and id allocation;",
              "  `exchange` includes them. Neither includes I/O, persistence, network or strategy.",
              "- The exchange boundary's idempotency table grows by one entry per op (allocation per op).",
              "- Not comparable to the PRD's quoted Stage 0 figures: that starter and its logs were not",
              "  present in this workspace (see IMPLEMENTATION_STATUS.md, assumption A1).", ""]
    (run_dir / "summary.md").write_text("\n".join(lines), encoding="utf-8")
    print(f"\nwrote {run_dir.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
