# ADR-0011: Market data feed and reconstruction

- Status: accepted for the synthetic feed; the ITCH decoder waits for its specification
- Date: 2026-12-16
- Milestone: M4

## Context
PRD FR-FEED asks for a synthetic feed, a documented ITCH 5.0 subset, and a reconstructor that applies observations
without matching and refuses to claim more than it knows. The ITCH layouts must come from the pinned official document,
never from memory. That document could not be fetched on 2026-12-16: the Nasdaq site presents a certificate this
computer does not trust, and we do not bypass that.

## Decision
1. **Four separate layers:** framing (packets), decoder (bytes to `MdEvent`), reconstructor (`MdEvent` to book), and a
   handler that tracks sequence numbers and ties them together. ITCH replaces only the decoder.
2. **Framing is MoldUDP64 version 1.00** (document dated 2009-07-07), read from FINRA's copy,
   SHA-256 `6f8f0fe646e4e04543b7f6d3a4df25d0833b6ca838a9b628a0d377967e8c3eea`. Where that document is silent we are
   strict: trailing bytes, a heartbeat with content, and a sequence number that would overflow are malformed.
   Retransmission requests are not implemented: there is no network code in AGORA.
3. **The synthetic messages are our own format, AGORA-MD version 1.** It is not ITCH and is never described as such.
4. **The feed shows only what a public feed could show.** No participant ids, rejections, or orders that never rested.
   An execution names the resting order only.
5. **The reconstructor shares no code with the matching engines** and never matches. It only does what messages say.
6. **A gap stops everything after it.** Nothing past a missing message is applied, because any order may be affected. The
   book stays correct *as of* the last applied message, and is marked not current.
7. **An impossible or unknown message invalidates the whole channel,** not one instrument: it proves that either the
   stream or our understanding of it is wrong, and we cannot tell how far that reaches.
8. **The only ways forward** are the missing messages themselves, or a restart from a snapshot that states the sequence
   number it covers. Applied ranges are recorded as coverage, so later analysis can exclude the holes.

## Alternatives considered
- *Buffer packets that arrive after a gap:* fewer retransmissions, but needs a bounded buffer and its own failure rules.
  Add it if a measured workload needs it.
- *Invalidate only one instrument on a bad message:* keeps more data, on the unproven assumption that others are fine.
- *Publish through ITCH from the start:* would mix two unknowns, our semantics and an unread format.

## Consequences (including what this makes harder)
- Public data loses information: the receiver cannot learn who traded or that an order was rejected.
- A replace that trades is published as delete, executions, add. One that only rests is published as a replace.
- A book is comparable with the exchange only after all messages of one command. Between them it may be halfway.
- Two different messages with the same sequence number cannot be detected; the first one wins.
- MoldUDP64 has no checksum. A flipped bit that still makes a possible message is applied.

## Evidence / how to revisit
`tests/feed/`. Revisit 1 and 7 when the ITCH document is available.
