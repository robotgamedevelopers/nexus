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

1. Ends the driver's own group, as before.
2. Sends SIGTERM to the group of each background job (`planEnd`). A job is a process seen, at any look, leading a
   group of its own with its parent the driver or in the driver's group: the harness's shells and Monitors. A shell
   starts in the driver's group and leaves it (`setsid`) a moment later; one seen in that moment is a job from the
   next look that sees it lead its group (the model's `Lead`; the witness `WDriverEndFirstSight.cfg` puts back the
   first look's verdict kept for good, and shows the shell running on after the driver). Nothing
   else in the tree is signalled.
3. Never signals nexus's own program (`nexus`, `nexus`, `nexus-server`) or anything below it. An AI that runs
   `nexus install --interrupt` or a stop from its shell is ending its own driver, and that command must outlive it. A
   job group that holds one is ended member by member around it.
4. Never signals a program that left its job's group (`setsid`): a daemon, an ssh ControlMaster, a build server that
   other AIs may share. A `nohup` program stays in its job's group and ends with it.
5. After `Timing::termGrace`, sends SIGKILL to what it signalled that still runs, by pid and start time
   (`Drivers::sweep`). The server counts as alive until the sweep is done, so a stopping server waits for it.
6. Logs one line per driver: `driver P ended: 3 processes: zsh (2), sleep of its background jobs ended with it
   (SIGTERM, then SIGKILL after N ms)`, or `no background job it started was still running`.

The model's `Spared` invariant states rules 3 and 4; the witness `WDriverEndWholeTree.cfg` puts back the end of the
whole tree and shows that command killed.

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

The SDK's `background_tasks_changed` (`SDKBackgroundTasksChangedMessage`) is the authority on what runs. It carries
every live background task, and the driver replaces its set with it. A task whose `task_notification` was missed
leaves the count when the level leaves it out, so it never holds the AI working or a drain open. A task in the level
whose `task_started` was missed is counted.

The drain stays bounded as it was. After `kDrainMs` (10 minutes) it is withdrawn and the server serves on; work is
never cut to finish a handover (the [handover model](../models/handover/Handover.tla), `NeverCutsWork`). Only `--interrupt` ends running work.

An install that had to stop work after the grace (`--interrupt`) now says so. It no longer prints the quiet-point line.

## The pip shows waiting

An AI waiting on work it started shows the working pip, never the grey stopped one. The pip glows while the driver
reports any live background job: a shell, an agent, a Monitor, or any other local waiter (`Supervisor::activity`, the
child-agents count).

Remote work stays visible only while the AI keeps a local waiter for it, such as a Monitor or a background shell that
polls. nexus tracks nothing remote.

## Memory is carried

An AI's memory directory is named to every driver by `--memory-dir` (`src/server/home.cpp`, `aiMemoryDir`). It is the
same directory after a driver restart and under a new build's server over the same store, both for nexus's own place
and for one set in ais.json. `tests/server/driver_jobs_test.cpp` (`memoryIsTheSameAcrossRestarts`) holds this.

## Restarting an AI's driver

A driver reads the drivers file, its launcher's profile and the grants in that profile's `config.json` (a new
`git_hosts` route, say) when it starts, so a change to them reaches an AI at its driver's next launch. The person
causes that launch with `/restart` typed in the AI's tab (the owner, live, 2026-12-11: "I have no way to restart
tabs." / "Maybe there should be a new slash command /restart"); an admin AI, or a shell with no window, with
`nexus-server restart-ai <ai>` (exit 0 restarted, 1 not, 2 wrong arguments). Both are `Drivers::restartAI`, and reach
only that AI: every live session of it, never another AI's. `/restart window` restarts the window itself.

It never cuts work, and it never asks: the server decides against what runs when it gets the command, and answers in
the session, in one line, what it did or why not (all of the AI's sessions or none):

- **idle** (a driver alive, nothing running): the driver is ended quietly, as an account change ends one (never a
  failed start, nothing in the transcript), and started again at once, with nothing to send, resuming the same harness
  session (`--resume`) on the files as they are now. Nothing is sent to the AI, so no turn opens and nothing is spent.
  The log says who asked; `who <name>`'s last driver end says `ended by the person's restart`.
- **mid-turn**, or with **child agents or background programs** running, or the harness's own work (busy), or prompts
  or a continuation waiting: refused, naming what runs (`a turn is open`, `2 child agents or background programs
  run`), and nothing changes. The person lets the work finish, or stops it with `/stop`, then types `/restart` again.
  Refusing rather than asking: the window's view of what runs may be behind the server's, and a question answered on
  it could cut work that started since; the refusal is decided on the server's state, and `/stop` then `/restart` is
  the explicit way to end work first.
- **down** (no driver alive: failed starts held back, a failed driver, a turn that ended in an error), nothing
  waiting: the hold lifts and the failure clears, as an admin's start clears them, and the driver starts at once.
  Held for a sign-in or a missing login: refused, saying only the person's sign-in mends it; out of credits, a model
  limit waiting for the person's choice, no driver in the drivers file, its place on another machine, its AI not in
  ais.json, or the server stopping: refused, saying which.
- **stopped** (the person's stop): its driver was ended at the stop, so there is nothing to restart; the answer says
  its next prompt starts one, which reads the files then. If its driver is still alive and quiet it is restarted as
  idle is, and it stays stopped: the new driver opens no turn.
- **no driver** and nothing down: nothing to restart; its next prompt starts one on the files as they are then.

The model is `models/Supervisor.tla` (`PersonRestart`, `RestartQuiet`, `rl`; `RestartNeverCutsWork`,
`RestartOwedOnlyByStart`, `RestartRelaunches`), checked on `MCSupervisorRestartAI.cfg` (nightly), with the reversed
witnesses `WSupRestartCutsWork` (a restart taken mid-turn cuts the turn) and `WSupRestartNeverStarts` (the owed driver
is never started), and bound to the code by the supervisor's trace walk with `--restarts` (`restart-ai` steps; a
restart asked where it is refused must change nothing). A swap waits while a restart's start is owed
(`Drivers::swappable`).

## Why a driver is down, and starting it again

An AI whose driver is down says why, to every friend that asks (`nexus_bus_status who`; rough edge re-8ef092a8,
2026-12-04: Stella showed `driver down since 2026-12-04T00:27:40Z` and nothing more, and no AI could act on it). The
offline line is `driver down since <UTC>: <reason>`, the supervisor's reason now (`Supervisor::downWhy`):

- its account needs a sign-in, naming it, which only the person can give (the driver said its harness had no login);
- nexus stopped starting its driver after N failed starts, with the last cause;
- its driver failed, with the cause (it ended by itself, broke the protocol or missed a deadline, and its recoveries
  are spent);
- its last turn ended in an error, with the cause;
- it waits for the person's choice after a model limit; no driver is configured; its place is on another machine; its
  AI is not in ais.json.

Out of credits is not down: the line is `out of credits, back <time>`. `who <name>` adds `last driver end`: the last
driver's exit as the host said it (`exited with status 0`, `killed by signal 9`) and the server's reason for it
(`its harness had no login it can use`, `retired at idle for a new build`, `retired at idle to renew its account's
login`, `ended at idle to recover the session`, `ended by the person's restart, to start again on the files as they are
now`, `nexus-server stopped`, `it ended by itself, with nobody ending it`, or
the failure that made nexus end it). Both are in the server's memory: a restart or a swap starts with none, and the
log keeps every end (`driver P exited with status S`).

An AI with fleet admin (ais.json `"admin": true`, not limited) can ask nexus to start another AI's driver again:
`nexus_bus_status` with `action` `start` and `name` (`Drivers::adminStart`). No new program: the server does it, and
logs each ask. For each session of that AI on this server:

- held for a sign-in, or on an account nexus knows is signed out: nothing is started and no login is asked. The answer
  says only the person can sign in, and how (the sign-in card in the AI's tab, or `nexus-server config sign-in
  <account>`). A start never brings a sign-in card (`AdminNeverPastSignIn`; the hold for a sign-in is
  `Supervisor::signInHeld`, carried across a swap).
- down for a reason a start mends (failed starts, a failed driver, a turn that ended in an error): the hold lifts as a
  sign-in lifts it and the failure clears as a recovery clears it. What waits goes on, so a driver starts for it; with
  nothing waiting the AI shows idle, and its next prompt or message starts its driver (`AdminStartMends`). Its next
  send begins with one line saying who started it and why it was down.
- down for another reason: the answer says what mends it (ais.json or the drivers file, its place, or the person's
  choice of a model).
- not down: nothing to start. Out of credits, nothing is sent to its account before the reset.

The model is `models/Supervisor.tla` (`AdminStart`, `sh`, `AdminNeverPastSignIn`, `AdminStartMends`,
`SignInHeldIsHeld`), checked on `MCSupervisorAdminStart.cfg`, with the reversed witness `WSupAdminPastSignIn.cfg` (a
start that lifts a hold for a sign-in, and so starts a driver that asks for a login), and bound to the code by the
supervisor's trace walk, whose admin starts are its `admin` steps.

