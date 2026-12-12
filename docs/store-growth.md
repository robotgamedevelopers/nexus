# How much history the server rewrites

**32 MiB of transcript text produced 137.64 MiB of snapshot writes** over eight journal compactions.
Archiving the conversation every 32 entries produced slightly more. Sending the same volume through
a queue and draining it left a 144-byte snapshot. The difference is how much state survives each flush.

## What stays

The server opens the [store](formats.md#the-store-srcstorestoreh) with the default 4 MiB log threshold.
After a durable commit or batch flush, a log **larger** than that triggers a snapshot. A batch can cross
the threshold by its whole size. The threshold bounds neither a batch nor the snapshot.

- [Store::encode_snapshot](../src/store/store.cpp) writes the next session ID and every session, including
  closed and archived ones. It writes every transcript entry, the remaining queue, current driver and
  session information. Dequeued prompts and superseded driver or settings records need no separate copy.
- A context clear appends a boundary. [DurableStore::held](../src/server/durable.cpp) builds a live view
  starting after the last boundary. The underlying store still loads and rewrites the earlier entries.
  Archiving saves a live session slot. Loading it needs the old ID and history.
- Every distinct applied key keeps its latest counter. These include window action counters and
  [mail and relay receipts](../src/sync/hub.cpp). Erasing one just because it is old can admit a duplicate.
- [Journal::compact](../src/store/journal.cpp) syncs a complete replacement snapshot before replacing
  the log with an empty file. At the rename, allow space for **old snapshot + log + new snapshot**.
  Recovery side files such as `log.cut.*` are separate. This is independent of
  [harness context compaction](compaction.md).

## Reproduce the measurement

Build the existing `store_test` target and run its binary with `--growth`. For example, from a configured
single-configuration build named `build` at the repository root, run the following commands.

```sh
cmake --build build --target store_test
build/tests/store/store_test --growth
```

The [opt-in probe](../tests/store/store_test.cpp) uses the production codec, Store and Journal over MemFs.
It samples the log and replacement file sizes immediately before the snapshot rename. Log writes include
the final log tail. All sizes below are bytes including format headers. These are logical file writes.
Filesystem allocation, metadata, physical drive writes, latency and peak RAM were not measured.

Each fresh store takes 1,024 batches of 32 commits, each with 1,024 bytes of synthetic text. After the
last batch the probe reopens it and checks entries, session IDs, archive flags, queues and counters.
The four runs use one six-byte client key unless specified. Measured against `db87c4c8` with record format
3 and snapshot format 4, before batch trailers.

| Workload | Log writes | Snapshot writes | Last snapshot | Remaining log |
| --- | ---: | ---: | ---: | ---: |
| One session, append timed AI entries | 35,946,536 | 144,323,712 | 32,071,824 | 2,246,656 |
| New session every batch, archive at its end | 36,038,656 | 144,729,120 | 32,161,980 | 2,252,416 |
| Enqueue and dequeue within each commit | 35,586,088 | 1,152 | 144 | 1,946,112 |
| Same queue traffic, a new six-byte key each commit | 35,586,088 | 2,510,064 | 557,694 | 1,946,112 |

For the first workload, 8, 16 and 32 MiB of input caused 2, 4 and 8 snapshots. Their cumulative
writes were 12,027,168, 40,090,176 and 144,323,712 bytes. Each rotation in this run added 3,840
entries of 1,044 encoded bytes each. Snapshot number `k` cost `144 + 4,008,960 × k` bytes. With this
steady append pattern the last snapshot grows linearly and cumulative snapshot writes grow quadratically.
The last 2,048 entries still sit in the log. With the drained queue, each additional six-byte key costs
18 snapshot bytes (four for length, six for the key and eight for the counter).

The journal's snapshot payload length tops out at 4,294,967,295 bytes. A snapshot beyond it is refused
after encoding. The store leaves the prior snapshot and log intact, reports a note and retries once the
log grows by more than another threshold. The log can then grow without bound. The `store` test group
exercises this with a 400-byte limit. Memory or disk pressure can arrive well before the format ceiling.

## A candidate bound for review

Retain the exact transcript and receipts. Move older entries into immutable, checksummed segments, indexed
by session, epoch and entry position. Start with a 4 MiB segment target, allowing a single larger entry
to stand alone. Keep the active tail and queue available immediately. The current
[window tail](../src/sync/sessions.cpp) defaults to 16 closed entries or 16 KiB, whichever fills first,
always including the newest closed entry, plus the open entry. [History pages](../src/sync/hub.cpp)
already take up to 256 entries or 64 KiB, letting the first entry through even when larger. Preserve those
rules and filtering when reading older pages on demand.

A proposed acceptance test doubles the archive with the same open sessions and workload. Require **zero
rewrites of sealed transcript bytes** and target **at most 4 MiB of metadata rewritten per rotation**
with small records. Page the session and receipt indexes too, or their growth just moves the problem.
Measure exceptions for large records and batches separately. This would bound rewrite work for that workload, while total
retained history still grows. No automatic deletion or summarisation is proposed.

Before changing storage, establish the [rollback reader floor](builds.md#the-formats-rule), model
segment publication and recovery in [Journal](../models/store/Journal.tla), and test a crash at each
publication step. A reader must find all referenced bytes before a log can be retired. A build that
cannot read segment references must never open the new layout and silently lose history.
