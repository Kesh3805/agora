# ADR-0012: Flat books for the feed

- Status: accepted
- Date: 2026-12-16
- Milestone: M4

## Context
The reconstructor used `std::map` (price levels), `std::list` (queues) and `std::unordered_map` (order index). It misses
the 5 M messages/s hypothesis with about 100,000 resting orders ([m4-feed](../measurement/m4-feed.md)). A sampling
profile of `apply` on the same machine (`experiments/runs/20261216-feed-profile/`):

| Workload | Price levels | Order index | malloc/free | Rest |
|---|---|---|---|---|
| w1-10k (175 levels a side) | 35% | 36% | 18% | 11% |
| w1-100k (about 890 a side) | 42% | 38% | 9% | 11% |
| w2-100k (about 50,000 a side) | 55% | 23% | 17% | 4% |

So allocation, the cause suspected first, is the smallest of the three. Pooling alone would not be enough.

## Decision
1. **Orders and levels live in two arrays** with free lists. Links are 32-bit indices. An order knows its level, so an
   execution or a deletion searches for a price only when the level becomes empty.
2. **`OrderIndex`:** open addressing, linear probing, at most half full, deletion by shifting back. A slot is 8 bytes: 32
   bits of the hash and the order's index. The full id is compared in the order itself, which is needed next anyway.
3. **`PriceLadder`:** one side's prices in sorted blocks of at most 128, with a sorted directory of blocks. Keys are
   turned so that the best price is always last, where most changes are and little has to be moved.
4. **The prices stay sorted at all times.** A hash of prices, sorted only when asked, would be faster here, but a book
   that cannot say its best price is not a useful book. That would be winning the benchmark by removing a feature.
5. **Still no code shared with the engines**, although `core` has a hash map they use: agreement between the two is the
   evidence, and a shared bug would not show.
6. **The old books stay as the test reference** (`tests/support/simple_books.hpp`). They are too simple to be
   wrong in the same way. Interface, checks and their order do not change.
7. **The handler decodes up to 16 messages ahead** within a packet. From 16,384 orders on it asks the processor to load what
   they will need. (Added after decisions 1-6 were measured.) Messages are still applied and judged one at a time, in
   order. A decoder may have read past a message that the books refuse; the channel is invalid then anyway.

## Predictions, written before any measurement
`apply` at least 2x faster on every workload, at least 3x on w2-100k. Full feed above 5 M/s on w1-100k. On w2-100k
it is uncertain whether 5 M/s is reached. The 20 M/s stretch stays out of reach: decoding alone takes 35 to 47 ns of
the 50 ns it allows.

Rule: a difference counts if all 10 pairs agree and the median ratio is outside 0.9 to 1.1.

## Alternatives considered
- *Pools only, keep the maps:* addresses the smallest share.
- *An array over the whole price band, as in the dense engine book:* fastest, but a feed does not announce a band, and
  one stray price would need unbounded memory.
- *Hashed prices, sorted on demand:* see 4.

## Consequences (including what this makes harder)
- More code, and bugs that corrupt memory instead of throwing. Hence the reference, sanitizers and more mutants.
- Memory is kept for reuse and never returned. Growing an array or the index still stops for a copy now and then.
- Blocks are removed when empty, but never merged, so a book that thins out evenly keeps half-empty blocks.
- The multiplicative hash suits ids that mostly increase. Someone who chooses the ids can make it slow, not wrong.
- At most 2^31 - 1 orders can rest at once; a higher limit is lowered to that.

## Evidence / how to revisit
`tests/feed/test_books.cpp`; results, including what failed, in [perf4](../measurement/perf4-feed-books.md).
Revisit 7 if it costs more than it gives on a workload that matters.
