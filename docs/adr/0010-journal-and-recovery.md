# ADR-0010: Journal, durability and recovery

- Status: accepted
- Date: 2026-12-15
- Milestone: M3

## Context
PRD FR-REP asks for an append-only journal, configurable durability, snapshot plus tail replay, and recovery that
tells a crash from corruption. The full design, with byte layouts and the crash table, is
`docs/design/m3-journal-replay-draft.md`. This ADR records what was decided; the owner approved all seven
recommendations in section 8 of that document on 2026-12-15.

## Decision
1. **Commands and their events are journaled together,** one transaction per command. Commands alone rebuild state;
   events let replay detect an engine whose behaviour changed. Costs about 3 times the bytes of commands alone.
2. **Damage that cannot be proven harmless fails closed.** Only a tail shaped like an interrupted append is cut, and
   it is saved and reported first. Discarding other unproven damage needs an explicit override. Damage in the range
   proven durable has no override.
3. **A journal is a directory** of chunk files, so rotation and retention act on whole files.
4. **Instruments are fixed before the first command.** Registration has no sequence number, so a late one could not be
   replayed.
5. **No default durability mode.** Batches of 256 commands or 1 MiB are provisional until measured.
6. **Nothing is deleted automatically.**
7. **Evidence:** process crashes and simulated power loss. Real power loss is not tested and not claimed.

Events are released only after the sync that covers them (batch-fsync mode). Any I/O failure, or an exception from the
engine, stops the writer for good; a failed sync is never retried.

Snapshots follow the design with three simplifications, made while implementing:
- The manifest holds the four counters and a row total, not a journal position or a state hash. The tail is found by
  command number, and every record already has a checksum.
- A snapshot is accepted only if re-encoding what was read gives the same bytes.
- Recovery replays the whole journal by default. Starting from a snapshot is opt-in, because commands it covers are
  then not checked against the engine. All chunks must still be present: removing old ones is not supported yet.

## Alternatives considered
- *Commands only:* smaller, but a changed engine replays to a different answer without anything noticing.
- *Discard everything after the first bad record:* simplest, and silently loses acknowledged commands.
- *One growing file:* matches the PRD example path literally, but retention would mean rewriting history.

## Consequences (including what this makes harder)
- The last batch before a crash can never be proven durable from the file alone, because a mark cannot cover its own
  batch. A caller that knows the last acknowledged command passes it to recovery, which then fails closed if it is missing.
- Some genuine power-loss shapes (a full-length record with unwritten pages) need an operator decision.
- Any change in emitted events, an added reject reason included, now needs a `contract_version` bump.
- The project now contains platform-specific code (file sync and rename), confined to one source file per platform.
  ADR-0001 said the core avoids platform APIs; that still holds for `core/`, `venue/`, `book/` and `reference/`.

## Evidence / how to revisit
Tests in `tests/replay/`. The durability benchmark
(`docs/measurement/m3-durability.md`) gave no reason to change the batch size. Revisit decision 1 if journal bandwidth
becomes the limit.
