# Perf step 4: faster books for the feed

**Result: updating the books is 2.4 to 3.2 times faster, and the full feed 1.6 to 2.9 times. With prefetching, the 5 M
messages/s target is now met on four of five workloads. On w2-100k it is still missed, narrowly: 4.95 and 4.82 M/s.**

Same machine and method as [m4-feed](m4-feed.md): rented virtual machine (4 vCPU, GCC 14.2), one thread, one instrument,
messages in memory. Old and new binary run back to back in random order, 10 pairs, pinned to one CPU. All 2,700
measurements in three runs are valid: the final books equal the exchange's. Design: [ADR-0012](../adr/0012-flat-books-for-the-feed.md).

Rule, fixed beforehand: a difference counts if all 10 pairs agree and the median ratio is outside 0.9 to 1.1.

## Step 1, adopted: flat arrays, own order index, price ladder (`ca316c6` against `dcf3e7a`)

Million messages per second, medians; ratio within pairs, median [min-max].

| Workload | Stage | Before | After | Ratio | Faster |
|---|---|---|---|---|---|
| w1-10k | apply | 9.38 | 26.95 | **2.87** [2.83-2.94] | 10/10 |
| | full, AGORA-MD | 7.34 | 13.66 | **1.85** [1.82-1.95] | 10/10 |
| | full, ITCH | 6.66 | 11.75 | **1.74** [1.58-1.79] | 10/10 |
| w3-10k | apply | 9.48 | 23.75 | **2.51** [2.43-2.55] | 10/10 |
| | full, AGORA-MD | 7.35 | 13.10 | **1.77** [1.75-1.81] | 10/10 |
| | full, ITCH | 6.77 | 11.32 | **1.68** [1.64-1.79] | 10/10 |
| w4-10k | apply | 10.70 | 25.43 | **2.39** [2.16-2.40] | 10/10 |
| | full, AGORA-MD | 8.05 | 13.62 | **1.69** [1.68-1.75] | 10/10 |
| | full, ITCH | 7.34 | 11.99 | **1.63** [1.62-1.67] | 10/10 |
| w1-100k | apply | 6.26 | 19.28 | **3.12** [1.86-5.14] | 10/10 |
| | full, AGORA-MD | 4.07 | 9.85 | **2.07** [1.17-3.56] | 10/10 |
| | full, ITCH | 4.45 | 8.74 | **1.85** [1.05-3.61] | 10/10 |
| w2-100k | apply | 1.46 | 4.57 | **3.20** [2.32-4.07] | 10/10 |
| | full, AGORA-MD | 1.58 | 4.03 | **2.76** [1.91-4.49] | 10/10 |
| | full, ITCH | 1.22 | 3.69 | **2.94** [2.36-4.97] | 10/10 |

Packet checks and decoding did not change. The books no longer allocate once they have reached their size (before: 1.2 to
1.7 times per message).

## Step 2, adopted: decode up to 16 messages ahead and prefetch large books (`8a75076` against `ca316c6`)

| Workload | Full, AGORA-MD | Ratio | Faster | Full, ITCH | Ratio | Faster |
|---|---|---|---|---|---|---|
| w1-10k | 14.00 | 1.01 [0.98-1.02] | 8/10 | 11.84 | 1.01 [0.93-1.03] | 6/10 |
| w3-10k | 13.01 | 0.98 [0.94-1.02] | 1/10 | 11.14 | 0.98 [0.94-1.02] | 1/10 |
| w4-10k | 13.27 | 0.96 [0.94-0.98] | 0/10 | 11.34 | 0.95 [0.93-1.06] | 1/10 |
| w1-100k | 9.70 | 0.93 [0.85-1.17] | 1/10 | 8.61 | 0.94 [0.91-1.19] | 2/10 |
| w2-100k | 4.95 | **1.58** [1.14-1.96] | 10/10 | 4.82 | **1.51** [1.12-2.36] | 10/10 |

Only w2-100k counts by the rule. The others suggest a price of up to about 7%, paid to make the slowest case 1.5 times
faster. This is the code that stays, so these are the current speeds.

## Step 3, rejected: prefetch only where it seemed to pay (`6d30e94` against `ca316c6`)

Small books were meant to return to one message at a time, and books with few price blocks to skip one prefetch. Instead
all three 10k workloads became 6 to 8% slower, in 9 or 10 of 10 pairs, with no gain on w2-100k. The cause was not
investigated. Undone.

## Against the PRD target (full feed, current code)

| Workload | 5 M/s | Processes at or above 5 M/s (AGORA-MD, ITCH) |
|---|---|---|
| w1-10k, w3-10k, w4-10k | **met** | 10, 10 of 10 |
| w1-100k | **met** | 10, 10 of 10 |
| w2-100k (about 50,000 price levels a side) | **missed**: 4.95 and 4.82 | 2, 1 of 10 |

The 20 M/s stretch is missed everywhere. Tuning stopped here on purpose: pushing 4.95 over 5.0 on one shared machine would
show nothing. Time per packet on w2-100k, median of the p99: 11.6 µs (AGORA-MD) and 14.9 µs (ITCH), with step 1 alone
18.0 and 21.2 in the same run.

## Predictions, checked

| Written before measuring | Outcome |
|---|---|
| `apply` at least 2x everywhere, 3x on w2-100k | held: 2.39 to 3.12, and 3.20 |
| Full feed above 5 M/s on w1-100k | held: medians 9.85 and 8.74; after step 1 alone, one process of 10 was below |
| Step 2 brings w2-100k above 5 M/s | **failed**, narrowly |
| Step 2 leaves the 10k books unchanged | within the band, but w4-10k was slower in 9 and 10 of 10 pairs |
| Step 3 gives small books their speed back | **failed**: slower |

Earlier I named allocation as the likely cause of the slow books. The profile showed 9 to 18% for it; searching for
orders and prices took 71 to 80%.

## Limits
- Absolute speeds move between runs: the same binary gave 4.03, 3.18 and 3.65 M/s on w2-100k. Only compare within a run.
- One instrument. Many instruments were not measured; each message still searches a `std::map` of instruments.
- Synthetic messages; no real Nasdaq data.
- Step 2's manifest says "dirty" because committed result files had been moved away; the source was unchanged.

Raw files: `experiments/runs/20261216T100442Z-feed/` (step 1), `20261216T101227Z-feed/` (step 2),
`20261216T102212Z-feed/` (step 3), `20261216-feed-profile/`.
