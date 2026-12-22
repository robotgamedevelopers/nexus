# 14: link_e2e install/swap tests hang on v2's ci.yml `linux` job

## Cause, short

`RealOs::parent()` in v2's copy of `src/server/install.cpp` cannot see the test's own nexus-server child on the
fleet's Linux runners. The runners' procfs hides non-dumpable processes, and nexus-server makes itself non-dumpable.
So install treats the server as running outside the job and asks for a drain, while the test keeps a turn open until
install returns. That deadlocks for the 10-minute drain. main fixed this on 2026-12-17 (34e1eb075, v1.0.77). v2 merged
main at v1.0.73 and never got the fix.

Fix: PR https://github.com/robotgamedevelopers/nexus/pull/2154 (branch `rowan/v2-link-e2e-hang`, commit 62d018bcc),
which carries main's hunk byte for byte. It was not built or run here. Its CI result is at the end of this report.

## 1. The tests

Registered in `tests/link/CMakeLists.txt` (v2 = main, `git diff origin/main origin/v2 -- tests/link` is empty):
- `link_e2e_install_swap`: line 99, `link_e2e ${server} ${e2e_dir}-install install_swap <fake_driver>`. This is the
  shipped server, which ignores test seams.
- `link_e2e_install_stale_supervisor`: line 108, using the `${seams}` server.
- `link_e2e_install_interrupt`: line 112, using the `${seams}` server.
- `link_e2e_swap_keeps_work`: lines 168-176, using the `${seams}` server, Python, `drivers/rpc` and `swap_rpc_driver.py`.
- Properties at lines 194-199: `TIMEOUT 600`, `FIXTURES_REQUIRED link_e2e_servers`. The cleanup fixture is
  `link_e2e_stop_servers`.
- In `tests/tiers.txt` they are tier `pr`: install_swap at line 64, swap_keeps_work at 65 and install_interrupt at 75.

What they start and wait for (`tests/link/link_e2e.cpp`, function `installSwap` at about line 2760, `swapKeepsWork` at
3321):
- Two builds are staged and placed. The server is started as **this test's child** (`startServe`, at about line 2847)
  and polled until it answers (`waitFor(answering, kStallSeconds=30)`).
- A window link is opened, and ada's prompt opens a long turn: a script that streams words, then `await-file go-on`.
  The turn stays open until the test writes `go-on`.
- install runs in a thread (`installPlaced`). The main thread does `while (!installed) { pump(); sleep 5 ms; }`
  (line 2998, and line 3545 in swapKeepsWork). **This wait has no deadline.** `go-on` is written only after install
  returns (line 3014; line 3588 in swapKeepsWork).
- Deadlines in play:
  - `kStallSeconds` is 30 s (line 227), but it does not apply to the install wait.
  - `NEXUS_DRAIN_MS` is 500 ms for stale and interrupt (line 2807, set only when `longTurn`).
  - The default drain is `kDrainMs` = 10 min (`src/server/drain.h:33`), and install's own wait is `kDrainWaitMs` =
    drain + 30 s (`src/server/handover.h:69`).
  - The ctest TIMEOUT is 600 s.
  - The CI job limit is 2 min.

## 2. Why v2 and not main

Compared run 50949076787 (main push, amd-3-1, job 157283688227) with run 50986580607 (v2 PR, amd-1-2, job
157406906100):
- **Configure:** the same except v2 adds `-DNEXUS_V1_LEGACY=ON` (ci.yml diff). The test command is the same,
  `.github/ctest.sh -L '^tier_pr$'`.
- **Main:** all 571 pass, including `link_e2e_install_interrupt` (2.62 s), `_install_stale_supervisor` (2.83 s),
  `_swap_keeps_work` (3.15 s) and `_install_swap` (3.25 s). The run reports `100% tests passed`.
- **v2:** `link_e2e_install_interrupt` and `_install_stale_supervisor` fail at about 3.5 s, and the log reaches
  `564/567` with `install_swap` and `swap_keeps_work` printing nothing until the cancel at 06:07:42. The same pattern
  shows in run 50991231324 (amd-2-2) and runs 50990446475 and 50989690360 (hetzner-3-1): 2 e2e failures, 3 "outside"
  lines and last result `564/567` in each. All four failing runs fail the same way, so the
  interrupt/stale_supervisor failures are not specific to #2144.

The key log lines from run 50986580607, in `install_interrupt`:
```
install: not confirmed: the server (process 4103032) does not run under this test's process (process 4101953)
install: the server (process 4102508) runs outside this test's process: it drains at a quiet point and this test's process starts the target
../../nexus/tests/link/link_e2e.cpp:3020: CHECK failed: rc == server::install::kExitOk
```
and in `install_stale_supervisor`:
```
install: work was still running when the drain's deadline passed ... the server withdrew the drain and serves on
../../nexus/tests/link/link_e2e.cpp:3100: CHECK failed: saidNotSwapped
```
Both servers are the test's own children, so `parent(pid)` returned something other than `getpid()`. The cause is in
v2's `RealOs::parent` (`src/server/install.cpp:956-957`): `return statOf(pid, ...) ? ppid : 0;`. statOf reads
`/proc/<pid>/stat`. nexus-server sets `PR_SET_DUMPABLE 0` (`src/no_core.h:29`), and under a hidden procfs
(ProtectProc=invisible / hidepid) that file cannot be read, so the answer is 0. The code then goes down the
`before_.outside` path (install.cpp:529) and asks the handover for a drain.

`git diff origin/main origin/v2 -- src/server/install.cpp` shows exactly one difference. main's 34e1eb075 (Stella,
2026-12-17, "Recognize our direct child with private procfs", first in tag v1.0.77; v2's merge base is v1.0.73) adds:
```
// ProtectProc=invisible can hide even our own non-dumpable server.
// The kernel can still confirm an exact live child. Never reap it here
siginfo_t info{};
if (pid > 0 && ::waitid(P_PID, pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == 0) return ::getpid();
```
The same commit removed main's temporary stall diagnostics and the `TIMEOUT 48` override for these two tests from
tests/link. That shows main had the same hang on the same runners before the fix.

Effects:
- **`install_swap` and `swap_keeps_work`:** the drain is 10 min, and the turn cannot end until install returns, so
  they hang to the cut.
- **`stale_supervisor` and `interrupt`:** the drain is 0.5 s. It is withdrawn, so these return quickly but take the
  wrong path and fail.

Ruled out:
- **Test code:** identical on main and v2.
- **ci.yml test step:** identical. The only configure difference is `NEXUS_V1_LEGACY`, which does not touch install.
- **Runner-specific leftovers:** the failure hits three different machines the same way. The fixture directory is
  per-build-tree hash, and each test stops what an earlier run left.
- **Other v2 edits in src/server:** drivers.cpp, supervisor.cpp and server.cpp differ, but those are main's later
  features that v2 lacks and are not on this path. The log names the parent check directly.

## 3. Verdict

This is a real defect in the v1 install code as carried on v2: a stale copy that is missing main's fix. It is not a
timing issue, and it is not a test that should be skipped on v2. The v1 tree on v2 is meant to match main, and these
tests pass on main. The fix is to port the hunk, not to exclude the tests.

A separate issue, left as it is to stay in parity with main: the install wait at link_e2e.cpp:2998 and 3545 has no
deadline. Any future misroute to a drain will hang silently for 10 min rather than fail at `kStallSeconds`. main
deliberately removed its stall guard in 34e1eb075.

## Not confirmed

- I did not read the runner units directly to confirm that they set ProtectProc=invisible. That cause is inferred from
  three things: the log line that the test's own child "does not run under this test's process", main's code comment,
  and the commit title. Either way, the fix does not depend on which procfs option is set.
- The fix was not built or run here. See the PR's CI below.

## PR #2154 CI
Run 50998477432, job `linux` 157445590734 on amd-1-1. It started at 07:20:43Z and completed at 07:21:35Z, about 52 s,
with **success**. The tier_pr step ran from 07:21:07 to 07:21:32. Results:
```
  4/567 Test #2769: link_e2e_install_swap ..........   Passed    6.39 sec
  5/567 Test #2772: link_e2e_install_interrupt .....   Passed    6.90 sec
  7/567 Test #2771: link_e2e_install_stale_supervisor   Passed    7.52 sec
  9/567 Test #2775: link_e2e_swap_keeps_work .......   Passed    9.69 sec
100% tests passed, 0 tests failed out of 567
```
No "runs outside this test's process" line appears in the log. The same run's `linux-window` job failed. That job is
not part of this fault (it also failed on run 50986580607 before this change) and was not examined. The run's macOS
jobs were still queued when this report was written.
