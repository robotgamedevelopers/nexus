# models/supervision: service supervision

`Supervision.tla` models layer 4 of replacing a running server with a placed build (`docs/roadmap.sexp`,
`takeover-supervision`; `docs/builds.md` says what the code does, `src/server/supervision.cpp` is the code). Layer 1
(`models/store/StoreLock.tla`) keeps at most one writer on the store; layer 2 (`models/placement/Placement.tla`) places
immutable builds and switches `(current, previous)` in one rename; layer 3 (`models/handover/Handover.tla`) drains the
old server and checks that a newly switched build reaches `SERVING`. Layer 4 sits above them: `launchd` and `systemd`
run `nexus-server supervise`, which keeps `current` running across boots, starts it again after a `drain` handover
(`exit 75`) or any other exit, and leaves an intentional `stop` (`exit 0`) stopped. Nothing puts another build back by
itself; `nexus-server install <hash>` does that, by hand.

## What is modelled

`<server dir>/supervise`'s exclusive `flock` (`supLock`) and its one durable record, the stop marker
`supervise/stopped` (`marked`); `<server dir>/handover`'s exclusive lock (`hlock`); `builds/active`'s `(cur, prev)`
pair; and the supervised server process `child` (`[b, state, code]`).

| variable | what it is |
|---|---|
| `pc`, `sbuild` | each supervisor actor's next step (matching `Options::hook` in C++) and the build it spawned |
| `supLock` | holder of `supervise/`'s `flock`, or `None` |
| `hlock`, `hTarget` | holder of `handover/`'s lock and the target of an in-flight handover |
| `cur`, `prev` | `builds/active` current and previous build |
| `marked` | `supervise/stopped` on disk |
| `child` | the supervised server: `b`, `state` (`"down"`, `"serving"`, `"exited"`), `code` (`0`, `75`, `1`) |
| `stopped`, `refused` | the service stopped by a person, or refused a `current` it cannot start (`exit 3`) |
| `work`, `cut`, `works` | work open in the child, whether the supervisor ever ended it, and a bound |
| `races`, `supDeaths`, `handovers`, `stops` | bounds |

Actions, one per step of `SupervisorLoop::run` (`Options::hook`):

- lock and load: `EnsureSup`, `RaceSupStart`, `SupLockTry`, `SupLockGiveUp` (exit 4), `SupLoad` (`supervise/` settled,
  older `state` and `picked` records removed, the marker read), `SupUnlock`;
- the loop: `SupCheck` (waits out a handover, honours the marker, refuses a `current` it cannot start unless a child
  serves, then watches, reaps, drains a stale child, or starts `current`), `SupSpawn`, `SupSpawnWait`, `SupWatch`,
  `SupReap` (`0` marks the stop and ends; `75` checks again; any other exit backs off), `SupBackoff`;
- the server and the world: `ChildLateCrash`, `ChildWorkStart`, `ChildWorkEnd`, `UserStop` (writes the marker, exits
  `0`), `HandoverBegin`, `HandoverFinish`, `HandoverSwap` (the serving child takes the target in place), `SupDie`.

| property | kind | what it says |
|---|---|---|
| `TypeOK` | invariant | all variables stay in their domains |
| `OneSupervisor` | invariant | at most one supervisor is past `"lock"`, and it holds `supLock` |
| `CurrentTested` | invariant | `cur` is always tested |
| `SupNeverCutsWork` | invariant | the supervisor never ends a child holding work |
| `StopStaysStopped` | action | reaping `0` marks the stop, and while the marker holds no child starts |
| `DrainRestartsCurrent` | action | reaping `75` never marks the stop |
| `NeverDrainsCurrent` | action | a supervisor never drains a child serving `current` (as a swapped child does) |
| `SupervisorSettles` | temporal | serving a healthy `current`, stopped, or refused; or `current` is broken and is started again after each exit |

## Instances

| config | what | when | result |
|---|---|---|---|
| `Supervision.cfg` | two supervisors, builds `{1, 2, 3}`, `LateBroken = {2}`, lock race, supervisor death, handover, stop | per commit | pass: 3,782 distinct states, 2 s on 4 workers |
| `SupervisionSwap.cfg` | as `Supervision.cfg`, builds 1 and 2 taking a swap; `NeverDrainsCurrent` | per commit | pass: 4,682 distinct states, 2 s on 4 workers |
| `SupervisionUnreadable.cfg` | as `SupervisionSwap.cfg`, 2 a build the supervisor cannot read: swapped to 2, the child serves on | per commit | pass: 3,798 distinct states, 2 s on 4 workers |
| `SupervisionLarge.cfg` | three tested builds (2 late-broken, 3 startup-broken), two handovers, two supervisor deaths, stop | nightly | pass: 24,606 distinct states, 6 s on 8 workers |

## Reversed witnesses

Each config in `witnesses/` enables one break; TLC must reject it with the property named:

| witness | the break | property | states |
|---|---|---|---|
| `SNoSupLock` | `supervise/`'s `flock` is skipped | `OneSupervisor` | 6 |
| `SServeUntested` | an untested build is accepted as `current` | `CurrentTested` | 13 |
| `SStopRestarts` | `0` starts the build again instead of staying stopped | `StopStaysStopped` | 22 |
| `SDrainStops` | `75` stops the service instead of starting `current` | `DrainRestartsCurrent` | 69 |
| `SSwapDrainsCurrent` | a stale child is judged by the build spawned, not the build served: a swapped child serving `current` is drained | `NeverDrainsCurrent` | 100 |
| `SSpawnWaitsSpawned` | the start waits for the build it spawned: a swap leaves it waiting, and at its limit it kills the child and its work | `SupNeverCutsWork` | 86 |
| `SDrainKills` | a drain that outlasts its deadline kills the child instead of being withdrawn | `SupNeverCutsWork` | 105 |
| `SRefuseStopsServing` | refusing a `current` it cannot start while a child serves ends that child and its work | `SupNeverCutsWork` | 104 |

## The code bound to the model

`SupervisionTrace.tla` checks traces of `src/server/supervision.cpp` emitted by `tests/server/supervision_walk.cpp` over
real `Builds` folders and real `PosixFs` files and `flock`s. Accepted (`TraceUnfinished` violated at the final record):
seeds `1` to `5` at 350 steps (`tlc_supervision_trace_seed_*`, 351 states each). Rejected (`pass`, no behaviour reaches
the end): all 5 C++ faults (`tlc_supervision_trace_*_rejected`):

| fault | seed | states | where the trace leaves the model |
|---|---|---|---|
| `serve-untested` | 1 | 1 | an untested build is accepted |
| `no-sup-lock` | 1 | 2 | a second supervisor runs past `"lock"` without `supLock` |
| `stop-restarts` | 1 | 16 | reaping `0` checks again instead of stopping |
| `drain-stops` | 1 | 26 | reaping `75` marks the stop |
| `refuse-stops-serving` | 4 | 146 | a supervisor refuses `current` while its child serves |

## Running

`ctest -L model -R '^tlc_supervision'` (per commit) and `ctest -L model_nightly -R '^tlc_supervision'` (nightly).
