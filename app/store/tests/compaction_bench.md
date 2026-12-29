# Production Store compaction benchmark

The manual benchmark uses the real filesystem and a new synthetic Store directory. It refuses to reuse an existing path and leaves all generated files for inspection. Use one run at a time on the volume being measured.

Build the standalone target from the repository root.

```sh
cmake -S app/store -B "$BENCH_BUILD" -DCMAKE_BUILD_TYPE=Release -DAPP_STORE_TESTS=ON
cmake --build "$BENCH_BUILD" --config Release --target app_store_compaction_bench
"$BENCH_BUILD/tests/app_store_compaction_bench" "$NEW_STORE_DIR" auto
```

`BENCH_BUILD` and `NEW_STORE_DIR` are explicit paths. Use an **absent** store directory under an existing scratch parent on the chosen volume. Use the Release subdirectory on multi-config generators. Use `auto 8388608` for an 8 MiB snapshot target in a smoke test. The default synthetic snapshot target is 828.5 MB (decimal).

- **Default policy.** Use `auto` on the updated Store. The benchmark leaves production auto-compaction options untouched, writes through the first 100,000,000 encoded journal bytes, and reports rotations and the final frame's overshoot. It then builds a near-full journal with bounded overwrites and checks its size, replay count and sequence after reopen. Small timed commits cross the adaptive threshold. Store uses the larger of its configured minimum (4 MiB by default) and its last published snapshot size capped at 256 MiB. The CLI leaves those production options unchanged and prints the measured snapshot size, configured minimum, cap and expected trigger. A caller that explicitly configures a larger minimum still gets that minimum. Zero disables automatic compaction. A small smoke target reduces the first traffic window to half the expected threshold when necessary. The 256 MiB limit applies to the adaptive trigger. A transaction can overshoot it, and a refused rotation can leave a larger journal. Reserve free scratch space beyond the calculated peak and measure peak RSS separately. Opening the near-threshold journal still holds more than one copy of its encoded payload at points during recovery.
- **Fixed 4 MiB comparison.** Use the benchmark at commit `f8c6f7f76` with its `baseline` argument on a separate checkout. That revision predates the adaptive threshold.
- All timed transactions update four existing 4 KiB records. A single reader uses the production Store handle and a reused 4 KiB buffer. The tool reports end-to-end latencies for reads that finished before, overlapped, or started after the measured compaction window. Those timings include waiting for Store's mutex, the value copy and scheduling. Do not interpret them as mutex-only wait time.
- `compaction_window_ms` starts at the committing thread's durable watch and stops when the triggering commit returns. It includes acquiring the compaction mutex, both snapshot passes and file publication. Successful rotation is checked via the log being reset to zero. The durable watch samples the actual encoded trigger log size before rotation.
- The calculated logical peak adds the measured old and new snapshot sizes, encoded trigger log, and the larger of the measured sidecar totals. In a healthy store, `log.floor` already exists during compaction, and its temporary copy during the journal append is gone before the snapshot is built. The old and new snapshots coexist before rename. After rename the old snapshot path is gone, and the old log is then replaced by an empty log. The benchmark reports apparent bytes, not allocated blocks or a sampled filesystem peak. Open timings include process-local parse/replay using the normal filesystem cache. The program does not evict pages or estimate cold-device latency. Report peak RSS separately with `/usr/bin/time -l` on macOS or `/usr/bin/time -v` on Linux.
