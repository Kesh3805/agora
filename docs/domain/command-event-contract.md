# AGORA V1 command, event and matching contract

Status: **implemented and tested in M1** (reference engine). Contract version: V1 (event encoding version 1).
Source of truth in code: `core/include/agora/core/{command,event,emitter}.hpp`, `venue/include/agora/venue/exchange.hpp`,
`reference/src/ref_book.cpp`. Tests: `tests/unit/test_reference_matching.cpp` (handwritten traces), `tests/property/`.

AGORA models **one** simple venue: a continuous session with price-time priority. It does not claim
that real venues behave this way; many differ (pro-rata, auctions, hidden orders, self-trade prevention, …).

## 1. Units

| Quantity | Type | Unit | Notes |
|---|---|---|---|
| price | `int64` | ticks | may be negative if the instrument's band allows |
| quantity | `int64` | lots | must be in `[1, max_order_qty]` |
| logical time | `int64` | ns of *simulation* time | never wall-clock; carried, not interpreted, in V1 |
| ids | `uint64` | — | order, execution ids never reused within a run |

Instrument registration proves `|price| × max_order_qty` and `max_resting_orders × max_order_qty` fit in
int64 (ADR-0002), so book arithmetic cannot overflow afterwards.

## 2. Commands

| Type | Meaningful fields |
|---|---|
| `NewOrder` | instrument, source, client_cmd_id, side, order_type, tif, price (0 for Market), qty |
| `Cancel` | instrument, source, client_cmd_id, order_id |
| `Replace` | instrument, source, client_cmd_id, order_id, price (new), qty (new total open quantity) |
| `SetSession` | instrument, source, client_cmd_id, session |

Supported order combinations: Limit+GTC, Limit+IOC, Limit+FOK, Market+IOC. Anything else → `UnsupportedCombination`.

## 3. Processing order (decides which rejection wins)

Every command receives the next **ingress sequence**, including rejected and duplicate ones. Then:

1. **Idempotency** on key `(source, client_cmd_id)`. The rules below are the default **Exact** mode; the opt-in
   **Sequenced** mode replaces this step as described in §3a:
   - key seen, same payload (`same_payload`: type, instrument and type-relevant fields; time ignored) → `DuplicateAck{ref_seq = original ingress}`, no other effect;
   - key seen, different payload → `Rejected(DuplicateConflict)`;
   - table full → `Rejected(DedupCapacityExhausted)`, key **not** recorded;
   - otherwise the key is recorded *whatever the outcome below* (a rejected command's id is consumed).
2. Command type valid → else `InvalidCommandType`.
3. Instrument known → else `UnknownInstrument`.
4. Per type:
   - **NewOrder**: side → order type → TIF validity; session is `Continuous` (`SessionClosed`); combination
     (`UnsupportedCombination`); price in band, or exactly 0 for Market (`InvalidPrice`); qty in range (`InvalidQty`);
     GTC needs a free resting slot (`BookCapacityExhausted`); Market needs opposite liquidity (`NoLiquidity`);
     an order id must be available (`OrderIdExhausted`).
   - **Cancel**: allowed in any session; order exists in *this instrument's* book (`UnknownOrder`); same source (`NotOwner`).
   - **Replace**: session `Continuous`; new price in band; new qty in range; order exists; same source; id available.
   - **SetSession**: valid state different from current (`InvalidSessionState`).

A rejection emits exactly one `OrderRejected` event and mutates nothing except the ingress counter and
the idempotency table (step 1).

## 3a. Sequenced idempotency mode (opt-in; ADR-0009)

Selected with `ExchangeConfig::idempotency = IdempotencyMode::Sequenced`. Per source, let H be the highest
client id recorded so far (initially none). Step 1 becomes:

- no H yet, or `client_cmd_id > H` → **new**: recorded (H := id; payload kept in the source's ring of its last
  `retry_window` recorded commands) whatever the outcome below. Gaps are allowed;
- `client_cmd_id ≤ H` and in the ring → `DuplicateAck{ref_seq}` if same payload, else `Rejected(DuplicateConflict)`;
- `client_cmd_id ≤ H` and not in the ring (too old, or never seen) → `Rejected(StaleClientId)`; nothing recorded;
- source unknown and `max_sources` sources already known → `Rejected(DedupCapacityExhausted)`; nothing recorded.

Guarantee: a `(source, client_cmd_id)` is executed **at most once** in both modes. Difference: in Sequenced
mode a retry older than the window is refused (`StaleClientId`) instead of acknowledged, ids must increase per
source, and there is no lifetime limit on commands. On streams whose ids increase per source, whose retries are
within the window and which hit no capacity limit, both modes emit identical events.

## 4. Matching (NewOrder accepted, and Replace's new order)

- Incoming **buy** consumes asks from the lowest price; incoming **sell** consumes bids from the highest.
- A resting price is acceptable to a buy if `price ≤ limit`, to a sell if `price ≥ limit`.
- Within one price: strict FIFO by the time an order **began resting**.
- Execution price is the **maker's** (resting order's) price.
- Each execution decrements both orders once; a maker that reaches 0 is removed immediately.
- After the sweep: remaining 0 → taker `Filled`; else GTC → `Rested` at its limit; IOC/Market →
  `Canceled(IocResidual | MarketResidual)`.
- **FOK**: before any execution, sum acceptable opposite quantity; if `< qty` →
  `Canceled(FokUnfillable)` with nothing executed. Otherwise it is guaranteed to fill completely.
- **Market**: protection limit = opposite best ± `market_collar_ticks`, bounded by the instrument price
  band (also on int64 overflow). The computed limit is reported in `OrderAccepted.price`.
- After any command, the book is not crossed or locked (best bid < best ask).
- **Self-trade**: not prevented in V1. Orders from the same source match. (Prevention is a later, separately specified feature.)

## 5. Cancel, replace, session

- **Cancel** emits `Canceled(UserRequested)` with the full remaining quantity.
- **Replace** = remove old order, emit `Replaced{old → new id, old_remaining, new qty, new price}`, then submit
  the new id as a brand-new GTC order: **new identity, new time priority**, and it may trade immediately.
  The new quantity is the new total open quantity (it is not reduced by the old order's executions). Replacing
  frees a slot before using one, so it never needs spare capacity. Side cannot change.
- **SetSession(Closed)** emits `SessionChanged` then cancels every resting order in **ascending order id** with
  `Canceled(SessionEnd)`. While closed: new orders and replaces are rejected; cancels are processed (there is nothing to cancel).

## 6. Capacity policy (conservative)

A GTC limit is refused if the book is full **even if it would have fully executed**. This keeps admission a
single O(1) check made before any mutation (atomic: no partial executions followed by a failed rest).
IOC, FOK and Market orders never rest, so they are admitted when the book is full. The idempotency table and
the order-id space are also bounded, with explicit reasons.

## 7. Events

Envelope on every event: `event_seq` (contiguous from 1 per run), `ingress_seq`, logical `time`,
`instrument`, causing `source` and `client_cmd_id`. Unused payload fields are zero.

| Event | Payload |
|---|---|
| `OrderAccepted` | order_id, side, tif, price (limit, or computed market protection), qty |
| `OrderRejected` | reason, order_id = target for Cancel/Replace else 0 |
| `OrderRested` | order_id, side, price, qty (resting) |
| `TradeExecuted` | exec_id, order_id = taker, other_order_id = maker, other_source = maker source, side = taker side, price, qty, qty2 = taker remaining, qty3 = maker remaining |
| `OrderFilled` | order_id, side |
| `OrderCanceled` | order_id, side, price (order limit), qty (canceled), reason |
| `OrderReplaced` | order_id = old, other_order_id = new, side, price (new), qty = old remaining, qty2 = new qty |
| `SessionChanged` | reason = new session state |
| `DuplicateAck` | ref_seq = ingress sequence of the original command |

**No separate `PartiallyFilled` event:** a partial fill is `TradeExecuted` with remaining > 0. One fact, one event.
**No separate `CapacityExhausted` event:** capacity failures are `OrderRejected` with distinct reasons.

### Canonical order of events for one command

```
NewOrder accepted:  Accepted, { Trade, [Filled(maker)] }*, then exactly one of
                    Filled(taker) | Rested | Canceled(residual)
FOK unfillable:     Accepted, Canceled(FokUnfillable)
Replace:            Replaced, { Trade, [Filled(maker)] }*, Filled(new) | Rested(new)
Close:              SessionChanged, Canceled(SessionEnd) per order by ascending id
```

## 8. Conservation identities (checked by `EventAuditor` on every event)

For every order: `accepted = executed + canceled + replaced_out + open_remaining`, where terminal orders have
`open_remaining = 0`. Every trade's maker is the best-priority resting opposite order; trades are at the maker's
price and within the taker's limit; only GTC orders rest; nothing rests or is residual-canceled while still
marketable; an FOK is canceled only if acceptable liquidity was insufficient.

## 9. Durability

`Exchange::process` is in-memory: an event it returns is a *volatile* acknowledgment. `JournaledExchange`
(ADR-0010) holds events back until they are as safe as the chosen mode promises:

| Mode | Events released | Survive a process crash | Survive power loss |
|---|---|---|---|
| Memory | at once | no | no |
| Buffered | after the OS accepted the write | yes | not promised |
| BatchFsync | after the sync covering them succeeded | yes | yes, if OS and device honour the flush |

- A command that was journaled but never acknowledged may still be there after recovery. Retrying it with the same
  client command id gives `DuplicateAck`, not a second execution, within the limits of §3 and §3a.
- If `process` throws (memory exhausted), the exchange may be half changed and must be discarded.
  `JournaledExchange` stops itself then, and after any I/O error; reopening recovers from the journal.
