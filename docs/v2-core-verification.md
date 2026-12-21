# Nexus v2 core verification

All **12 of 12 core implementation tasks (100%)** in [roadmap.sexp](roadmap.sexp) are complete. The checklist covers the nine numbered layers, the rescue terminal split, Windows rescue and the link startup safeguard. The December 21 completion decision counts implemented code and tracks field verification separately. The application and full desktop have separate acceptance criteria.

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

The candidate also passed 53 standalone core tests and 204 selected unified tests on Linux. Those sets overlap. Twelve seeds each passed the supervisor, held-process and reaping trace generators. These runs did not include TLC model checking. The [v1 comparison](v2-v1-coverage.md#december-21-integrated-build) tracks the later application work separately.

## Windows rescue and travel updates

The native Windows [Clang](https://github.com/robotgamedevelopers/nexus/actions/runs/50839316280/job/156906956364) and [MSVC](https://github.com/robotgamedevelopers/nexus/actions/runs/50839316280/job/156906956490) jobs both passed at `70693cd69`. A child inherited a pipe that still identified its creator. The supervisor now binds the pipe to the spawned process before receiving a display handle. The rescue shell opens a private ConPTY and keeps the daemon lifeline separate. The tests require a control reply from the running daemon, record reset, swap and rollback, a held child receiving its wake from the new build, and command output from the shell in the intended directory. This closes the tenth task.

The combined Linux build passed 204 selected tests and the 10,000-seed sync run. The gateway passed seven race tests. The separate [travel runner](../tests/travel/run.py) ran the one-socket interruption twice. Both runs used a synthetic driver. The Mac bundle has a terminal entry point for paired text. Testing a real trip still requires a second machine and an approved test server.

## What the integration tests establish

| Scenario | Evidence | Boundary |
| --- | --- | --- |
| Child exits after a stop deadline | The process and held tests observe eventual collection by PID and retry recording a lost process after a write failure. | A core restart still treats previously running children as lost. |
| Application swap and rollback | The supervisor functional test follows one child PID and ordered output through a failed candidate and a promotion. The survival test checks stdin closure, remaining output and exit status. | These use test application peers. |
| Driver handoff | The engine bridge test keeps one live driver through a change of engine instance. The driver tests check ownership, partial input and launch configuration. | The two engine instances share a parent process. |
| Interrupted upgrade | The daemon claims a queued build through probation. Its restart test keeps a later request pending. The store tests cover package collection and retired child records. | The test covers process restart. Power loss at the file rename remains untested. |
| Desktop reconnect | The desktop test runs scripted Claude and Codex processes and checks persisted replies after a server restart. The [travel tests](../gateway/README.md) interrupt a single HTTPS connection after acceptance. | The remote text path uses loopback and a synthetic provider. |

## Restored connection records and application handover

The Link protocol 2 client and server must be upgraded together. Each cipher obtains a fresh four-byte prefix from the operating system at startup. The ordered direction and sequence still occupy the following eight bytes. The packet uses the existing OCB session wrapper. The gateway treats the whole packet as opaque.

The adjacent `.highwater` record stores the last send counter and receive floor. Opening an older, single-file installation creates the second record. After restoring just one file, the next open recovers the higher value of each counter independently. The test also interrupts the second write, reopens the pair and checks that the next counter advances. **After a full directory restore, pair again with a fresh key.** Neither local record can detect a simultaneous rewind of both. The random prefix supplements durable counters and cannot recover a missing receive history.

The Linux build at `b672e50fc` passed 53 standalone core tests on Hetzner and 205 selected unified tests on Vision. The two sets overlap. The supervisor tests cover a server refusal before draining the window and recovery of last-good state after a terminal drain followed by a failed save, launch, child handoff or probation. These use simulated failures. The engine tests exercise the writer lock and the busy-driver refusal. The production transfer still defers upgrades while a driver is live.

## Remote desktop verification

The desktop listener uses a separate pairing file and accepts prompts for one configured session. Nexus.app can render the remote window with the same presenter and input path as the local desktop. The [test instructions](../gateway/README.md#verify-locally) cover two interruption points.

* After a prompt starts streaming, the server listener closes. The synthetic driver finishes the reply while the listener is down. The same window reconnects to a new listener and displays the finished reply.
* Before submission, the test shuts down the client Tailscale node. It submits the prompt, discards traffic until the window detects the outage and starts the node again from its saved state. The server node stays up. Both nodes, control and relay run on one Linux machine.

Both tests require one submission and one reply, preserved focus, the selected tab and unsent drafts. The test inspects the transcript before rendering, switches to the full view to verify the synthetic peer exchange exists, then folds it again. Sync tests check the server output under backpressure. Vision passed 207 selected checks, including both scenarios. The strengthened test waits through the eight-second outage threshold. Both scenarios passed three consecutive runs after that change.

At `73842c1aa` the [unified workflow](https://github.com/robotgamedevelopers/nexus/actions/runs/50861528620) passed on macOS and both Linux compilers. The Mac job ran the packaged remote window against a local listener and checked the rendered frame. All ten core platform jobs and five sync jobs passed. The [v1 comparisons](v2-v1-coverage.md#december-21-integrated-build) measure application compatibility separately.

## Field verification for the desktop

Verify the [paired Studio to remote Mac route](v2-desktop-acceptance.md#persistent-remote-desktop) during an interruption and client Tailscale restart. The automated checks leave the physical route and satellite service unverified. The separate UDP and single-connection HTTPS travel tests use an independent text read after reconnect.

## Application upgrade acceptance

Start a real driver under a single long-lived owner. Send a prompt and pause output at a known boundary. Transfer the store writer and each required process descriptor exactly once. Confirm that a passing candidate, then a deliberately rejected candidate, preserve the driver PID, prompt count, ordered response, active session and unsent draft. Repeat with a delayed exit during rollback. Confirm that the old reader stops before the new reader starts and only the active owner receives the exit.

The replacement defers opening the store until handover. The application host can keep multiple descriptor slots per child. The production engine still needs to transfer active driver ownership and prove rollback across the two processes. A same-parent test cannot demonstrate a live upgrade across independent application processes. Keep the live switch disabled until the [desktop checks](v2-desktop-acceptance.md) and upgrade scenario pass.
