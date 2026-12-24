# Bus and store bench for swap 3.11

Build target `app_bus_soak` on Linux. Run `ctest -R '^app_bus_soak_smoke$' -V`
for four simulated two-hour rounds, a process restart halfway through and a
same-build read-only reopen. Only the smoke test is registered.

For the growth of the store without the wait, `run.sh simulated CURRENT` runs
the paced mode's 36 rounds (72 hours) on the manual clock alone, in minutes.

Once gate 3 is ready, from an empty disposable workspace on a long-lived bench,
with the probe built against each of the two revisions, run

```sh
bash /path/to/app/tests/soak/run.sh paced /current/app_bus_soak /previous/app_bus_soak > measurements.log
```

Keep both revision IDs with the log and the generated workspace. The script
records binary digests. Check which revisions were built independently.
Allow 72 hours plus overhead. Each half has a 37-hour timeout. A manual clock
advances one minute per monotonic minute in paced mode. Each round ten made-up
AIs open sessions, mail their neighbours, and set two-hour timers. The midpoint
stop leaves mail and timers outstanding. A new process compares the entire
encoded bus state before continuing. The previous probe opens the final store
read-only and compares the last checkpoint. No provider or running installation
participates.

For each first hour, any committed transaction, size change or nonzero Linux
process write count fails the run. Compare the two-hour file byte totals across
rounds, especially after forced compaction. Growth after compaction points to
retained state. Report growth even if the command succeeds. This probe leaves
the long-term size judgment to the gate review. It exercises the keyed bus
backend and store, with a synthetic delivery sink, a clean process exit and
minute ticks, without the engine's own polls of each driver. It cannot establish whole-server performance, crash recovery or
an installed application rollback.

After each compaction the probe repeats it without mutations and checks that
the store size stays the same. Per-kind counts separate current record values
from the transaction history preserved by compaction. The repeated byte count
is the subset of history values identical to the preceding retained put at
that key without an intervening erase. These value counts exclude keys, framing
and any history floor records. Once the floor advances, earlier history no
longer contributes to these counts.
