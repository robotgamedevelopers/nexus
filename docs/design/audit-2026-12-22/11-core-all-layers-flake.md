# 11. core_all_layers_integration_test flake at :588 (macOS)

Base read: e78f32ba9. core/ is unchanged up to v2 f16107399.
Fix: PR #2150, branch `rowan/v2-core-all-layers-flake`, commit fde1e868a. Not run when this was written. On the pull request's own CI the test then passed on macOS in 8.9 s (v2-unified, macos-arm64, 2026-12-22T07:20Z).

## Verdict

The test's deadline is too tight. There is no race, in core or in the test. The test gave `core run` 5 s from spawn
to write `cores/<id>/good`. Core's own contract is 60 s (`core/boot/boot.h:58`, `LaunchOptions::deadline_ms`). On the
shared mini-m5 runners, core's startup took longer than 5 s, probably mostly in disk-heavy survival-storage setup plus a
deliberate 1 s settle. The mark came late, but it was never wrong.

## 1. What the test does (all_layers_integration_test.cpp, phase 4, lines 547-598 at e78f32ba9)

- :553 root `/tmp/nx-al-<pid>`. :555-556 remove it and make it again. :559 `boot::install` copies the nexus_core binary to
  `cores/<id>/core` (a new file).
- :568 `local_pair` lifeline. :571-578 posix_spawn `cores/<id>/core run <root> <id> --headless` with fd 0 = lifeline
  and fds 1 and 2 = the test's own.
- :581-587 poll `read_file(cores/<id>/good)` every 10 ms (sleep :586), up to a **5 s** deadline (:583). It breaks on
  the first successful read.
- :588 `CHECK(good_text == "good\n")`. `good_text` is the mark file's contents, written by `boot::mark_good` as
  exactly "good\n" (`core/boot/boot.cpp:199`). On a timeout it stays "".
- :590 `control_request(root,"status")`: connect to `<root>/control`, then wait up to 60 s for the answer
  (`supervisor/control.cpp:13,26-49`). :592 close the lifeline. :595-596 wait, expect exit 0.

Core's path to the mark (`supervisor/cli_main.cpp` run_daemon, lines 96-196):
- :111 durable_make_directory(root). F_FULLFSYNC of the parent (`platform/posix.cpp:103-108,183-193`).
- :115 `acquire_supervisor_lock`, which polls every 5 ms for up to 500 ms (`daemon.cpp` acquire_supervisor_lock). No
  contention on a fresh root.
- :119 `init_survival` → `record.cpp:557-582` init_survival_storage: `preallocate_file` of `record.slot.a` and
  `.b` (3 MiB each) and `ballast` (**64 MiB**, `record.h:19-20`). Each is written in 16 KiB pwrites, then F_FULLFSYNC of
  the file and its directory (`posix.cpp:277-313`). This happens on every start, and on a new root it writes about
  70 MiB.
- :124 held open. :132 headless window open. :145 config. :149-166 peer, supervisor, `daemon.start()` (sets
  `started_ms_`, `daemon.cpp:84-90`).
- :168 `control.open(root)` binds the socket. That comes **after** start and **before** the loop.
- :174-191 loop: `read_some_timeout(lifeline, 16 ms)`, `daemon.step()`, `control.serve()`.
- `daemon.cpp:114` marks once `now - started_ms_ >= mark_after_ms` (**1000 ms**, `daemon.h:26`). `mark_good`
  (`daemon.cpp:351-369`) → `boot::mark_good` (`boot.cpp:189-200`): judge.lock (try, no wait), then `durable_replace`
  (temp file, write, F_FULLFSYNC, rename, directory F_FULLFSYNC: `posix.cpp:136-180`). An error other than busy is
  printed ("good mark: ...") and retried after 1 s. Busy is silent.

## 2. Cause

The wait from spawn to mark covers the exec of a new binary, about 70 MiB of durable zero writes with 6 or more F_FULLFSYNCs, the rest of
startup, and a fixed 1 s. On mini-m5-1/2/3 (several runner services on one Mac, with Lima arm64 guests), with up to
51 core tests in parallel (core_survival, core_record, platform_torture, and seven daemon_functional tests that each
install and run a core with its own 64 MiB ballast), or the unified job's 14 at once, that exceeded 5 s.

Evidence from the logs:
- 50878992454 / job 157045426669, mini-m5-3, core (macos), 12-21: 588, 590 and 591 failed, with
  `connect /tmp/nx-al-27316/control: No such file or directory`. At 5 s the daemon had not reached `control.open`
  (cli_main.cpp:168), so it was still in startup, before the loop. 595 and 596 passed: it finished starting, saw the
  lifeline closed, and exited 0.
- 50988652051 / 157413653969 (#2141, mini-m5-3), 50990093232 / 157418356763 (#2145 core, mini-m5-2), and 50990093181 /
  157418346283 (#2145 unified, mini-m5-3): only 588 failed. The socket was bound and status was answered, so
  `daemon.start()` had run, but less than 1 s before the deadline.
- No `nexus core run: ...` line appears in any failing log. The daemon's stderr is the test's, so a failed mark or a
  failed start would have printed.
- Times: the unified fail took 6.73 s; unified passes took 8.11, 8.47 and 9.24 s. The core-job fails took 8.12, 12.44 and
  13.02 s; core-job passes took 11.4 to 19.3 s. A fail can be quicker than a pass. This is consistent with core being spawned
  during the burst at the start of the parallel set: phase 4 starts sooner when phases 1-3 (which also do their own
  init_survival and durable record writes) finish quickly, and that is when the disk is busiest.

Ruled out:
- A partial or empty read. `durable_replace` renames a complete temporary file (`posix.cpp:173`), so `good` is
  either absent or "good\n". The closed PR #1463 claimed this race, and it cannot happen.
- judge.lock contention. Nothing else in this test takes it, and the lock is local to mark_good.
- Core dying early. Every failing run exited 0 after the lifeline closed.
- A mark error. None was printed.

The log did not show the text. With the old code it was "" (a timeout). The fix's failure line prints what was read,
the time waited, whether core run had ended, and whether the control socket and the ballast (with its size) existed.
That one line places a future failure before init_survival, inside it, before the loop, or in the 1 s window.

## 3. Production

There is no correctness fault. The launcher's first-start deadline is 60 s (`boot.h:58`, `boot.cpp:313-330`). If a core
were too slow for that, it would be refused, and the launcher would fall back to the good fallback. Nothing breaks.

There is a latency cost (low severity). `init_survival` runs before the window opens (cli_main.cpp:119 before :132). On
every start it does six F_FULLFSYNCs. On a new root it also writes the 64 MiB ballast. On a loaded machine this delays
the first window by seconds. This is worth a separate look, for example opening the window first or growing the
ballast after start. I did not change it.

## Change (PR #2150)

- `core/tests/all_layers_integration_test.cpp`: the wait is bounded by `boot::LaunchOptions{}.deadline_ms` (the
  launcher's bound for this same event) and stops at once if `core run` ends (`proc.poll`). The failure detail is
  described above. On success it prints the time to the mark. If core had ended, the test skips the control and wait
  checks.
- `core/tests/CMakeLists.txt`: TIMEOUT goes from 60 to 120, so the test's own check fires first.
- Core's behaviour is unchanged, so no TLA+ change. CoreBoot.tla already models the deadline abstractly: a sound core
  marks, and the launcher may cut it at the deadline.

## Not confirmed

- How the delay splits between exec of the new binary (macOS first-launch assessment of a fresh file) and
  survival-storage F_FULLFSYNC. The failure line now shows that split.
- When this was written the fix had not been compiled or run: builds and tests run on the fleet's benches and in CI, not on the machine it was written on. CI must show the test green on
  `core (macos)` and `v2-unified (macos-arm64)` several times, and green on Linux and Windows.
