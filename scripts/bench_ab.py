#!/usr/bin/env python3
"""Paired before/after comparison of two agora_bench binaries.

Each pair runs both binaries back to back in random order on the same
configuration, so slow machine drift affects both sides of a pair alike. The
statistic is the per-pair throughput ratio after/before.

Decision rule (fixed here, before any data): with n pairs, a configuration is
a WIN (or LOSS) only if a two-sided sign test on "after faster" gives
p < 0.05; otherwise it is UNRESOLVED. For n = 10 that means >= 9 of 10 pairs.
No multiple-comparison correction is applied; the number of configurations is
reported so a reader can judge.

Usage: python scripts/bench_ab.py --before OLD.exe --after NEW.exe
         --before-rev REV --tag NAME [--pairs 10] [--pin 2]
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import platform
import random
import statistics
import subprocess
import sys
from math import comb
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bench_w0 import ROOT, cpu_name, git_revision, source_tree_hash  # noqa: E402


def sign_test(wins: int, n: int) -> float:
    k = max(wins, n - wins)
    return min(1.0, 2 * sum(comb(n, i) for i in range(k, n + 1)) / 2**n)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--before", required=True)
    ap.add_argument("--after", required=True)
    ap.add_argument("--before-rev", required=True)
    ap.add_argument("--after-rev", help="revision of --after if it is not this checkout (e.g. an A/A control)")
    ap.add_argument("--tag", required=True)
    ap.add_argument("--pairs", type=int, default=10)
    ap.add_argument("--pin", type=int, default=2)
    ap.add_argument("--engines", default="pool_dense")
    ap.add_argument("--workloads", default="w1-10k,w1-100k,w2-100k,w3-10k,w4-10k")
    ap.add_argument("--boundaries", default="book,exchange-seq")
    ap.add_argument("--workload-seed", type=int, default=1001)
    ap.add_argument("--order-seed", type=int, default=20261216)
    args = ap.parse_args()

    exes = {"before": Path(args.before).resolve(), "after": Path(args.after).resolve()}
    configs = [(w, e, b) for w in args.workloads.split(",") for e in args.engines.split(",")
               for b in args.boundaries.split(",")]
    started = dt.datetime.now(dt.timezone.utc)
    run_dir = ROOT / "experiments" / "runs" / (started.strftime("%Y%m%dT%H%M%SZ") + f"-{args.tag}")
    (run_dir / "raw").mkdir(parents=True)
    revision, tree = (args.after_rev, None) if args.after_rev else (git_revision(), source_tree_hash())

    rng = random.Random(args.order_seed)
    ratios: dict[tuple, list] = {c: [] for c in configs}
    speeds: dict[tuple, dict] = {c: {"before": [], "after": []} for c in configs}
    failures, build = [], None
    for pair in range(1, args.pairs + 1):
        order = configs[:]
        rng.shuffle(order)
        for c in order:
            sides = ["before", "after"]
            rng.shuffle(sides)
            got = {}
            for side in sides:
                cmd = [str(exes[side]), "--workload", c[0], "--engine", c[1], "--boundary", c[2], "--mode",
                       "throughput", "--seed", str(args.workload_seed), "--pin", str(args.pin)]
                proc = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
                name = f"{'-'.join(c)}-p{pair}-{side}.json"
                (run_dir / "raw" / name).write_text(proc.stdout, encoding="utf-8")
                rec = json.loads(proc.stdout) if proc.returncode == 0 else None
                if not rec or not rec["valid"]:
                    failures.append(f"{name}: rc={proc.returncode}")
                else:
                    got[side], build = rec, rec["build"]
            if len(got) == 2:
                if got["before"]["checksum"] != got["after"]["checksum"]:
                    failures.append(f"{'/'.join(c)} pair {pair}: binaries disagree on output")
                    continue
                for side in got:
                    speeds[c][side].append(got[side]["ops_per_s"] / 1e6)
                ratios[c].append(got["after"]["ops_per_s"] / got["before"]["ops_per_s"])
        print(f"pair {pair}/{args.pairs} done", flush=True)

    med = statistics.median
    rows = []
    for c in configs:
        r = ratios[c]
        if not r:
            continue
        wins = sum(x > 1 for x in r)
        p = sign_test(wins, len(r))
        verdict = "UNRESOLVED" if p >= 0.05 else ("WIN" if wins * 2 > len(r) else "LOSS")
        rows.append(f"| {c[0]} | {c[1]} | {c[2]} | {med(speeds[c]['before']):.2f} | {med(speeds[c]['after']):.2f} | "
                    f"{med(r):.2f}x [{min(r):.2f}-{max(r):.2f}] | {wins}/{len(r)} | {p:.3f} | {verdict} |")
    sha = {k: hashlib.sha256(v.read_bytes()).hexdigest() for k, v in exes.items()}
    manifest = {"schema_version": 1, "run_id": run_dir.name, "design": "paired, random order within pair",
                "started_utc": started.isoformat(), "finished_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
                "pairs": args.pairs, "order_seed": args.order_seed, "workload_seed": args.workload_seed,
                "pin_cpu": args.pin, "before_revision": args.before_rev, "after_revision": revision,
                "after_source_tree_sha256": tree, "binary_sha256": sha, "build": build, "cpu": cpu_name(),
                "os": platform.platform(), "machine_dedicated": False, "failures": failures}
    (run_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    text = [f"# Paired A/B — {run_dir.name}", "",
            f"before `{args.before_rev}` vs after `{revision}`; {args.pairs} pairs, pinned to CPU {args.pin}; "
            f"{len(configs)} configurations, no multiple-comparison correction; failures: {len(failures)}", "",
            "| workload | engine | boundary | before M ops/s | after M ops/s | paired ratio median [range] | after faster | p | verdict |",
            "|---|---|---|---:|---:|---|---|---:|---|"] + rows + [""] + [f"- FAILURE {f}" for f in failures]
    (run_dir / "summary.md").write_text("\n".join(text) + "\n", encoding="utf-8")
    print("\n".join(text))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
