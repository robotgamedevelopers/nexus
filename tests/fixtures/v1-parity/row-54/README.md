# v1 parity fixture, PORTS row 54: housekeeping runs at most once across swaps

Row: PORTS 54. v1.0.21, PR #1043 (merge 7183679d6: ad3c6f88d test first, then 09c04468f the rule). The row says
"Housekeeping runs at most once across swaps; the swapped-to image adopts the running pass by its status". The v2 home
is `app/jobs/housekeep.cpp`. Every expected value below is v1 at release v1.0.80 (`6f6b54693`), the same as at main `01058c7a`, read with
`git show 01058c7a:<path>`.
That includes the later start-time guard (`housePidMatches`, v1.0.27, 61ed6c625), which v1's adoption path runs. All
data is invented: pids 4242 and 4243, the path `/Volumes/work`, and times on 2026-12-05 UTC.

Fields are tab-separated. Lines starting with `#` are comments. In text fields, `\n` is a newline, `\t` a tab and `\\`
a backslash. `-` means an empty field.

| file | cases | v1 source (01058c7a; the same at v1.0.80) |
|---|---|---|
| `settings.tsv` | 6 v1 defaults the schedule assumes | `src/server/housekeeping.h:58-64` (`Settings`) |
| `spaces.tsv` | 2 volumes: `full` (8 GiB of 1800 GiB, low) and `roomy` | `housekeeping.cpp:394-398` (`low`), `:562-570` (`sizeText`) |
| `status.tsv` | 3 status texts and 13 parses | `housekeeping.cpp:582-600` (`runningText`, `runningFrom`), `:602-609` (`timeText`, UTC); written by the run at `housekeeping_posix.cpp:657`; format in `docs/housekeeping.md:81-86` |
| `adopt.tsv` | 9 adoption decisions for the image swapped to, each with its log line | `src/server/server.cpp:2071-2093` (`Server::houseAdopt`: `waitpid` WNOHANG, then start time), `:4117-4121` (`housePidMatches`, 5 s either way) |
| `schedule.tsv` | 3 scenarios, 28 steps: no adoption (control), pressure run adopted, timer run adopted | `housekeeping.cpp:404-439` (`due`, `lookDue`, `started`, `adopt`, `waitSeconds`); busy refusal `server.cpp:2017-2021` |

What the cases pin down:

- The status a run writes has two lines. The first is for a person:
  `housekeeping: running since <YYYY-MM-DD HH:MM:SS UTC> (<reason>[, dry run])`. The second is the one a server adopts
  by: `process <pid> started <unix> reason <reason>`. A dry run marks only the first line.
- A status names a run only if it starts with the header and has a well-formed process line with pid > 0 and
  started > 0. An older run's status (header only), an ended run's status, a truncated text or a bare process line
  names none.
- The image swapped to adopts a run only if it is still its child (`waitpid` WNOHANG returns 0) and the recorded start
  time is within 5 s of the process's real start. A child whose start time is unknown or off by more is skipped with
  `nexus-server: housekeeping: skipping stale status for pid <pid> (start time mismatch)`. A run that is not its child is
  skipped silently.
- An adopted run counts as if this schedule had started it at the run's start. While it goes, no run is due, even on a
  low disk or after the timer, and the poll waits `pressure_check_seconds`. Asking for a run gets `a run is going now
  (process <pid>); \`nexus-server housekeeping\` shows it`. Afterwards:
  - the pressure repeat and the timer count from the adopted run's start, not from the swap;
  - an adopted timer run does not hold back a pressure run;
  - without adoption the swapped-to image would start a pressure run at once, and a timer run `first_seconds` after the
    swap. That is the bug: four runs at once on the Studio, 2026-12-05.

Checked against a direct transcription of v1's `Schedule::due`, `runningText`, `runningFrom`, `houseAdopt` and
`housePidMatches`. Every case agrees. No build was used.
