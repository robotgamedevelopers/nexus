# Nexus v2 core verification

The core work set in [roadmap.sexp](roadmap.sexp) contains twelve tasks. Nine are marked done. The count includes eight of the nine numbered layers and the rescue terminal split. It gives each task equal weight. The application and full desktop have separate acceptance criteria.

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
3. Verify Windows named-pipe control on a native host. Complete the ConPTY rescue terminal and replace the POSIX-only held-child fixture with a Windows fixture.

## Application upgrade acceptance

Start a real driver under a single long-lived owner. Send a prompt and pause output at a known boundary. Transfer the store writer and each required process descriptor exactly once. Confirm that a passing candidate, then a deliberately rejected candidate, preserve the driver PID, prompt count, ordered response, active session and unsent draft. Repeat with a delayed exit during rollback. Confirm that the old reader stops before the new reader starts and only the active owner receives the exit.

The production handover currently transfers cursor state. Releasing the old engine's store lock and retaining multiple descriptor slots are prerequisites. A same-parent test cannot demonstrate a live upgrade across independent application processes. Keep the live switch disabled until the [desktop checks](v2-desktop-acceptance.md) and upgrade scenario pass.
