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

If any of those processes were background jobs, the window gets a notice. The AI's next prompt also begins with a
multi-line notice block (`[nexus: notice ended-work-<n>...]`, up to 16 lines kept in the store's `0xAE` tag across
restarts until confirmed, [docs/coming-back.md](coming-back.md)), so it can start again whatever it still needs.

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
login`, `ended at idle to recover the session`, `nexus-server stopped`, `it ended by itself, with nobody ending it`, or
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
- on an account with `0%` credits left (`zeroQuotaWindow`): nothing is started (`has 0% credits left (...), so <name>
  was not started: switch its account or wait for its credits to reset`), and the attempt is logged.
- not down: nothing to start. Out of credits, nothing is sent to its account before the reset.

The model is `models/Supervisor.tla` (`AdminStart`, `sh`, `AdminNeverPastSignIn`, `AdminStartMends`,
`SignInHeldIsHeld`), checked on `MCSupervisorAdminStart.cfg`, with the reversed witness `WSupAdminPastSignIn.cfg` (a
start that lifts a hold for a sign-in, and so starts a driver that asks for a login), and bound to the code by the
supervisor's trace walk, whose admin starts are its `admin` steps.

## A stalled turn, and restarting an AI

A turn can wedge with its driver alive: rough edge re-f0f12c10, 2026-12-18, Aurora's turn stopped answering at
05:01Z and the messages sent to her piled up unconsumed for more than two hours while nexus showed her working. The
driver had not ended, so `start` (which mends only a driver that is down) had nothing to do, and nexus's kill guard
rightly refuses any AI's kill of a nexus process.

**Stalled.** A turn is stalled when it has been open for `turn_stall_ms` (20 minutes) with no output of any kind from
its driver (no text, no tool call, nexus's own tools included, no child agent coming or going, no work of its harness's,
no turn end) while `turn_stall_messages` (2) or more messages were delivered into it since its last output and none was
answered (`src/server/turn_stall.h`; both limits are `server_limits` keys, `docs/policy.md`). What a driver says by
itself of what it was given (its queue) or of its account (quota, usage) is not output: a wedged harness's driver still
says those. The prompt that opened the turn is not counted. `nexus_bus_status who` then shows the AI `stalled` in place
of `working`, with `for Ns` since its last output, `quiet since <UTC>` and `unconsumed <N>`; each AI with fleet admin is
told at once, woken for it when it is not working (friend-status kind `stalled`, which it may turn off), and told again
when it is no longer stalled; the server log says both. Nothing is ended for it: a stall is only shown. The watch is in
the server's memory: a server that starts again watches afresh. The model is `models/Supervisor.tla` (`stall`,
`StallTruthful`), checked on `MCSupervisorStall.cfg`, with the reversed witness `WSupStallWithoutMessages.cfg` (a
detector that marks a turn stalled on silence alone).

**Stalled, held.** A turn is stalled too when its harness takes in nothing written into it while its driver talks on:
`turn_stall_messages` or more messages written into the open turn that the harness has not taken in (the driver's
queue still names them, or has never named them), the oldest written `turn_stall_ms` ago or more, whatever the driver
said meanwhile. Rough edge re-ad3be78a, 2026-12-18: Emma's Antigravity received a `session/prompt` at 20:44:00Z and
never ran it (its log has no "Sending user message" for it, and the prompt before it was never answered), so her
driver, which writes one prompt at a time into that harness, held every message after it while she kept working and
sending. At 21:33:40Z her turn held 64 (the most a turn holds untaken), and every later message was given for her next
turn, which her 130 sub-agents kept from coming. `who` shows such an AI `stalled` with `not taken in since <UTC>` (when
the oldest was written) and `unconsumed <N>` (how many are held), the admin is told that the harness has taken in none
of them, and the log says `its harness has not taken in N message(s) written into it`. Output does not clear it; the
harness taking them in does. In the model, `StallHeld` and `TakeIn`, with the reversed witnesses `WSupStallIgnoresHeld`
(the detector of silence alone, which never shows it) and `WSupStallHeldReached`.

**Restart.** An AI with fleet admin can restart another AI: `nexus_bus_status` with `action` `restart` and `name`
(`Drivers::adminRestart`). It is the person's stop, by the same path (a Stop action through `Hub::apply`, the blank
slate `Hub::blankSlate` that Command-Escape, `/stop`, `/stop all` and `nexus-server stop-turn` take; the window's
`/restart` restarts only the window): every turn, child agent and background program of the AI is stopped, its harness
ended at its first idle point (a wedged one at the stop's deadline, `stop_ms`), its queued prompts, self-wakes and
declarations dropped, and the messages other AIs sent it kept. Then its stop is ended, so those messages go to a fresh
driver, which resumes the same conversation; an AI the person had stopped stays stopped until the person prompts it.
The answer says, per session, what is ended (the turn, the child agents by label, the driver and its background
programs, the queued prompts dropped, the messages kept); the server log has it with who asked; and the AI's next send
opens with its notice of ended work, whose first line says who restarted it, when, and what was ended, followed by each
background program by name. Refused for an AI without fleet admin, for an AI not in this nexus, and for the asking AI
itself (a restart stops every session of it, this turn included, so the answer would be cut: the person's `/stop` or
another admin restarts it).
