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
`holdsWork` in `driver_jobs.h`). The person's own `/stop` and `/restart` do not: they are asked for, and end what runs
(below, "Restarting an AI's driver"); what ended is told to the AI as ever. They wait within the existing grace, which is not raised. A driver is quiet only with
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
`nexus-server restart-ai <ai>`, which prints the same answer and then waits up to 90 s, the limit it names, for the
start's result (exit 0 once the driver said hello, 1 when the start failed or the wait ran out, 2 for wrong
arguments). Both are
`Drivers::restartAI`, and reach only that AI: every live session of it, never another AI's. `/restart window`
restarts the window itself.

It always restarts, it takes priority, and it means what it says (the owner, 2026-12-11: "Restart should restart. It
takes priority.", "Just. Restart.", "both should clear everything", "It's fair to say you should probably implicitly
/stop before you restart.", "These are intentionally destructive commands. They mean what they say."): there is no
refusal, no question and no soft mode. It is the person's stop first, the very same code (`Hub::blankSlate`, and
`Supervisor::blankStep` in each session), then a fresh driver, resuming the same harness session (`--resume`) on the
files as they are now. It answers in the session, in one line, what it did.

**What the stop clears, the restart clears**: every turn of the AI is stopped at the harness, its child agents and
background programs with it; the prompts queued and the prompts sent to the server and not yet read are dropped; the
person's words written into a turn and never taken in are dropped; the AI's own wakes and timers are cancelled, and a
wake its harness held; its ledger declarations are dropped; the harness's own tasks and timers end with its process.
Another AI's message waiting for it is dropped too, never silently: its sender gets a delivery note and `nexus_bus_status
delivery <id>` says `DROPPED`, so it can send it again (`Hub::dropMail`; the owner, 2026-12-11, "a queued prompt AND a
queued bus message are both gone after /restart"). The window's own are untouched: a
bubble held in the tab (typed, not sent) and every draft stay, as AGENTS.md's locked rules keep them (only the
person's send or Command-Delete takes a held bubble). What the window was still sending to that AI goes, as `/stop`
cancels it: a prompt whose attachments are uploading and the commands queued behind it (`FrameHost::cancelUploads`,
run by `/restart` as by `/stop`, `/stop all` and Command-Escape), so nothing typed before the restart reaches the fresh
driver after it. The window sends the restart at once, never behind an upload, through the stop's own sender
(`FrameHost::sendStop`), so the next Enter is stamped with the AI's next stop generation, as after `/stop`: the
restart's blank slate advances it (`Hub::blankSlate`), and a prompt composed before the restart, in this window or
another, is refused as stale. The restart itself carries no generation and is never refused. The restart is the
server's.

**Never refused by the window's rules**: `/stop`, `/stop all` and `/restart` typed exactly (whitespace aside) in an AI's
tab, and Command-Escape, are acted on natively before the client policy is asked (`nativeCommand` in `src/view.cpp`,
`lockStopKey` in `src/window_app.cpp`), so client rules (a bundle the server pushed included) that answer them with a
notice, nothing or a send to the AI, or that fail, cannot turn them into a prompt or into nothing
(`stopAndRestartOutrunThePolicy`). `/restart window` is the window's own and stays the policy's.

**After it**: the person's own `/restart` ends a stop, as their prompt does, so the AI is ready for their next
prompt, at rest with nothing queued and nothing of another AI's left to open a turn. `nexus-server restart-ai` (an admin AI's or a shell's) of an AI the person had stopped
clears and restarts the same way, and leaves it stopped: grey, nothing released until the person's prompt ("stay
stopped."); of one not stopped, it leaves it ready too.

- **idle**: the driver is ended and started again at once, with nothing to send: no turn opens and nothing is spent.
- **idle with no driver yet** (since the server started or a swap): a supervisor is made for the session and the
  driver starts.
- **mid-turn**: the turn is stopped as `/stop` stops it, and once its done comes the driver is ended and started
  again. A driver that does not end the turn by the stop's deadline, or exits first, is ended for the restart, never
  shown as a crash and owed no recovery: the turn is cut with the restart named, its text kept. Another AI's message
  written into that turn and never taken in is dropped with it, however the turn ends, and its sender is told
  DROPPED.
- **down, or held**: failed starts held back, a failed driver, a turn that ended in an error, a hold for a sign-in or a
  missing login: every hold on starting lifts and the driver starts. A start that then fails (a login still missing,
  say) fails as any start does, and says so. Only the person's own `/restart` lifts a hold for a sign-in: nothing but
  the person brings a sign-in card (rough edge re-8ef092a8). `nexus-server restart-ai` keeps that hold: what runs
  still ends, and the line says the start failed because only the person's sign-in mends it (`AdminNeverPastSignIn`,
  its exemption for the person's restart alone).
- **out of credits** with a reset ahead: the driver starts, and the credits' hold stays on everything outbound: the new
  driver is sent nothing before the reset (`OutOfCredits.tla` `RestartAIWith`, witness `WCreditsRestartSends`). The
  person's own prompt lifts the hold, as ever. A hold for a sign-in held with it always wins: `nexus-server
  restart-ai` starts no driver past the two (`Supervisor.tla` `ch`, `PastCredits`, `AdminNeverPastSignIn`, witness
  `WSupRestartPastSignIn`), and the credits coming back lift only the credits' hold.
- **a model-limit choice pending**: the driver starts, and what waits for the choice stays held until the person
  chooses.
- **no driver can start**: the AI is not in ais.json, the drivers file gives it no driver, its place is on another
  machine (nexus has no path to start a driver on that machine from here), or the server is stopping. What runs still
  ends, and the line says the start failed, with the cause. This is a failed start, never a refusal.

A restart is carried out once its answer is in the session, in the same call as the blank slate before it and before
anything else is applied, whatever runs then, so one accepted always happens, and a prompt or message sent right after
it waits for the new driver rather than being dropped by the restart's own stop (review of d61e2697: it was taken at the
session's next serve, and what landed between the two was dropped). Its driver line is read again from the drivers
file first, and the answer reads the files as they are now. `nexus-server restart-ai` of an AI with no session here
still clears what it left (its self-wakes, its declarations, messages held for it), and says the start failed. A start it owes that can no longer be given once the old driver has gone (the AI taken out of ais.json,
its place moved, the driver that ended said it has no login) is dropped and said in the session as a failed start,
never left waiting. If the server stops mid-restart, the next server sends no "Please continue" for the turn the
restart stopped, nor for child agents the restart was ending. The log says who asked; `who <name>`'s last driver end
says `ended by the person's restart`. A swap waits while a restart's stop or start is owed (`Drivers::swappable`).

The model is `models/Supervisor.tla` (`PersonRestart`, `BlankStop`, `RelaunchedBy`, `CanStart`, `rl`, `re`, `rf`, `rp`;
`RestartLeavesBlankSlate`, `RestartStartsUnlessItCannot`, `RestartOwedOnlyByStart`, `RestartRelaunches`,
`RestartExitNoCrash`), checked on `MCSupervisorRestartAI.cfg` (with fairness), `MCSupervisorRestartAILimits.cfg` and
`MCSupervisorRestartAILimitsLive.cfg` (among usage and model limits) and `MCSupervisorRestartAICredits.cfg` (with
the credits' hold and a sign-in's together), nightly, with the reversed witnesses
`WSupRestartPastSignIn` (a restart's start past a sign-in's hold held with the credits'),
`WSupRestartKeepsQueue` (a restart that keeps a queued prompt), `WSupRestartNeverStarts` (the owed driver is never
started) and `WSupRestartExitCrash` (an exit during the restart's stop shown as a crash), and bound to the code by the
supervisor's trace walk with `--restarts` (`restart-ai` steps, the person's or an admin's, in every state). The stop's
mark and the blank slate across the AI's sessions are `models/StopGrey.tla`'s (`RestartBy`, `RestartLeavesBlankSlate`,
`RestartAiKeepsTheStop`, `PersonsRestartIsReady`; `StopGreyRestart.cfg` and `StopGreyRestartLive.cfg`, nightly), with
the witnesses `WStopGreyRestartKeepsQueue` (a restart that keeps the queue) and `WStopGreyAdminRestartReleases`
(`restart-ai` ending the person's stop).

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

