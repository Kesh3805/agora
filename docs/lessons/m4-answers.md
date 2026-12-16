# Lesson 4 (M4): model answers

Attempt the exercises and questions in `OWNER_GUIDE.md` §4.7–4.8 first. Answers marked **(verified)** were checked by
running code; all others are derivations you should be able to reproduce.

## Exercises

### 1. Be the handler **(verified)** with `agora_feed_trace`

| Arrivals | Final state | Applied up to | What is missing |
|---|---|---:|---|
| a) `1 2 3 4 E` | Gapped | 5 of 9 | 6 to 9. `E` says the next number would be 10 |
| b) `1 2 3 4 5` | Live | 6 of 6 | 7 to 9, and the receiver **cannot know** |
| c) `6 1 2 3 4 5` | Gapped | 6 of 9 | 7 to 9: packet 6 came first and was not kept |
| d) `1 2 3s 4 3 4` | Live | 5 of 5 | nothing. The cut packet is dropped, packet 4 reveals the gap, then both come again |
| e) `1 2 3 4k 5 4` | Invalid | 3 of 6 | trust. The good copy of packet 4 no longer helps |
| f) `1 2 4k 3 4` | Live | 5 of 5 | nothing |
| g) `1q 2 3 4 5 6 E` | Invalid | 3 of 9 | trust: message 4 executes 5 of an order that shows only 4 |

b) Only the next packet, a heartbeat or the end of the session would reveal the loss. Until then `Live` is the honest
answer to "is anything *known* to be missing?".

e) and f): in f) the damaged packet arrives during a gap. The handler reads only its header (which message numbers
exist) and drops it, so the damage is never decoded. In e) it is next in line, is decoded, and makes the channel invalid.

g) shows something uncomfortable. The damage was in message 1, and it was noticed three messages later. The book shown
"up to 3" is already wrong. A contradiction proves that *something* was wrong, not where.

### 2. Read the bytes

```
4c 45 53 53 4f 4e 2d 34 20 20   session "LESSON-4  "
00 00 00 00 00 00 00 01         sequence number 1          big-endian
00 01                           one message                big-endian
00 26                           38 bytes follow            big-endian
01                              kind 1: Add
01 00 00 00                     instrument 1               little-endian
00 00 00 00 00 00 00 00         time 0                     little-endian
01 00 00 00 00 00 00 00         order 1                    little-endian
02                              side 2: Sell
65 00 00 00 00 00 00 00         price 101                  little-endian
05 00 00 00 00 00 00 00         quantity 5                 little-endian
```

The packet layer (MoldUDP64) is big-endian because its document says so. The message inside is our own format, which is
little-endian. ITCH messages would be big-endian as well. Check: 20 + 2 + 38 = 60 bytes, as printed.

Packet `E`: `4c 45 53 53 4f 4e 2d 34 20 20`, then `00 00 00 00 00 00 00 0a` (the next number, 10), then `ff ff`.

### 3. Two copies of one feed **(verified)**

The handler needs no change for this: it skips what it already has.
- Invisible: `1 1 2 2 3 4 4 5 5 6 6 E E`. Route A lost packet 3, but B's copy arrives before A's packet 4. There are no
  gaps, and 8 messages are skipped as repeats.
- Gapped for a while: `1 2 1 4 2 5 3 6 4 5 6 E`, with B two packets behind. A's packet 4 opens the gap. B delivers 3, then
  4, 5 and 6 again, and the state is `Live` only at B's packet 6.

The wait lasts so long because A's packets 4, 5 and 6 were thrown away. Keeping packets that arrive after a gap would
make it `Live` as soon as B's packet 3 arrives. The price is a buffer that must be bounded, and a rule for when it is full.

If the routes lost packets independently at 1% each, both copies would be lost about once in 10,000. Real losses are often
not independent: the same burst can overflow your own network card for both routes.

### 4. Deleting the gap check **(verified)**

- `1 2 4 3 4`: after packet 3 it says `Live`, "applied up to 3 of 5 known". That is a lie: messages 4 and 5 are known to
  exist. The next packet happens to repair it.
- `1 2 3 4 E`: still `Gapped`. The other check, `p.first_seq > next_`, notices because `E` carries number 10. The deleted
  line matters only when a packet that *is* in order arrives while later messages are known.
- Three test cases fail: "a lost packet stops the books…", "a channel that loses, repeats and reorders…" and "damaged and
  random packets…". CI has this bug as mutant `handler-live-with-known-loss`.

The difference between the two cases is the point: the bug hides in exactly the situation where a gap is half repaired.

### 5. A cheap alarm

During continuous trading a matching engine never leaves the best bid at or above the best ask, because those orders
would have traded. So: if the session is continuous and bid ≥ ask, raise the alarm.
- **When:** not in auctions or halts, where crossed orders can legitimately rest. In our feed it could run after every
  message, because `publish` sends deletions and executions before the new order. Another venue may promise that only for
  complete commands, so there you would have to know where a command ends.
- **Misses:** almost everything that does not touch the best price, such as `3q` in §4.4, where a bid had 2 instead of 3.
- **Alarm, not repair:** it shows that the book is wrong, not which order is. Any repair would be a guess presented as data. The
  honest reaction is the one we have: stop believing, and get the data again.

Here it fires at packet 6, one packet after the damage **(the crossed book is verified; the check is not implemented)**.

### 6. Plan the next speedup

1 / 4.95 M/s ≈ 202 ns, so about 167 ns are not decoding.
- Decoding free: 1 / 167 ns ≈ **6.0 M/s**.
- The rest twice as fast: 35 + 83.5 = 118.5 ns ≈ **8.4 M/s**.

Work on the books. This is Amdahl's law: removing a part completely gains no more than its share. The calculation
assumes that the two parts simply add up. With prefetching they overlap a little, so treat it as a guide, not a promise.

## Oral defense questions

1. Every message up to `last_seq()` was applied, and no later one is known to exist. It does not promise that nothing was
   lost just now, that the bytes were undamaged, or that the sender was right.
2. The missing message may concern any instrument, and its content is unknown by definition. Going on would mix right and
   possibly wrong books with no way to tell them apart.
3. So that loss at the very end shows. "My next is 10" tells a receiver at 6 that 7 to 9 exist. A last-sent number would work
   as well, but not before the first message, when there is none.
4. It may have changed the book in a way you cannot see. Skipping is right only if the document says the type does not
   affect the book: our "recognized" group. "I have never heard of it" is not such a reason.
5. Who traded, whether two orders belong together, orders that never rested or were rejected, and the size of hidden
   interest. They see that 5 and then 2 were executed, not that one buyer wanted 7.
6. The hidden trade changes volume and no book. The execution marked not printable changes the book and must be left out
   of the volume, or it is counted twice.
7. Matching is the venue's decision, under its own rules, and the results arrive as messages. A receiver that matched on its own would
   apply each trade twice, or invent one. A crossed book is a finding to report, not something to fix.
8. It can be noticed if the result is impossible: an unknown kind, a zero quantity, or later a contradiction with the
   book. It is never noticed if the result is possible and nothing later contradicts it, like `3q`.
9. Two programs with no shared matching or book code reached the same state. It still misses what they share: both
   use `publish`, the same event types and the same author's understanding of the rules. It also says nothing about messages the
   venue never produces (`Reduce`, `Trade`), which are tested by hand only.
10. A search stops at the first empty slot. If a key was pushed past the deleted one when it was inserted, it can no
    longer be found: the order seems unknown and the channel becomes invalid. Move later entries back, or leave a "deleted" marker, which
    makes searches longer over time.
11. Probable, not measured: with about 890 levels, the levels and price blocks stay in cache, so only orders and index
    slots are worth fetching early. With 50,000 levels every step of the chain can miss, so overlapping the waits pays.
    Test it with hardware counters for cache misses, or by prefetching one structure at a time and measuring each. Below
    16,384 orders the handler does not prefetch at all.
12. "Supports": a documented subset, and some types are only recognized. "Nasdaq": no real Nasdaq data was read, only invented
    messages in the documented layout. "At 12 million": the best of five workloads (11.8), with about 10,000 resting orders; the hardest
    one reaches 4.82. And: one thread, one instrument, from memory, without a network, on one rented machine.
