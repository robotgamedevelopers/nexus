# v1 parity, PORTS row 54: housekeeping runs at most once across swaps

PORTS row 54 (v1.0.21, PR #1043, layers A6): the image swapped to adopts the housekeeping run its image before
started, by the process the run's status names, instead of starting a second one beside it. The v2 home is
`app/jobs/housekeep.cpp`. Done check: a swap during housekeeping shows one pass, adopted, not two.

`row54_test.cpp` drives v2's `app/jobs` with the fixture in `tests/fixtures/v1-parity/row-54/`; there is no MCP surface
for this (v1 has none either: it is the server's own schedule, seen in its log and `nexus-server housekeeping`).

- Part A (runs against v2 today): `adopt.tsv` through `verify_housekeep_adopt`, v2's pid + start-time check.
- Part B (missing in v2 today): `status.tsv`, `settings.tsv`, `schedule.tsv`, the adopted log line and the swap walk.
  They reach v2 through `row54_port.h` only. The port defines `NEXUS_APP_JOBS_HK_ADOPT` in `app/jobs/jobs.h` and fills
  in that header's v2 names. The expected names are v1's pieces under the `Hk` prefix: `hk_running_text`,
  `hk_running_from`, `HkSchedule`, `HkSpace`, `HkScheduleSettings`, `hk_adopted_line`, `hk_busy_refusal` and
  `hk_schedule_setting`.

Run it standalone; it is not part of the root build, because it fails until the port lands:

    cmake -S tests/behaviour/v1-parity/row-54 -B build/row54 && cmake --build build/row54 -j4 && build/row54/v1_parity_row54

## Expected on v2 at 2542e007f: FAIL

- Part A: 9 decisions. Six match v1. Three do not:
  - `adopt-start-plus-5` and `adopt-start-minus-5`: v1 accepts start times within 5 s (`housePidMatches`). v2 accepts
    only 2 s, so it refuses a run v1 adopts.
  - `refuse-start-unknown`: both refuse, but v1 logs `skipping stale status for pid 4242 (start time mismatch)` while
    v2 says `process start time unavailable`.
- Part B: every case is reported missing (16 status, 6 settings, 28 schedule steps, 5 adopted log lines, 1 swap walk).
  v2 has no status line naming the process, no schedule that can adopt a run, and no adopt or busy wording.
