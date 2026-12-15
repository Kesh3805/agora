# ADR-0004: Venue layer shared, order book pluggable; identities allocated by the venue

- Status: accepted
- Date: 2026-12-15
- Milestone: M1

## Context
M2 introduces several optimized books that must be compared against the reference oracle event-for-event. If
each engine allocated its own ids or validated differently, harmless differences would hide real ones.

## Decision
- `Exchange<Book>` (venue) owns: ingress sequencing, idempotency, session state, field validation, ownership
  checks, order/exec id allocation (through `EventEmitter`), and the market-order collar.
- A `Book` satisfying the `OrderBook` concept (`venue/include/agora/venue/order_book.hpp`) owns only matching,
  resting, cancel/replace mechanics, expiry and the canonical snapshot.
- `RefBook` uses only standard containers and shares **no matching code** with future optimized books.
- The book is a template parameter (static dispatch), not a virtual interface, so benchmarks measure the book
  and not an indirect call.

## Alternatives considered
- A fully independent reference *exchange* (duplicated validation): catches validation bugs by comparison, but
  doubles code where differences are not the subject of M2. Validation is instead pinned by handwritten traces.
- Virtual `IBook`: simpler to select at run time; deferred until the CLI needs run-time selection (M7), when a
  thin type-erased wrapper can sit *outside* the timed loop.

## Consequences
A bug in shared venue code is invisible to reference-vs-optimized comparison; it must be caught by handwritten
traces and the independent `EventAuditor`. This is a known, accepted blind spot.
