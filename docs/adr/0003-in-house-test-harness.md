# ADR-0003: Minimal in-house test harness

- Status: accepted
- Date: 2026-12-15
- Milestone: M0

## Context
GoogleTest/Catch2 would normally be fetched at configure time. The core must build offline and the owner must
be able to read every line that decides whether a test passed.

## Decision
`tests/framework/test.hpp` (~90 lines): self-registering `TEST_CASE`, `CHECK`, `REQUIRE`, `CHECK_EQ`, `FAIL`,
filter by substring. Domain helpers live in `tests/support/` (trace harness, random flow generator).

## Alternatives considered
GoogleTest (rich, but a dependency and a learning detour); doctest (single header, could be vendored later).

## Consequences
No parameterized tests, fixtures or XML output; add them only if needed. Lesson learned on day one:
the first `CHECK_EQ` bound its operands by `const auto&`, which dangles for expressions like
`*optional_returning_call()` — undefined behaviour that passed in Debug and failed at `-O3`. It now copies.
