# ADR-0007: Stage 0 starter absent; W0 reconstructed as a control

- Status: accepted
- Date: 2026-12-15
- Milestone: M0

## Context
The PRD asks to preserve the Stage 0 starter and its logs (26.04–31.13 M submissions/s, sampled p99 50 ns,
shared x86-64 Linux). The workspace `C:\Users\user\Desktop\Agora` was **empty** when work began; no starter
code or logs were found in the workspace or the PRD's download folder.

## Decision
- Do not reproduce, quote as ours, or approximate the Stage 0 numbers.
- Implement W0 (alternating crossing pairs at one price) fresh against the reference engine as an educational
  control with two declared boundaries (`book`, `exchange`), allocation counting, clock-resolution measurement
  and post-run validation (`benchmarks/w0_crossing_pairs.cpp`, `scripts/bench_w0.py`).
- If the owner locates the starter, add it unmodified under `baseline/stage0/` with its logs and reproduce it
  on recorded hardware.

## Consequences
"Reproduce the starter" (PRD M0 gate, W0 target row) is **not met** and is listed as open.
