# Lesson 3 (M3): model answers

Attempt the exercises and questions in `OWNER_GUIDE.md` §3.7–3.8 first. Answers marked **(verified)** were checked by
running code; all others are derivations you should be able to reproduce.

## Exercises

### 1. Predict recovery **(verified)** with `agora_journal_trace`

| Damage | Verdict | Last command | Reason |
|---|---|---:|---|
| cut 1375 | recovered, 0 bytes cut | 3 | ends exactly between records, so nothing looks wrong |
| cut 1200 | recovered, 152 bytes cut | 2 | inside command 3, after the mark |
| cut 1040 | recovered, 40 bytes cut | 2 | inside the mark itself: the proof is gone, the data is not |
| cut 900 | recovered, 340 bytes cut | 1 | inside command 2, and no mark is left to object |
| cut 100 | refused, `Corrupt` | - | inside CONFIG, which is synced before the file gets its name |
| flip 1010 | refused, `UnprovenDamage` | - | the mark is damaged, and intact records follow it |
| flip 1050 | refused, `UnprovenDamage` | - | command 3 is damaged, and command 4 after it is intact |
| flip 570 | refused, `Corrupt` | - | command 2 is before the mark at 1000 |

**All four recovered cuts lose acknowledged commands without a refusal**: 4; 3 and 4; 3 and 4; and 2 to 4. "Cut 1375" is
the worst, because recovery does not even report a tail. In "cut 900" the file *did* once hold the proof, and the cut
removed it with everything else. Only `require_ingress` catches these. An ordinary crash does not cause them, because
synced bytes stay; a truncating copy, a bad restore or a device that lied about a flush could.

### 2. The cost of a sync
Time per command is 1 / rate. Subtract Buffered from BatchFsync at the same B, then multiply by B.

| B | Buffered µs | BatchFsync µs | Estimated `s` µs | Commit p50 µs |
|---:|---:|---:|---:|---:|
| 1 | 1.76 | 153 | 152 | 143 |
| 16 | 1.50 | 12.6 | 177 | 169 |
| 256 | 1.38 | 2.36 | 251 | 258 |
| 4096 | 1.38 | 1.51 | 538 | 787 |

`s` is not constant. It grows with the bytes per sync, from 411 bytes to about 1.3 MB, so a better model is
`s = s0 + c × bytes`. At 4096 the commit time is well above the estimate because `commit` also hands the buffer to the
OS, and Buffered mode pays for that too, so the subtraction removes it. Two cautions: the fsync runs for B = 1 and 16
stop after 2,000 syncs and so cover less of the workload, and the fsync run at 4096 has a wide range (0.487–0.677 M/s).

### 3. Deleting the sync
`agora_replay_tests` notices **(verified)**: CI catches this as mutant `writer-acks-without-sync`. The simulated power loss drops unsynced sectors, so an acknowledged command is missing after recovery.
`agora_kill_tests` should **not** notice (derivation, not run): killing a process leaves the OS cache intact, so data that
was written but never synced is still there when the next process reads the file. That is the practical difference
between "survives a process crash" and "survives a power loss".

### 4. Waiting time
Open-ended. A good answer fixes an arrival schedule independent of completions (open loop), takes the *intended* arrival
time as the start, and reports percentiles. At a low arrival rate, filling the batch dominates: at 10,000 commands/s, a
batch of 256 takes 25.6 ms to fill, about 100 times the sync. A count-only limit therefore also needs somebody to call
`commit()` when traffic is quiet. The library has no timer on purpose, so that wall-clock time stays out of it.

### 5. Extending the proof
One answer: after each sync, write a mark and sync again *before* releasing. It costs a second sync per batch, roughly
halving the sync-bound throughput. A crash between the two syncs leaves the batch unproven, but also unacknowledged, so
nothing promised is in doubt. It detects damage inside an acknowledged batch when the mark survives, but still **not** a
clean cut that removes batch and mark together. That needs a witness outside the file: the caller, a replica, or a second device.

## Oral defense questions

1. In batch-fsync mode, every event we released is still there after a crash, as far as the OS and device honor the flush.
   Commands that were never acknowledged may be lost, because the client knows it has no answer and can retry safely.
2. The in-memory result is invisible until released, and a crash discards it. Releasing the events must not come before
   the sync.
3. Memory: survives nothing; only our process has the data. Buffered: a process crash; the OS cache has it. BatchFsync:
   power loss too; the device has it, if it is honest.
4. The header contains the length. With one checksum over everything, you need the length to find the bytes to check. A
   damaged large length would look like a record running past the end of the file, which recovery is allowed to cut, so
   corruption in the middle could discard every valid record after it.
5. It would have to be written after the sync it reports, and would then itself be unsynced. So the last batch is always
   unproven, and losing it cleanly looks like an ordinary crash.
6. Client-chosen fields are stored inside command bodies, so a client could try to spell out the bytes of a complete mark,
   valid CRC included. The normal reader never looks inside a body. The scan after damage tries every offset, so it
   accepts a mark only if the mark names its own offset in the file and the record before it, and its record number is
   later than the damaged one. A CLOSE counts only at the very end of the file. This raises the bar; it is not cryptographic. If a forgery did
   succeed, the result would be a wrong *refusal*, not lost data.
7. The OS may have dropped the data and marked it clean, so the retry can succeed without writing anything. The writer
   stops, and recovery writes the kept but unproven bytes again before syncing.
8. Replay detects an engine whose behavior changed although every byte is intact. A CRC detects damaged bytes, including
   in fields that replay would accept. Neither replaces the other.
9. Commands covered by a snapshot are not replayed, so a changed engine goes unnoticed there. As the default, every
   recovery would silently give up that check to save time.
10. It cannot tell you whether a real file system or device behaves as the model assumes, or whether our platform code
    calls the OS correctly. The kill test runs the real code on a real file system, but the OS survives, so it says
    nothing about power loss.
11. The client sees no answer. After recovery the command is there, and the retry gets `DuplicateAck` with the original
    ingress number. That holds within the idempotency limits: in Sequenced mode, a retry older than the window gets
    `StaleClientId`.
12. The events must also be held back until the sync returns; a failed sync must stop the system; new file *names* need
    to be durable too; recovery must tell a crash from corruption; the device must honor the flush. And a single machine
    can still be lost entirely: there is no replication here.
