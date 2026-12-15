# What durability costs

Commit `c534edf`, `agora_journal_bench`, workload w1-10k, `pool_dense`, 5 interleaved replicates in one process,
median [min-max]. Rented virtual machine (4 vCPU, Debian 13, GCC 14.2). Sync cost depends wholly on the storage,
which is virtual here and not identified: it may acknowledge a flush that a physical disk would take longer over.

| Mode | Batch | M commands/s | Bytes/command | Commit p50 / p99 / max (µs) |
|---|---:|---|---:|---|
| plain exchange | - | 4.33 [3.83-4.84] | - | - |
| Memory | 1 to 4096 | 4.31 to 4.49 | - | - |
| Buffered | 1 | 0.569 [0.545-0.571] | 317 | - |
| Buffered | 16 | 0.667 [0.655-0.683] | 317 | - |
| Buffered | 256 | 0.723 [0.708-0.725] | 317 | - |
| Buffered | 4096 | 0.723 [0.720-0.732] | 317 | - |
| BatchFsync | 1 | 0.0065 [0.0059-0.0070] | 411 | 143 / 211 / 292 |
| BatchFsync | 16 | 0.080 [0.068-0.081] | 330 | 169 / 231 / 1,765 |
| BatchFsync | 256 | 0.423 [0.384-0.430] | 317 | 258 / 364 / 1,289 |
| BatchFsync | 4096 | 0.661 [0.487-0.677] | 317 | 787 / 899 / 996 |
| recovery and checked replay | - | 0.444 [0.423-0.444] | 317 | - |

Batches of 1 and 16 were stopped after 2,000 syncs, so they cover less of the workload.

- **Writing the journal costs far more than matching.** Even without a sync, the exchange runs at about a sixth of
  its in-memory speed. Encoding, checksum and write were not measured separately. The encoder builds each record
  byte by byte and the checksum uses a table, so there is probably room; this is untested.
- **Batching makes syncs affordable:** 256 commands per sync reaches about 59% of Buffered, 4096 about 91%. One
  command per sync gives about 6,500 per second.
- A larger batch makes a command wait longer for its acknowledgement. This test does not measure that wait.
- The default of 256 stays; nothing here argues against it.
- The raw file is on the benchmark machine, not in this repository yet.
