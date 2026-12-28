# Nexus v2 core verification

The core work set in [roadmap.sexp](roadmap.sexp) contains twelve tasks. Eleven are marked done (91.7%). The count includes eight of the nine numbered layers, the rescue terminal split, Windows rescue and the link startup safeguard. It gives each task equal weight. The application and full desktop have separate acceptance criteria.

Two of the eleven carry open work. Layer 5 (held processes) is not wired into the application: the engine opens its own `core::held::Manager` with an empty table ([`app/engine/engine.cpp`](../app/engine/engine.cpp), the `held_mgr_` setup) and nothing sends a process request to core, so an AI's driver does not outlive an application swap. Layer 8 (window) no longer lets a broken application crash core with SIGBUS (#1370 reads its shared memory with `pread`), but on Linux the window is a bare surface with no toplevel and no input (`core.md` H10, partly fixed, in the [review status](design/v2-review-status.md)). Windows handle passing no longer closes a handle in an unrelated process (`core.md` H13, fixed by #1361). Layer 4 (connection) is the one task still in progress.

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

Both revisions had the same nine completed roadmap tasks at the time, before the Windows rescue and link-salt tasks closed. Most of these fixes improve layers already marked done. The December 15 branch recorded eight completed tasks because it still listed the terminal split as pending. Commit `f562c9bb9` had moved that code on December 11.

The candidate `7547db6b8` also passed 53 standalone core tests and 204 selected unified tests on Linux. Those sets overlap. Twelve seeds each passed the supervisor, held-process and reaping trace generators. These runs did not include TLC model checking. The [v1 comparison](v2-v1-coverage.md#the-v1-parity-suites-today) tracks the later application work separately.

## Windows rescue and travel updates

The native Windows [Clang](https://github.com/robotgamedevelopers/nexus/actions/runs/50839316280/job/156906956364) and [MSVC](https://github.com/robotgamedevelopers/nexus/actions/runs/50839316280/job/156906956490) jobs both passed at `70693cd69`. A child inherited a pipe that still identified its creator. The supervisor now binds the pipe to the spawned process before receiving a display handle. The rescue shell opens a private ConPTY and keeps the daemon lifeline separate. The tests require a control reply from the running daemon, record reset, swap and rollback, a held child receiving its wake from the new build, and command output from the shell in the intended directory. This closes the tenth task.

The combined Linux build recorded with `8264e573a` passed 204 selected tests and the 10,000-seed sync run. The gateway passed seven race tests. The separate [travel runner](../tests/travel/run.py) ran the one-socket interruption twice. Both runs used a synthetic driver. The Mac bundle has a terminal entry point for paired text. Testing a real trip still requires a second machine and an approved test server.

## What the integration tests establish

| Scenario | Evidence | Boundary |
| --- | --- | --- |
| Child exits after a stop deadline | The process and held tests observe eventual collection by PID and retry recording a lost process after a write failure. | A core restart still treats previously running children as lost. |
| Application swap and rollback | The supervisor functional test follows one child PID and ordered output through a failed candidate and a promotion. The survival test checks stdin closure, remaining output and exit status. | These use test application peers. |
| Driver handoff | The engine bridge test keeps one live driver through a change of engine instance. The driver tests check ownership, partial input and launch configuration. | The two engine instances share a parent process. |
| Interrupted upgrade | The daemon claims a queued build through probation. Its restart test keeps a later request pending. The store tests cover package collection and retired child records. | The test covers process restart. Power loss at the file rename remains untested. |
| Desktop reconnect | The desktop test runs scripted Claude and Codex processes and checks persisted replies after a server restart. The [travel tests](../gateway/README.md) interrupt a single HTTPS connection after acceptance. | The remote text path uses loopback and a synthetic provider. |

## Restored connection records and application handover

The Link protocol 3 client and server must be upgraded together: a peer of protocol 2 (`v2.0.0-core.1`) sees a timeout. Each cipher obtains a fresh 16-byte session id from the operating system at startup and seals under a key made from the pairing key and that id (HKDF-SHA256). The ordered direction and sequence occupy the following eight bytes. The packet uses the existing OCB session wrapper. The gateway treats the whole packet as opaque.

The adjacent `.highwater` record stores the last send counter and receive floor. Opening an older, single-file installation creates the second record. After restoring just one file, the next open recovers the higher value of each counter independently. The test also interrupts the second write, reopens the pair and checks that the next counter advances. **After a full directory restore, pair again with a fresh key.** Neither local record can detect a simultaneous rewind of both. The session id supplements durable counters and cannot recover a missing receive history.

The Linux build at `b672e50fc` passed 53 standalone core tests on Hetzner and 205 selected unified tests on Vision. The two sets overlap. The supervisor tests cover a server refusal before draining the window and recovery of last-good state after a terminal drain followed by a failed save, launch, child handoff or probation. These use simulated failures. The engine tests exercise the writer lock and the busy-driver refusal. The production transfer still defers upgrades while a driver is live.

## Remaining core work

Verify the paired route between Studio and a remote Mac desktop on an intermittent connection. Exercise a Tailscale restart without reloading the window and confirm hidden peer traffic stays off the wire. The DirectUDP and HTTPS trials each use one machine, a synthetic provider, a single submission and an independent read after reconnect. The UDP trial changes the source port during the outage. The HTTPS trial forces one connection. Neither exercises live Tailscale or satellite service.

## Application upgrade acceptance

Start a real driver under a single long-lived owner. Send a prompt and pause output at a known boundary. Transfer the store writer and each required process descriptor exactly once. Confirm that a passing candidate, then a deliberately rejected candidate, preserve the driver PID, prompt count, ordered response, active session and unsent draft. Repeat with a delayed exit during rollback. Confirm that the old reader stops before the new reader starts and only the active owner receives the exit.

The replacement defers opening the store until handover. The application host can keep multiple descriptor slots per child. The production engine still needs to transfer active driver ownership and prove rollback across the two processes. A same-parent test cannot demonstrate a live upgrade across independent application processes. Keep the live switch disabled until the [desktop checks](v2-desktop-acceptance.md) and upgrade scenario pass.
