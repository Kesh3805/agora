# What reading the feed costs

*These are the first books. They have been replaced since; for current speeds see [perf4](perf4-feed-books.md).*

Commit `dcf3e7a`. `scripts/bench_feed.py --replicates 10 --pin 2`. Rented virtual machine: 4 vCPU, Debian 13, GCC 14.2,
shared with unknown neighbours. One thread, one instrument, packets already in memory. 10 processes per workload in
shuffled order; all 450 measurements valid. "Valid" means the decoded events are the published ones and, where books
are built, the final books equal the exchange's.

Million messages per second, median [min-max]. Higher is better.

| Workload | Decode, AGORA-MD | Decode, ITCH | Apply only | **Full, AGORA-MD** | **Full, ITCH** |
|---|---|---|---|---|---|
| w1-10k | 28.8 [28.6-28.8] | 21.3 [21.1-21.4] | 9.37 [8.94-9.52] | **7.33** [7.15-7.40] | **6.70** [6.41-6.78] |
| w3-10k | 28.8 [28.4-28.9] | 21.3 [21.1-21.5] | 9.40 [9.01-9.59] | **7.33** [7.02-7.44] | **6.66** [6.19-6.80] |
| w4-10k | 28.7 [28.6-28.7] | 21.3 [20.9-21.5] | 10.66 [10.38-10.75] | **8.05** [7.93-8.10] | **7.26** [6.97-7.41] |
| w1-100k | 28.8 [28.6-28.9] | 21.4 [20.3-21.5] | 4.27 [3.03-5.65] | **3.05** [2.50-4.28] | **3.06** [2.46-3.78] |
| w2-100k | 28.8 [28.7-28.9] | 21.2 [18.2-21.4] | 1.00 [0.84-1.18] | **0.86** [0.75-1.02] | **0.93** [0.73-0.99] |

- **Decode** checks packets and decodes every message; no books. It includes a small checksum over each event.
- **Apply only** puts already decoded events into the books (PRD "normalized apply").
- **Full** is the real handler: packets, decoding, sequence checks and books (PRD "raw decode+apply").
- Only checking packets and walking their messages runs at about 220 M/s.

## Against the PRD target (5 M/s, stretch 20 M/s, for full)

| Resting orders | Target 5 M/s | Stretch 20 M/s |
|---|---|---|
| about 10,000 (w1-10k, w3-10k, w4-10k) | **met**, both formats, in all 10 processes each | missed |
| about 100,000 (w1-100k, w2-100k) | **missed**, both formats, in all 10 processes each | missed |

The PRD asks for a "specified supported feed mix" and does not fix a book size. The target is therefore met for the
small books only, not in general. The messages are synthetic; no real Nasdaq data was read.

## Time per packet (full), microseconds

Median over processes of each percentile; max is the worst of all processes. A packet holds 36 to 43 messages.

| Workload | Format | p50 | p99 | p99.9 | Max |
|---|---|---|---|---|---|
| w1-10k | AGORA-MD | 5.2 | 6.4 | 15.8 | 115 |
| w1-10k | ITCH | 6.4 | 8.1 | 17.1 | 238 |
| w3-10k | AGORA-MD | 5.2 | 6.3 | 14.4 | 77 |
| w3-10k | ITCH | 6.4 | 8.8 | 16.2 | 422 |
| w4-10k | AGORA-MD | 4.4 | 5.8 | 13.4 | 120 |
| w4-10k | ITCH | 5.5 | 7.0 | 15.7 | 1,467 |
| w1-100k | AGORA-MD | 12.8 | 20.2 | 29.0 | 141 |
| w1-100k | ITCH | 15.2 | 23.7 | 32.6 | 186 |
| w2-100k | AGORA-MD | 44.2 | 61.5 | 74.1 | 301 |
| w2-100k | ITCH | 50.7 | 69.2 | 82.4 | 269 |

This is processing time with packets waiting in memory, not network latency. ITCH packets hold 11 to 13% more messages,
because its messages are shorter here, so compare the two formats per message, not per packet.

## What it says

- **The books are the bottleneck, not the decoding.** On w1-10k decoding AGORA-MD takes about 35 ns per message and
  applying it about 107 ns. On w2-100k applying takes about 1,000 ns.
- Decoding does not depend on the book: its median is nearly the same on every workload. ITCH costs about 12 ns more per
  message than AGORA-MD. On the 100k books that difference disappears in the noise.
- The books here are `std::map`, `std::list` and `std::unordered_map`, and allocate 1.2 to 1.7 times per message;
  decoding never allocates. They were written to be simple and to share no code with the engines. That allocation and
  cache misses explain the slow 100k books was a guess. A later profile refuted half of it: allocation was the smallest part ([perf4](perf4-feed-books.md)).
- The 100k results vary a lot between processes (up to 1.7 times from lowest to highest for full), on a machine whose
  neighbours are unknown. Small differences there mean nothing.
- Nothing was tuned for this run or after it. A faster book would need the same checks against the exchange.

Raw files: `experiments/runs/20261216T092221Z-feed/`.
