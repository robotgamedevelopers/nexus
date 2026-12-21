# Nexus v2 core verification

The core work set in [roadmap.sexp](roadmap.sexp) contains twelve tasks. Nine are marked done. The count includes eight of the nine numbered layers and the rescue terminal split. It gives each task equal weight. The application and full desktop have separate acceptance criteria.

## December 21 regression comparison

On the same Linux host, two fresh Release builds used the same six test source files from `7547db6b8`. The first build used the earlier production code at `91e5bb867`. The second used the candidate at `7547db6b8`. Two of seven test targets passed before the changes. All seven passed afterward.

| Check | Earlier build | Candidate |
| --- | --- | --- |
| Process ownership after another waiter reaped a child | Failed | Passed |
| Retired child records and window state on rollback | Failed | Passed |
| Queued upgrade recovery and incomplete commands | Failed | Passed |
| Control client reconnect after a partial reply | Failed | Passed |
| Offline mutation while the daemon still holds the lock | Failed | Passed |
| Local connections | Passed | Passed |
| Supervisor child continuity with application peers | Passed | Passed |

Both revisions had the same nine completed roadmap tasks. Most of these fixes improve layers already marked done. The December 15 branch recorded eight completed tasks because it still listed the terminal split as pending. Commit `f562c9bb9` had moved that code on December 11.

The candidate also passed 53 standalone core tests and 204 selected unified tests on Linux. Those sets overlap. Twelve seeds each passed the supervisor, held-process and reaping trace generators. These runs did not include TLC model checking. The separate [v1 comparison](v2-v1-coverage.md#december-21-integrated-build) still has seven incomplete suites.

## What the integration tests establish

| Scenario | Evidence | Boundary |
| --- | --- | --- |
| Child exits after a stop deadline | The process and held tests observe eventual collection by PID and retry recording a lost process after a write failure. | A core restart still treats previously running children as lost. |
| Application swap and rollback | The supervisor functional test follows one child PID and ordered output through a failed candidate and a promotion. The survival test checks stdin closure, remaining output and exit status. | These use test application peers. |
| Driver handoff | The engine bridge test keeps one live driver through a change of engine instance. The driver tests check ownership, partial input and launch configuration. | The two engine instances share a parent process. |
| Interrupted upgrade | The daemon claims a queued build through probation. Its restart test keeps a later request pending. The store tests cover package collection and retired child records. | The test covers process restart. Power loss at the file rename remains untested. |
| Desktop reconnect | The desktop test runs scripted Claude and Codex processes and checks persisted replies after a server restart. The [travel tests](../gateway/README.md) interrupt a single HTTPS connection after acceptance. | The remote text path uses loopback and a synthetic provider. |

## Remaining core work

1. Verify the paired travel route with Studio and a remote client on an intermittent connection. Finish the Mac client path. Confirm that hidden peer traffic stays off the wire during streaming and reconnect.
2. Complete the restored-state link safeguard tracked in the core work set.
3. Verify named-pipe control, rollback and the ConPTY rescue shell on a native Windows host. The Windows shell test requires computed output, the expected working directory and a clean exit. The held-child swap fixture still needs a Windows equivalent.

## Application upgrade acceptance

Start a real driver under a single long-lived owner. Send a prompt and pause output at a known boundary. Transfer the store writer and each required process descriptor exactly once. Confirm that a passing candidate, then a deliberately rejected candidate, preserve the driver PID, prompt count, ordered response, active session and unsent draft. Repeat with a delayed exit during rollback. Confirm that the old reader stops before the new reader starts and only the active owner receives the exit.

The production handover currently transfers cursor state. Releasing the old engine's store lock and retaining multiple descriptor slots are prerequisites. A same-parent test cannot demonstrate a live upgrade across independent application processes. Keep the live switch disabled until the [desktop checks](v2-desktop-acceptance.md) and upgrade scenario pass.
