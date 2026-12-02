# Continuity across driver restarts

A driver ends for many reasons: a restart, an install, a retirement at idle, an account's login renewed, a crash, the
server stopping. Three rules keep an AI whole across that end. The model is `models/DriverEnd.tla`, bound to the code
by the trace walk `tests/server/driver_end_walk.cpp`.

## No ghosts: what a driver started ends with it

Claude Code starts each background shell and Monitor in a process group of its own. A signal to the driver's group
never reaches them, and when the harness is replaced or ends they are orphaned to init and keep running.

So the server follows each driver's process tree, not only its group (`src/server/driver_jobs.h`, `track`):

- It looks at the tree by parent pid every `kJobRefreshMs` (2 s), and again at every end it makes.
- It keeps each process it has seen, by pid and start time, while that process lives, even after the process is
  orphaned.

When the driver ends (`Drivers::endTree`), the server:

1. Sends SIGTERM to every tracked process and to every group one of them leads.
2. After `Timing::termGrace`, sends SIGKILL to whatever still runs (`Drivers::sweep`). The server counts as alive until
   the sweep is done, so a stopping server waits for it.
3. Logs one line per driver: `driver P ended: 3 processes: zsh (2), sleep it started ended with it (SIGTERM, then
   SIGKILL after N ms)`, or `no process it started was still running`.

If any of those processes were background jobs, the window gets a notice. The AI's next prompt also begins with one
line saying what was ended, so it can start again whatever it still needs.

**The limit.** A process started and orphaned between two looks, less than 2 s apart, is not seen. The same holds for a
driver that crashes before a look sees a new job. The Claude driver stops every task of a harness it replaces before
closing that harness, which covers the common case. The model states this as an assumption: `Orphan` and `Crash` act
only on what a look has seen.

## No silent kills: a quiet point waits for background work

A drain, an install's handover and a retirement at idle all wait for a quiet point (`Drivers::busy`, which is
`holdsWork` in `driver_jobs.h`). They wait within the existing grace, which is not raised. A driver is quiet only with
none of these:

- an open turn
- a starting driver
- background tasks running
- a busy harness

The Claude driver counts a background task from the SDK's `task_started` to its `task_notification`
(`drivers/claude/src/driver.ts`). Before 2026-12-02 it counted only tasks with `is_backgrounded: true`. The SDK sets
that field for `local_agent` and `local_bash` tasks only (`@anthropic-ai/claude-agent-sdk` 0.3.322, `sdk.d.ts`
`SDKTaskStartedMessage`, line 6520), so a Monitor was never counted and a quiet point could cut it. It now counts any
task other than a shell that comes without the field. An `ambient` task never counts.

An install that had to stop work after the grace (`--interrupt`) now says so. It no longer prints the quiet-point line.

## The pip shows waiting

An AI waiting on work it started shows the working pip, never the grey stopped one. The pip glows while the driver
reports any live background job: a shell, an agent, a Monitor, or any other local waiter (`Supervisor::activity`, the
child-agents count).

Remote work stays visible only while the AI keeps a local waiter for it, such as a Monitor or a background shell that
polls. Nexus tracks nothing remote.

## Memory is carried

An AI's memory directory is named to every driver by `--memory-dir` (`src/server/home.cpp`, `aiMemoryDir`). It is the
same directory after a driver restart and under a new build's server over the same store, both for nexus's own place
and for one set in ais.json. `tests/server/driver_jobs_test.cpp` (`memoryIsTheSameAcrossRestarts`) holds this.
