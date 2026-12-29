# Production Store compaction benchmark

The manual benchmark uses the real filesystem and a new synthetic Store directory. It refuses to reuse an existing path and leaves all generated files for inspection. Use one run at a time on the volume being measured.

For the updated production policy, apply this benchmark-only overlay on `e8072c37a`. Build just its standalone target:

```sh
cmake -S app/store -B "$BENCH_BUILD" -DCMAKE_BUILD_TYPE=Release -DAPP_STORE_TESTS=ON
cmake --build "$BENCH_BUILD" --config Release --target app_store_compaction_bench
"$BENCH_BUILD/tests/app_store_compaction_bench" "$NEW_STORE_DIR" auto
```

`BENCH_BUILD` and `NEW_STORE_DIR` are explicit paths. Use an **absent** store directory under an existing scratch parent on the chosen volume. Use the Release subdirectory on multi-config generators. An optional third program argument sets the initial snapshot target in decimal bytes for smoke testing, for example `8388608`.

- **New default on st-1.** Use `auto` on the updated Store. The benchmark leaves production auto-compaction options untouched, writes through the first 100,000,000 encoded journal bytes, and reports rotations and the final frame's overshoot. It then builds a near-full journal with bounded overwrites and checks its size, replay count and sequence after reopen. Small timed commits cross the snapshot-sized threshold. A small smoke target reduces the first traffic window to half the expected threshold when necessary. Reserve over 3 GB free scratch space and measure peak RSS separately. The near-full journal reopen can briefly hold several copies of its encoded payload.
- **Old Mac control.** Use `baseline` on the old production Store (the benchmark at `f8c6f7f76` works, and the updated benchmark-only patch is source-compatible there). It creates the same approximately 828.5 MB seed snapshot and exercises the fixed 4 MiB trigger. The live payload is about half the snapshot size because the snapshot also contains history and its floor. Expect roughly 1.7 GB apparent compaction peak before filesystem overhead. For Mac use this control only. The new Store still applies its snapshot floor if invoked with the benchmark's old `baseline` label.
- **Explicit threshold comparison.** `snapshot` retains the older calibrated test in which the benchmark explicitly sets the option to the measured first snapshot size or 4 MiB, whichever is larger. Use a separate new directory for every run.
- All timed transactions update four existing 4 KiB records. A single reader uses the production Store handle and a reused 4 KiB buffer. The tool reports end-to-end latencies for reads that finished before, overlapped, or started after the measured compaction window. Those timings include waiting for Store's mutex, the value copy and scheduling. Do not interpret them as mutex-only wait time.
- `compaction_window_ms` starts at the committing thread's durable watch and stops when the triggering commit returns. It includes acquiring the compaction mutex, both snapshot passes and file publication. Successful rotation is checked via the log being reset to zero. The durable watch samples the actual encoded trigger log size before rotation.
- The calculated logical peak adds the measured old and new snapshot sizes, encoded trigger log, and the larger of the measured sidecar totals. In a healthy store, `log.floor` already exists during compaction, and its temporary copy during the journal append is gone before the snapshot is built. The old and new snapshots coexist before rename. After rename the old snapshot path is gone, and the old log is then replaced by an empty log. The benchmark reports apparent bytes, not allocated blocks or a sampled filesystem peak. Open timings include process-local parse/replay using the normal filesystem cache. The program does not evict pages or estimate cold-device latency. Report peak RSS separately with `/usr/bin/time -l` on macOS or `/usr/bin/time -v` on Linux.
