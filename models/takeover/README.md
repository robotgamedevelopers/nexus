# models/takeover: end-to-end composition across all five takeover layers

`Takeover.tla` and `TakeoverTrace.tla` (`docs/roadmap.sexp`, `takeover-binding`, layer 6 of 6; `docs/builds.md` gives
the user-facing design) bind all five takeover layers operating together on one server home across old-layout migration,
build placement, handover, supervision, open-turn draining, post-start crashes, store-format upgrades and downgrades,
and mid-flight process cuts:

1. **Layer 1 (`models/store/StoreLock.tla`, `src/store/store.cpp`)**: exclusive OS lock while serving or draining; shared
   lock for disk-format inspection (`Store::inspect_readers`).
2. **Layer 2 (`models/placement/Placement.tla`, `src/server/builds.cpp`)**: immutable placed builds verified by manifest
   hash and test evidence; `(current, previous)` switched in one rename.
3. **Layer 3 (`models/handover/Handover.tla`, `src/server/handover.cpp`)**: exclusive `flock` on `<dir>/handover`,
   durable stage records (`handover/state`), open-turn drain before replacement, startup verification (`SERVING`), and
   cut-anywhere `resume`. A target that fails to start ends the handover; `current` stays the target.
4. **Layer 4 (`models/supervision/Supervision.tla`, `src/server/supervision.cpp`)**: exclusive `flock` on
   `<dir>/supervise`, the stop marker (`supervise/stopped`), seamless restart across `drain` (`exit 75`), honored `stop`
   (`exit 0`), refusal of a `current` it cannot start (`exit 3`), and any other exit started again after a pause.
   Nothing puts another build back by itself (Glenn, 2026-12-01: "i never asked for rollback").
5. **Layer 5 (`models/migration/Migration.tla`, `src/server/migration.cpp`, `src/store/store.cpp`)**: one-time
   `~/.nexus` -> `~/.nexus/server` move refusing live old servers on `~/.nexus/server.sock` before supervision or
   handover touches `<dir>`, and the disk check on a write-downgrading handover (`3/3` <- `5/3` vs `5/5`).

## What is modelled

Variables:

| variable | what it is |
|---|---|
| `oldLayout`, `migrated` | `~/.nexus` old-layout state (`"none"`, `"cold"`, `"live"`) and whether old-layout migration completed |
| `placed`, `tested` | builds placed in `<dir>/builds` and builds carrying passing test evidence |
| `cur`, `prev` | active `(current, previous)` build pair in `<dir>/builds/active` (`1`: `3/3`, `2`: `5/3` compat, `3`: `5/5` breaking) |
| `hlock`, `hstate` | holder of `<dir>/handover`'s OS lock (`"none"`, `"ho"`) and durable `handover/state` (`[stage, target, previous]`) |
| `supLock`, `supPc` | whether `supervise` holds `<dir>/supervise`'s OS lock and its current phase (`"idle"`, `"check"`, `"watch"`, `"reap"`) |
| `marked`, `refused` | the stop marker `supervise/stopped`, and whether supervision refused a `current` it cannot start (`exit 3`, not restarted until a handover) |
| `srv` | running server process (`[state \in {"down","serving","draining","exited"}, b, turn, code]`) |
| `maxReader`, `sessions` | highest `min_reader` byte in `<dir>/store` on disk (`0`, `3`, `5`) and committed session count |
| `handovers`, `cuts`, `supDeaths`, `turns`, `stops` | bounds |

Actions:

- **Layer 5 (`migration`)**: `OldServerStop`, `Migrate` (`migrateOldLayout` refusing `"live"` and moving `"cold"` once);
- **Layer 2 (`builds`)**: `PlaceBuild(b, isTested)`, `SetInitialCurrent(b)`;
- **Layer 3 (`handover`)**: `HoBegin(t)` (forward version rule, and the disk check on a write-downgrade), `HoResumeAcquire`,
  `HoDrain`, `HoStart`, `HoCut`;
- **Layer 1 & server runtime (`store`, `server`)**: `TurnOpen`, `TurnComplete`, `SrvWriteFormat` (`5/3` keeps
  `maxReader = 3`; `5/5` raises `maxReader = 5`), `SrvLateCrash`, `UserStop` (`nexus-server stop`);
- **Layer 4 (`supervision`)**: `SupStart` (runs `migrateOldLayout` first and exits cleanly without blaming `cur` if an
  old server is `"live"`), `SupCheck`, `SupWatch`, `SupReap` (any exit but `0` checks again and starts `cur` again),
  `SupDie`.

Properties:

| property | kind | what it says |
|---|---|---|
| `TypeOK` | invariant | every state variable stays in its domain |
| `OldMigratedBeforeServe` | invariant | no server ever serves or drains while unmigrated state remains in `~/.nexus` |
| `CurrentAlwaysTested` | invariant | `cur` and any serving/draining build carry passing test evidence |
| `NeverIncompatibleCurrent` | invariant | `maxReader <= Writes(cur)` and `maxReader <= Writes(srv.b)` at every reachable state |
| `SessionsNeverLost` | invariant | sessions migrated from `~/.nexus` or committed across turns never vanish across upgrades, drains or crashes |
| `LiveOldUntouched` | action | while an old server answers on `~/.nexus/server.sock`, no step migrates, switches or starts a new server |
| `OpenTurnPreserved` | action | an open turn on a non-crashing build is never cut by handover or supervision |
| `StopHonored` | action | intentional `stop` (`exit 0`) leaves the stop marker, and while it holds no supervisor starts and nothing starts a build unless a handover clears it |
| `DrainNeverStops` | action | reaping a `drain` exit (`75`) never leaves the stop marker |
| `Settles` | temporal | from any cut, crash, old-layout state or broken upgrade, the system settles: serving a healthy `cur`, stopped, refused, or idle before a first `cur`; or `cur` is broken and is started again after each exit |
| `HealthyCurrentServes` | temporal | once `cur` stays a healthy tested build and nobody stops the service, it is served |

## Instances

| config | what | when | result |
|---|---|---|---|
| `Takeover.cfg` | live old layout -> stop -> migrate -> builds `{1, 2, 3}` (`StartupBroken = {3}`, `LateBroken = {2}`, `Format5Writers = {2}`), handover, cut, supervisor death, open turn, stop (`Live`) | per commit | pass: 4,603 distinct states, 2 s on 2 workers |
| `TakeoverFormats.cfg` | builds `1 (3/3)`, `2 (5/3)`, `3 (5/5, LateBroken)` with `Format5Writers = {2, 3}` across two handovers, cut, supervisor death, and format writes before and after crashes (`Live`) | per commit | pass: 2,254 distinct states, 2 s on 2 workers |
| `TakeoverLarge.cfg` | live old layout + builds `1..3` (`LateBroken = {3}`, `Format5Writers = {2, 3}`), two handovers, two cuts, supervisor death, two turns, stop (`Live`) | nightly | pass: 30,068 distinct states, 6 s on 8 workers |

## Reversed witnesses

Each config in `witnesses/` enables one break; TLC must reject it with the property named:

| witness | the break | property violated |
|---|---|---|
| `WTakeoverIgnoreLiveOld` | migrating while an old server answers on `~/.nexus/server.sock` | `LiveOldUntouched` |
| `WTakeoverSkipMigration` | serving `<dir>` while unmigrated `~/.nexus` files remain | `OldMigratedBeforeServe` |
| `WTakeoverServeUntested` | switching or serving without passing test evidence | `CurrentAlwaysTested` |
| `WTakeoverDrainCutsTurn` | handover cuts an open turn instead of draining | `OpenTurnPreserved` |
| `WTakeoverStopRestarts` | supervision restarts after intentional `nexus-server stop` | `StopHonored` |
| `WTakeoverDrainStops` | supervision treats `drain` (`exit 75`) as `stop` | `DrainNeverStops` |
| `WTakeoverBlameBuildForLiveOld` | `supervise` refuses `current` (`exit 3`) for a live old server on `~/.nexus/server.sock`, so a healthy build stays down after the old server stops | `HealthyCurrentServes` |

The disk check on a write-downgrade has its reversed witnesses in layer 5 (`models/migration/witnesses/MBlindBack.cfg`,
`MMultiHop.cfg`); the handover's own lock has its witness in layer 3 (`models/handover/witnesses/HNoLock.cfg`).

## The code bound to the model

`TakeoverTrace.tla` checks traces emitted by `tests/server/takeover_walk.cpp` driving the real C++ `migrateOldLayout`,
`Builds`, `Handover`, `SupervisorLoop`, and `Store` engines together on real POSIX files and `flock` locks
(`takeover_walk <seed> <steps> [--fault <name>] <out.tla>`). The walk reads the stop marker from disk and `refused`
from the supervisor's `service_refused`:

- Accepted (`tlc_takeover_trace_seed_1..4`): `TraceUnfinished` violated at the final record after full multi-layer
  lifecycles (live old layout -> migrate -> placement -> supervision -> handover -> open-turn drain -> mid-handover cut
  resume -> a handover target that fails to start and stays current -> post-start crashes, the crashed build started
  again -> breaking `5/5` write, after which a handover back to `3/3` is refused).
- Rejected (`tlc_takeover_trace_<fault>_rejected`): all 7 C++ cross-layer faults (`ignore-live-old`, `skip-migration`,
  `serve-untested`, `drain-cuts-turn`, `stop-restarts`, `drain-stops`, `blame-build-for-live-old`).

## Running

`ctest -L model -R '^tlc_takeover'` (per commit, split across `takeover-spec` and `takeover-rest` in CI) and
`ctest -L model_nightly -R '^tlc_takeover'` (nightly).
