# ADR-0005: V1 matching-semantics decisions

- Status: accepted
- Date: 2026-12-15
- Milestone: M1

Full contract: `docs/domain/command-event-contract.md`. Decisions the PRD left open:

| Question | Decision | Why |
|---|---|---|
| Does replace keep the order id? | **No.** New venue id, new priority; `OrderReplaced` links old → new. | An id never changes meaning; priority loss is visible in identity. |
| Replace quantity meaning | New **total open** quantity | Simplest to state; conservation: old = executed + replaced-out. |
| Separate `PartiallyFilled` event? | **No**; `TradeExecuted` carries both remainders | One fact, one event; avoids two events that could disagree. |
| Separate `CapacityExhausted` event? | **No**; `OrderRejected` with `BookCapacityExhausted` / `DedupCapacityExhausted` / `OrderIdExhausted` | Uniform rejection handling. |
| Capacity admission | Reject GTC when full, even if it would fully fill | O(1), checked before any mutation → atomic. Cost: some fillable orders refused. |
| Market orders | IOC only, collar = opposite best ± N ticks, bounded by band; empty opposite → reject `NoLiquidity` | Explicitly bounded sweep (PRD); no unbounded price walk. |
| Idempotency scope | `(source, client_cmd_id)` for the whole run; every outcome consumes the key; bounded table | Retries return the original outcome by reference; a rejected id cannot later mean something else. |
| Session close | Expire all resting orders, ascending id | Deterministic, engine-independent order. |
| Cancels while closed | Allowed (risk-reducing) | There is nothing resting after close, so they report `UnknownOrder`. |
| Self-trade prevention | Not implemented; same-source orders match | PRD makes STP optional; documented and tested. |
| Validation order | As listed in the contract §3 | Makes the winning reject reason part of the contract. |

Revisit when: adding STP (must reject FOK+STP until specified), adding auctions, or multi-venue simulation.
