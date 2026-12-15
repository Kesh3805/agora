# ADR-0006: Portable, versioned PRNG; no std distributions

- Status: accepted
- Date: 2026-12-15
- Milestone: M0

## Context
Determinism claims (property tests, workloads, future simulations) need the same random sequence on every
platform. `std::uniform_int_distribution` etc. are implementation-defined: same seed, different values on
libstdc++, libc++ and MSVC.

## Decision
`agora::Rng` = xoshiro256** seeded by SplitMix64, with unbiased bounded integers via rejection sampling
(`below`, `between`, `chance`). `Rng::kAlgorithmVersion` must be bumped if any output changes. SplitMix64 is
checked against its published reference outputs for seed 1234567.

## Rule discovered while implementing
C++ does not specify the order in which **function arguments** are evaluated. `f(rng.next(), rng.next())` may
consume the stream differently on GCC and Clang. Every random draw in generators is a separate statement.

## Consequences
A pinned golden hash (seed 2026 × 5000 commands, `0x084ce0dac06cbdf9`) is identical in Debug and Release on
this machine; whether it matches on Linux/macOS/Clang is **untested**.
