#!/usr/bin/env python3
"""Run agora_feed_bench: each replicate runs every workload once, in its own
process, in a shuffled order. Writes experiments/runs/<id>/{manifest.json,raw.jsonl,summary.md}.

  python3 scripts/bench_feed.py [--replicates 10] [--pin 2] --machine "what it runs on"

With --before OLD_BINARY --before-rev REV both binaries run back to back in
random order, so that a drifting machine affects both alike. The summary then
adds the ratio after/before within each pair.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import platform
import random
import shutil
import statistics
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_w0 import ROOT, cpu_name, git_revision, source_tree_hash  # noqa: E402

STAGES = [("frame", "agora-md"), ("decode", "agora-md"), ("full", "agora-md"), ("frame", "itch"), ("decode", "itch"),
          ("full", "itch"), ("apply", "none")]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build/release")
    ap.add_argument("--replicates", type=int, default=10)
    ap.add_argument("--workloads", default="w1-10k,w1-100k,w2-100k,w3-10k,w4-10k")
    ap.add_argument("--order-seed", type=int, default=20261216)
    ap.add_argument("--pin", type=int, help="CPU, with taskset (Linux)")
    ap.add_argument("--machine", required=True)
    ap.add_argument("--before", help="an agora_feed_bench built from the version to compare with")
    ap.add_argument("--before-rev")
    a = ap.parse_args()
    exe = ROOT / a.build / "benchmarks" / ("agora_feed_bench.exe" if sys.platform == "win32" else "agora_feed_bench")
    if bool(a.before) != bool(a.before_rev):
        ap.error("--before and --before-rev go together")
    exes = {"after": exe, **({"before": Path(a.before).resolve()} if a.before else {})}
    pin = []
    if a.pin is not None:
        if not shutil.which("taskset"):
            sys.exit("taskset not found: cannot pin")
        pin = ["taskset", "-c", str(a.pin)]

    start = dt.datetime.now(dt.timezone.utc)
    out = ROOT / "experiments" / "runs" / (start.strftime("%Y%m%dT%H%M%SZ") + "-feed")
    out.mkdir(parents=True)
    workloads, rng, rows, failed = a.workloads.split(","), random.Random(a.order_seed), [], []
    revision, tree = git_revision(), source_tree_hash()
    for rep in range(1, a.replicates + 1):
        for w in rng.sample(workloads, len(workloads)):
            stage_order = str(rng.randrange(1 << 31))  # the same for both sides of a pair
            for side in rng.sample(list(exes), len(exes)):
                r = subprocess.run([*pin, str(exes[side]), "--workload", w, "--order-seed", stage_order],
                                   capture_output=True, text=True)
                got = [dict(json.loads(line), replicate=rep, side=side) for line in r.stdout.splitlines()]
                rows += got
                ok = not r.returncode and len(got) == 9 and all(g["valid"] for g in got)
                if not ok:
                    failed.append(f"{w} replicate {rep} {side}: exit {r.returncode} {r.stderr.strip()[:200]}")
                print(f"{rep}/{a.replicates} {w} {side}: {'ok' if ok else 'FAILED'}", flush=True)
    (out / "raw.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows), encoding="utf-8", newline="\n")
    manifest = {
        "run_id": out.name, "started_utc": start.isoformat(), "finished_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "git_revision": revision, "source_tree_sha256": tree, "machine": a.machine, "cpu": cpu_name(),
        "os": platform.platform(), "pinning": " ".join(pin) or "none", "replicates": a.replicates,
        "order_seed": a.order_seed, "workload_seed": 1001, "build": rows[0]["build"] if rows else None, "failures": failed,
        "before_revision": a.before_rev, "binary_sha256": {k: hashlib.sha256(v.read_bytes()).hexdigest() for k, v in exes.items()},
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")

    def pick(w: str, stage: str, fmt: str, side: str = "after") -> list[dict]:
        return [r for r in rows if (r["workload"], r["stage"], r["format"], r["side"]) == (w, stage, fmt, side) and r["valid"]]

    md = [f"# Feed benchmark {out.name}", "", f"{a.machine}. {manifest['os']}. {manifest['build']}. Git `{revision}`.", "",
          f"Million messages per second, median [min-max] of {a.replicates} processes. Failures: {len(failed)}.", "",
          "| Workload | " + " | ".join(f"{s} {f}" for s, f in STAGES) + " |", "|---|" + "---|" * len(STAGES)]
    for w in workloads:
        cells = []
        for s, f in STAGES:
            v = [r["messages_per_s"] / 1e6 for r in pick(w, s, f)]
            cells.append(f"{statistics.median(v):.2f} [{min(v):.2f}-{max(v):.2f}]" if v else "-")
        md.append(f"| {w} | " + " | ".join(cells) + " |")
    md += ["", "Per packet, full, microseconds: median over processes of each percentile; max is the worst of all.", "",
           "| Workload | Format | Messages/packet | p50 | p99 | p99.9 | max | Allocations/message |", "|---|---|---|---|---|---|---|---|"]
    for w in workloads:
        for f in ("agora-md", "itch"):
            if p := pick(w, "packet", f):
                q = {k: statistics.median(r["packet_ns"][k] for r in p) / 1e3 for k in ("p50", "p99", "p999")}
                md.append(f"| {w} | {f} | {p[0]['messages'] / p[0]['packets']:.1f} | {q['p50']:.1f} | {q['p99']:.1f} | "
                          f"{q['p999']:.1f} | {max(r['packet_ns']['max'] for r in p) / 1e3:.0f} | {p[0]['allocs_per_message']:.2f} |")
    if a.before:
        md += ["", f"Against `{a.before_rev}`: messages/s after/before within each pair, median [min-max], pairs in which after was faster.", "",
               "| Workload | Stage | Before, M/s | After, M/s | Ratio | Faster |", "|---|---|---|---|---|---|"]
        for w in workloads:
            for s, f in STAGES:
                old, new = ({r["replicate"]: r["messages_per_s"] for r in pick(w, s, f, side)} for side in ("before", "after"))
                q = [new[i] / old[i] for i in sorted(old.keys() & new.keys())]
                if q:
                    md.append(f"| {w} | {s} {f} | {statistics.median(old.values()) / 1e6:.2f} | {statistics.median(new.values()) / 1e6:.2f} | "
                              f"{statistics.median(q):.2f} [{min(q):.2f}-{max(q):.2f}] | {sum(x > 1 for x in q)}/{len(q)} |")
    (out / "summary.md").write_text("\n".join(md) + "\n", encoding="utf-8", newline="\n")
    print("\n".join(md))
    print("\n".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
