# ADR-0001: Build system, language level and repository layout

- Status: accepted
- Date: 2026-12-15
- Milestone: M0

## Context
The PRD requires a portable C++20 core building on macOS ARM64 and x86-64 Linux with GCC/Clang, plus
Debug, Release and sanitizer configurations. The available development machine is **Windows 11 x86-64 with
MinGW-w64 GCC 16.2 (WinLibs UCRT), CMake 4.4, Ninja 1.13**. No Clang, no MSVC.

## Decision
- CMake ≥ 3.23 with `CMakePresets.json` (presets: `debug`, `release`, `asan`), Ninja generator.
- C++20, no compiler extensions (`CMAKE_CXX_EXTENSIONS OFF`).
- Warnings: `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Wold-style-cast ...`,
  with `-Werror` in all presets. Debug adds `_GLIBCXX_ASSERTIONS`.
- One library per PRD module (`agora_core`, `agora_reference`, header-only `agora_venue`), added as each
  milestone produces real code. Empty PRD directories (`book/`, `feed/`, …) exist as placeholders only.
- The core has **zero third-party dependencies**.

## Alternatives considered
- Bazel/Meson: less familiar to most C++ reviewers; CMake is the PRD's stated choice.
- `-Wnull-dereference`: initially enabled, then **removed** — GCC 16 at `-O3` reports false positives inside
  libstdc++'s own `stl_tree.h` (observed 2026-12-15 in Release). Re-evaluate with Clang.

## Consequences
- The `asan` preset is disabled on Windows by a preset condition, and `AGORA_SANITIZE=ON` fails configuration
  on Windows with an explicit message, because MinGW GCC ships no ASan/UBSan runtime. **Sanitizer coverage is
  therefore currently unverified** (see IMPLEMENTATION_STATUS.md). A real dangling-reference UB in the test
  framework was found only because Debug and Release disagreed — exactly what ASan would have flagged directly.
- macOS ARM64 and Linux builds are **not yet verified**; the code avoids platform APIs, but this is a claim
  to test, not a fact.

## Evidence / how to revisit
`cmake --preset debug && cmake --build --preset debug && ctest --preset debug` (and `release`). Run the
`asan` preset on Linux/macOS as soon as a machine is available; record results in IMPLEMENTATION_STATUS.md.
