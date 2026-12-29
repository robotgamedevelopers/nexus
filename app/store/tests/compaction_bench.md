# Production Store compaction benchmark

The manual benchmark uses the real filesystem and a new synthetic Store directory. It refuses to reuse an existing path and leaves all generated files for inspection. Use one run at a time on the volume being measured.

From a v2p checkout at `6dfeb634b`, apply this benchmark-only commit as a patch overlay. Build just its standalone target:

```sh
cmake -S app/store -B "$BENCH_BUILD" -DCMAKE_BUILD_TYPE=Release -DAPP_STORE_TESTS=ON
cmake --build "$BENCH_BUILD" --config Release --target app_store_compaction_bench
"$BENCH_BUILD/tests/app_store_compaction_bench" "$NEW_STORE_DIR" baseline
```

`BENCH_BUILD` and `NEW_STORE_DIR` are explicit paths. Use an **absent** store directory under an existing scratch parent on the chosen volume. Use the Release subdirectory on multi-config generators. An optional third program argument sets the initial snapshot target in decimal bytes for smoke testing, for example `8388608`.

- **Mac baseline.** Use `baseline`, with the default target. It creates an approximately 828.5 MB published snapshot, then exercises the production 4 MiB trigger. The seed is about half that many live value bytes because Store's snapshot also records history and its floor. Expect roughly 1.7 GB of apparent peak file bytes when the old and new snapshots coexist, plus filesystem overhead. Use only this mode on the Mac.
- **Full-journal threshold on st-1.** Run again with another new directory and `snapshot` in place of `baseline`. The program uses the actual first snapshot size, or 4 MiB if larger, as the production Store option for this one cycle. A bounded hot record primes the journal; the benchmark reopens this near-full journal, then drives the last approximately 1 MiB with the same small commits as the baseline. Reserve over 3 GB of scratch space for this mode.
- All timed transactions update four existing 4 KiB records. A single reader uses the production Store handle and a reused 4 KiB buffer. The tool reports end-to-end latencies for reads that finished before, overlapped, or started after the measured compaction window. Those timings include waiting for Store's mutex, the value copy and scheduling. Do not interpret them as mutex-only wait time.
- `compaction_window_ms` starts at the committing thread's durable watch and stops when the triggering commit returns. It includes acquiring the compaction mutex, both snapshot passes and file publication. Successful rotation is checked via the log being reset to zero. The trigger log size is reconstructed from the fixed encoded size of the preceding transaction.
- Report the measured snapshot, log and directory file sizes. Open timings include process-local parse/replay using the normal filesystem cache. The program does not evict pages or estimate cold-device latency. Report peak RSS separately with `/usr/bin/time -l` on macOS or `/usr/bin/time -v` on Linux.
