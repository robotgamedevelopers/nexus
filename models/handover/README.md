# models/handover: durable, resumable build handover

`Handover.tla` models layer 3 of replacing a running server with a placed build (`docs/roadmap.sexp`,
`takeover-handover`; `docs/builds.md` says what the code does, `src/server/handover.cpp` and `src/server/drain.cpp` are
the code). Layer 1 (`models/store/StoreLock.tla`) keeps at most one writer on the store; layer 2
(`models/placement/Placement.tla`) places immutable builds and switches `(current, previous)` in one rename. Layer 3
sits on top of both: one handover runs at a time under `handover/`'s exclusive `flock`, writes durable synced stage
records (`handover/state`) before acting, drains the running server's open turns up to its deadline, rolls back to
`previous` when a target build fails to reach `SERVING`, and resumes deterministically from what is on disk after any
cut. An upgrade never interrupts a working AI (`docs/roadmap.sexp`, `t-takeover-no-interrupt`): a draining server
exits only at a quiet point (no open turn, no starting driver, no background agent), withdraws the drain when work
outlasts its deadline, and the handover is then deferred, never cutting the work, unless the operator passed
`--interrupt`. Where the running build and the target both take a swap (`Swaps`), the handover asks the server to
*swap* instead (`docs/builds.md`, "The swap"): it execs the target in place, keeping its store lock, its drivers and
services and its login session, and the new image adopts them, so nothing running ends and nothing is shown as the
person's act. The quiet-point drain stays as the fallback for a target that takes no swap and a swap refused.

## What is modelled

`<server dir>/handover` (`hf`, `hfd`, `hdir`, `hdirD`, `hpend`, `lock`), `builds/active`'s `(cur, prev)` pair, and the
running server `srv` (`[b, draining, turn, agents, late]`, where `LegacyBuild = 9` stands for a server from before
`drain`).

Variables:

| variable | what it is |
|---|---|
| `pc`, `verb`, `tgt`, `rtgt`, `rprev`, `didOwn`, `wf` | each actor's next step (matching `Options::hook` in C++) and its command's locals; `verb` is `to`, `to!` (`--interrupt`) or `resume` |
| `lock` | holder of `handover/`'s exclusive `flock`, or `None` |
| `cur`, `prev` | `builds/active` current and previous build |
| `hf`, `hfd` | files in `handover/`, now and as last `fsync`'d |
| `hdir`, `hdirD`, `hpend` | directory entries in `handover/`, now, as last `fsync`'d, and pending changes since |
| `srv` | running server: `b` (`0` down, `1..3`, or `LegacyBuild`), `draining`, `turn` (open turn or starting driver), `agents` (a background agent runs), `late` (drain deadline passed; stays set after a withdrawal until the next `drain`), `to` (the build a swap was asked to, `0` none), `sent` (ghost: times the open turn's prompt was written to a driver) |
| `asPerson`, `orphan` | ghosts: something the person did not do was shown as theirs; a driver runs that no server holds |
| `failed` | each command's outcome: `TRUE` once it ended with neither its target nor its previous build serving |
| `stopMark` | `supervise/stopped`: `"none"`, `"person"` (a person's `nexus-server stop`) or `"handover"` (left by a handover's stop of an older server, or by the bug) |
| `ops`, `crashes`, `deaths`, `turns`, `stops` | bounds (`stops`: a person's `stop`, `PersonStop`, at most `MaxStops`) |

With `Agent = TRUE` a launchd agent whose job is `nexus-server supervise` runs the server (`src/server/launch_agent.h`),
and a third process, `Sup` (`"sup"`), is its supervisor: whenever the handover lock is free and `handover/state` is
left or no server runs (`SupStart`, `supervision.cpp` Check), it runs the steps of `handover resume`, forking the server
itself as the agent's own job. The commands (`Actors`) never fork then (`Forks`): a start is `launchctl kickstart`, so
`StartStep` and `StartRollback` release the lock to the supervisor and go to `"await"`, and `Await` waits, taking no
step, until `handover/state` is gone (then the command reports what serves, or, if it had resumed another's handover
first, takes the lock again and goes on with its own). `Agent = FALSE` is a machine with no agent, Linux, the agent's
own job, or an agent whose job is `serve` (it serves at once, while the command waits under the lock, as a fork does).

Actions, one per step of `Handover::Run` (`Options::hook`):

- lock and recovery setup: `Start`, `LockTry`, `LockGiveUp` (exit 4), `Settle` (`sync_dir("handover")`), `CleanOne`
  (`.state-*` removed), `Inspect` (resumes any unfinished `handover/state` first so `previous` is never overwritten by
  a broken build; otherwise checks target and running server), `Unlock`;
- stage transitions (`WriteState` through `.state-*` + `rename` -> `state`, then `SyncState` on `handover/`):
  `wswitch`/`sswitch` -> `Switch`, `wdrain`/`sdrain` -> `DrainStep` (asks) -> `DrainWait` (polls; on a withdrawal
  defers to `wrollback` or `clear`, or with `to!` stops), `wstart`/`sstart` -> `StartStep`,
  `wrollback`/`srollback` -> `RollbackSwitch` -> `StartRollback`, and `ClearState`/`SyncClear`; with `Agent`, `Await`
  and `SupStart`;
- server and environment: `TurnOpen`, `TurnEnd`, `AgentsStart`, `AgentsEnd`, `DrainLate`, `SrvDrainExit` (at a quiet
  point: `server/drain.h` `drainVerdict`), `Withdraw` (work still running past the deadline), `Die` (`SIGKILL`: OS
  lock released, disk unchanged), `Crash` (all processes end, server down, unsynced bytes/directory ops subsetted).
- the swap: `DrainStep` asks a `Swappable` server (its build and the target both in `Swaps`) to swap rather than drain, and
  `DrainWait` waits while it is asked; `SrvSwap` is the server carrying it out at the end of a round: the target adopts
  everything and serves (work kept), the swap is refused (the old build serves on and drains instead), or a broken
  target crashes once exec'd (work cut, as in a crash).

Properties:

| property | kind | what it says |
|---|---|---|
| `TypeOK` | invariant | all state variables stay in their domains |
| `OneHandover` | invariant | at most one actor is past `"lock"`, and that actor holds `lock` |
| `CurrentTested` | invariant | `cur` is always in `Tested` |
| `NeverServesBroken` | invariant | `srv.b` is never in `Broken` |
| `StateValid` | invariant | every `handover/state` on disk is whole, names a `Tested` target, and keeps a working rollback build (`(Tested \ Broken) \cup {0}`) |
| `IdleCurrentWorks` | invariant | whenever no handover is active and `~HasState`, `cur` is a working tested build |
| `DrainCutsOnlyLate` | action | a non-legacy server with an open turn stops for handover only once its drain deadline has passed |
| `StopOnlyLegacy` | action | a non-draining server stops without a crash only when it is `LegacyBuild`, or one whose drain was withdrawn that `--interrupt` stops |
| `NeverCutsWork` | action | a non-legacy server holding work (open turn, starting driver, background agent) is never stopped without a crash, except by an actor running `to!` (`--interrupt`); a person's `stop` (`PersonStop`) is exempt from this and from `StopOnlyLegacy` |
| `HandoverEnds` | temporal | every handover or resume begun returns to `"idle"` |
| `StartServes` | temporal | a command that reaches `"start"` (with a working target, or a previous build to roll back to) ends without `failed`: its target or its previous build serves. A command killed or cut by a crash does not fail; resume finishes it |
| `AlwaysRecoversToServing` | temporal | cut anywhere (`Die` or `Crash`, target working or broken, turn open or not), `handover resume` brings a working tested build to `SERVING`, clears `handover/state`, and leaves `cur = srv.b`, or work keeps running on the build serving (a deferral) |
| `ServingOrRestarting` | invariant | with `Agent`, whenever no command is mid-handover, some build serves or the supervisor will start one (`SupWants`): a stop's `supervise/stopped` never outlasts an unfinished `handover/state`, and only a person's stop leaves nothing serving |
| `SwapKeepsWork` | action | whenever the serving build changes with no stop between (only a swap does that), every open turn and background agent is still there |
| `PromptOnce` | invariant | the open turn's prompt is written to a driver once, across any swap |
| `NothingAsPerson` | invariant | nothing the handover does is shown in a conversation as the person's act, such as a `/model` |
| `NoOrphanDriver` | invariant | every driver running is held by the server: none is left beside a new one for its session |

`NeverCutsWork`, `DrainCutsOnlyLate` and `StopOnlyLegacy` exempt `SwapCrashed`: a target that crashes once exec'd ends the
process as a crash does. Placed builds carry test evidence; this is a broken build's path, not a deploy's.

## Instances

| config | what | when | result |
|---|---|---|---|
| `Handover.cfg` | two actors, builds `{1, 2, 3}`, tested `{1, 2}`, broken `{2}`, death + crash + one piece of work (a turn or background agents) | nightly | pass: 22,290 distinct states, 2 s on 4 workers |
| `HandoverTurnAndAgents.cfg` | as `Handover.cfg` with two pieces of work (`MaxTurns = 2`): a turn and background agents can be running at once when a handover starts | every pull request | pass: STATES distinct states, SECS s on 4 workers |
| `HandoverCutResume.cfg` | `a1` hands over (`to` or `to!`) to any build and may die or crash anywhere; `a2` runs `resume` (`AlwaysRecoversToServing`) | nightly | pass: 2,624 distinct states, 1 s on 4 workers |
| `HandoverLegacy.cfg` | starts from `LegacyBuild` serving with open turns, death and crash | nightly | pass: 2,408 distinct states, 1 s on 4 workers |
| `HandoverAgent.cfg` | as `Handover.cfg` with `Agent = TRUE`: two commands and the agent's supervisor, death (of either) + crash + one piece of work; `StartServes` | every pull request | pass: 153,698 distinct states, 92 s on 4 workers |
| `HandoverAgentCutResume.cfg` | as `HandoverCutResume.cfg` with `Agent = TRUE` (`AlwaysRecoversToServing`, `StartServes`) | every pull request | pass: 10,090 distinct states, 7 s on 4 workers |
| `HandoverAgentStop.cfg` | one command with `Agent = TRUE`, a death, a turn, and a person's `stop` (`MaxStops = 1`): `ServingOrRestarting`, `StartServes` | every pull request | pass: 18,723 distinct states, 8 s on 4 workers |
| `HandoverAgentUnread.cfg` | as `HandoverAgent.cfg`, with the launch agent's running supervisor unable to read build 2 (`SupReads = {1, 3}`): a handover to 2 is refused before anything changes; `ServingOrRestarting`, `StartServes` | every pull request | pass |
| `HandoverLarge.cfg` | two actors, two commands each, builds `{1, 2, 3}` all tested, broken `{2}`, one death, no crash, one piece of work | nightly | pass: 443,020 distinct states, 3 s on 8 workers |
| `HandoverSwap.cfg` | as `Handover.cfg` with builds 1 and 2 taking a swap (`Swaps`), 2 broken (it crashes once exec'd), 3 tested but older (drained to): `SwapKeepsWork`, `PromptOnce`, `NothingAsPerson`, `NoOrphanDriver` with the rest | every pull request | pass: 39,399 distinct states, 31 s on 4 workers |
| `HandoverSwapCutResume.cfg` | as `HandoverCutResume.cfg` with the swap: cut anywhere, `resume` recovers (`AlwaysRecoversToServing`, `StartServes`) | every pull request | pass: 2,660 distinct states, 7 s on 4 workers |
| `HandoverSwapWorks.cfg` | as `HandoverSwap.cfg` with neither swap build broken: the swap from 1 to 2 is carried out and adopts the open work, so `SwapKeepsWork`, `PromptOnce`, `NothingAsPerson` and `NoOrphanDriver` hold over a swap that works (until 2026-11-30 every swap config made its one swap target broken, and these held vacuously) | every pull request | pass: 40,888 distinct states |
| `HandoverAgentSwap.cfg` | the swap with `Agent = TRUE`: two commands and the supervisor, the swap to broken 2 crashing and its start handed to the supervisor (the 2026-11-28 path), death + crash + one piece of work | every pull request | pass: 157,154 distinct states, 124 s on 4 workers |
| `HandoverAgentSwapWide.cfg` | as `HandoverSwap.cfg` with `Agent = TRUE`; every property, `StartServes` with them (a command superseded before it looked says it finished; until 2026-11-30 it reported a failure) | nightly | pass: 261,789 distinct states, 138 s on 4 workers |

Every instance but `HandoverTurnAndAgents.cfg` has `MaxTurns = 1`: the server begins at most one piece of AI work (a turn
or background agents), so only that instance has a turn and agents running at once. "Nightly" instances run in the
nightly alone (`.github/model-shards.txt`); the rest run on every pull request and in the nightly.

## Reversed witnesses

Each config in `witnesses/` enables one break; TLC must reject it with the property named:

| witness | the break | property | states |
|---|---|---|---|
| `HNoLock` | `handover/`'s `flock` is skipped | `OneHandover` | 15 |
| `HNoSync` | `.state-*` and `handover/` are not synced before acting | `IdleCurrentWorks` | 78 |
| `HInMemoryOnly` | stages are kept in memory without `handover/state` | `IdleCurrentWorks` | 38 |
| `HOverwritePrev` | a new `handover <hash>` overwrites an unfinished `handover/state` instead of resuming it first | `StateValid` | 1,715 |
| `HNoRollback` | a failed target build clears `handover/state` without rolling back to `previous` | `IdleCurrentWorks` | 51 |
| `HStopCutsTurn` | non-legacy server stopped immediately instead of draining open turns | `DrainCutsOnlyLate` | 172 |
| `HStopIdleNonLegacy` | non-legacy server stopped without `drain` | `StopOnlyLegacy` | 34 |
| `HNoDrainDeadline` | draining server waits forever for a hung turn | `HandoverEnds` | 188 |
| `HUntestedTarget` | untested build accepted by `handover` | `CurrentTested` | 28 |
| `HServeBroken` | broken build allowed to reach `SERVING` | `NeverServesBroken` | 46 |
| `HResumeIgnoresState` | `resume` ignores `handover/state` after a cut | `AlwaysRecoversToServing` | 160 |
| `HCutAtDeadline` | the server before no-interrupt: a draining server exits at its deadline whatever work runs | `NeverCutsWork` | 196 |
| `HIgnoresAgents` | the server before no-interrupt: the drain counts only the open turn, so background agents are killed | `NeverCutsWork` | 213 |
| `HDeferStops` | a handover without `--interrupt` stops a server whose drain was withdrawn | `NeverCutsWork` | 201 |
| `HHoldLockStart` | the code before 2026-11-29 (the studio, 2026-11-28): with `Agent`, the command kicks the agent and awaits `SERVING` holding the lock, so the supervisor never starts anything; the start times out, the rollback's start times out, the command fails, and only then does the supervisor roll back | `StartServes` | 65 |
| `HInterruptMarksStopped` | the code before 2026-11-29 (the studio, 2026-11-29): `--interrupt` stops the old server with `stop`, which leaves `supervise/stopped`; the supervisor the start is handed to exits `stopped`, launchd restarts no clean exit, and nothing serves | `ServingOrRestarting` | 72 |
| `HSwapDropsDrivers` | the image swapped to ends the drivers it is handed and starts again from the store, as a restart does | `SwapKeepsWork` | 140 |
| `HSwapResends` | the image swapped to takes the open turn for one interrupted and writes its prompt (or "please continue") again | `PromptOnce` | 140 |
| `HSwapAsPerson` | the image swapped to re-applies each session's model and effort, which Claude Code shows as the person's `/model` (the studio, 2026-11-28) | `NothingAsPerson` | 131 |
| `HSwapToOlder` | a swap to a build without `server-swap`: its fresh image leaves the drivers it was handed running unowned beside new ones | `NoOrphanDriver` | 131 |
| `HInterruptSwaps` | the code before 2026-11-30: `handover <build> --interrupt` asks the running server to swap, so the override rests on the running build reading the target | `InterruptNeverSwaps` | 134 |
| `HSwapPresentFirst` | the image swapped to tells a session present before it adopts (the primary conversation, at its start): with a prompt queued, a supervisor made then cuts the open turn and starts a second driver, which the adoption leaves running | `NoOrphanDriver` | 138 |
| `HSwapRefusedEnds` | an image swapped to that cannot replay the store closes the lock descriptor it was handed; the build gone back to cannot take the record and ends with every driver and the turn they hold | `NeverCutsWork` | 141 |
| `HStarterUnread` | the code before 2026-11-30: a handover to a build the launch agent's running supervisor cannot read goes on; it stops the old server and hands the start to that supervisor, which halts on the target, and nothing serves | `ServingOrRestarting` | 47 |
| `HSwapAdoptsWork` | reachability, not a bug: in `HandoverSwapWorks`' world a handover from 1 to 2 swaps and the target adopts the open turn (`SwapNeverAdoptsWork` must be violated) | `SwapNeverAdoptsWork` | 416 |
| `HAwaitSupersededFails` | the code before 2026-11-30: a command whose start the launch agent's supervisor finished, superseded by another handover before it looked, reports a failure (`HandoverAgentSwapWide`'s instance, nightly) | `StartServes` | 261,197 |
| `HHoldLockStartSwap` | the 2026-11-28 deadlock on the swap's failure path: the swap to broken 2 crashes, and the start of 2 through the launch agent is awaited holding the lock | `StartServes` | 67 |

## The code bound to the model

`HandoverTrace.tla` checks traces of `src/server/handover.cpp` emitted by `tests/server/handover_walk.cpp` over real
`Builds` folders and real `PosixFs` files and `flock`s. The walk's simulated server takes its drain decision from the
server's own `drainVerdict` (`src/server/drain.h`), and its handovers run `to` and `to!` (`--interrupt`). Accepted
(`TraceUnfinished` violated at the final record): seeds `1`, `2`, `3`, `9` at 600 steps (`tlc_handover_trace_seed_*`;
seed 1 has a withdrawal, seed 9 four), and the same seeds with `--agent` (`tlc_handover_trace_agent_seed_*`, `TAgent`):
a third thread runs the agent's supervisor `sup` (`resume()` whenever `SupStart` allows it), and a1's and a2's starts
only kick it (`StartReply::Delegated`), so every trace has `await` and `sup_start` steps and `sup` forking target and
rollback builds. Rejected (`pass`, no behaviour reaches the end): all 13 C++ faults (`tlc_handover_trace_*_rejected`):

| fault | seed | distinct states | where the trace leaves the model |
|---|---|---|---|
| `no-lock` | 1 | 2 | first `lock` step: kernel `flock` probe sees `none` |
| `allow-untested` | 1 | 8 | `inspect` accepts untested build 3 |
| `no-sync` | 1 | 42 | `wswitch` skips `sswitch` |
| `in-memory-only` | 1 | 42 | `wswitch` writes no `handover/state` |
| `stop-cuts` | 1 | 534 | `drain` stops non-legacy server instead of draining |
| `no-rollback` | 1 | 97 | failed start of broken build skips `wrollback` |
| `serve-broken` | 1 | 97 | broken build answers `SERVING` |
| `overwrite-prev` | 2 | 27 | `inspect` on `to` ignores unfinished `handover/state` |
| `cut-at-deadline` | 1 | 536 | the server exits (`srv_exit`) past its deadline with work running |
| `agents-ignored` | 7 | 286 | the server exits (`srv_exit`) while a background agent runs |
| `defer-stops` | 8 | 159 | `drain_wait` of a plain `to` stops the server after its `withdraw` |
| `hold-lock-start` (`--agent`) | 1 | 179 | `start` kicks the agent but keeps the lock instead of going to `await` |
| `stop-marks` (`--agent`) | 10 | 33 | the stop of `drain_wait` leaves `supervise/stopped` and the supervisor does not start |
