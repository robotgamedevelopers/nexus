# models/rollback: the store's format against rollback

`Rollback.tla` models the store's format across builds and rollbacks (layer 5 of replacing a running server,
`docs/roadmap.sexp` `takeover-migration`; `docs/builds.md` and `docs/formats.md` describe the rules;
`src/store/store.cpp` and `src/server/builds.cpp`, with `builds::readDiskFormats`, are the code). When build `N+1`
writes appended fields, unknown change kinds (including a framed record whose only change is an unknown kind on a held
session) and unknown entry kinds with `reader <= Writes(N)`, rolling back to build `N` opens and replays the store
without losing any session or entry; and when a build raises `reader` past `Writes(N)`, `builds back` and
write-downgrading `builds current` (including multi-hop downgrades `5/5 -> 5/3 -> 3/3`) inspect the store and
`nexus-config` on disk under the store's shared lock, allowing the switch when nothing incompatible was written (e.g.
`N+1` failed before writing) and refusing it when the store or config holds a version above `Writes(N)`.

The one-time move of the layout from before `~/.nexus/server` that this model also covered was removed: a server now
refuses that layout (`server/home.h` `oldLayoutRefusal`, unit-tested in `tests/server/home_test.cpp`); a refusal at
start owns no state.

## What is modelled

Variables:

| variable | what it is |
|---|---|
| `curBuild`, `prevBuild` | the active build pair (`1`: `3/3`, `2`: `5/3` appended/unknown, `3`: `5/5` breaking reader) |
| `srvUp` | whether `curBuild`'s server holds `store` open |
| `maxReader`, `baseEntries`, `unknownChgRec`, `appendedTail`, `openFailed` | store reader floor on disk, durable entry count, later-format journal contents, and whether `Store::open` failed |
| `buildOps` | bound |

The store starts with one session holding one entry, written by build 1.

Actions, one per step of the code (`src/server/builds.cpp`, `src/store/store.cpp`): `SwitchBuild`, `RollbackBuild`,
`SrvOpen`, `SrvWrite`, `SrvCompact`, `SrvStop`.

Properties:

| property | kind | what it says |
|---|---|---|
| `TypeOK` | invariant | every variable stays in its domain |
| `CurAlwaysReadsStore` | invariant | `maxReader <= Writes(curBuild)` at every reachable state |
| `RollbackReadable` | invariant | rolling back from a compatible newer build opens cleanly (`~openFailed`) and loses no session or entry |

## Instances

| config | what | when |
|---|---|---|
| `Rollback.cfg` | builds `1 (3/3)`, `2 (5/3)`, `3 (5/5)` across writes, unknown-change records, compactions, multi-hop switches and rollbacks, 7 operations | per commit; pass: 479 distinct states, under 1 s |

## Reversed witnesses

Each config in `witnesses/` sets `Bug` to one break; TLC must report the invariant named.

| witness | the break | property violated |
|---|---|---|
| `MBlindBack` | `builds back` skips inspecting the store's reader floor on disk | `CurAlwaysReadsStore` |
| `MMultiHop` | `builds current` skips the disk reader check when downgrading `writes` (`5/5 -> 5/3 -> 3/3`) | `CurAlwaysReadsStore` |
| `MRefuseUnknownChange` | `Store::open` refuses a framed record on a held session whose only change is an unknown `Change::Kind` | `RollbackReadable` |

## The code bound to the model

`RollbackTrace.tla` checks traces written by `tests/server/rollback_walk.cpp` on real POSIX files, `flock` locks and
placed builds (`rollback_walk <seed> <steps> [--fault <name>] <out.tla>`). Each trace is accepted when a behaviour of
`Rollback.tla` (`Bug = "none"`) reaches its last record (`TraceUnfinished` violated), and rejected when none does
(`pass` with `CHECK_DEADLOCK FALSE`).

Accepted (`tlc_rollback_trace_seed_1..3`, 300 steps each): random switches, rollbacks, opens, writes, compactions and
stops over builds 1 to 3.

Rejected (`tlc_rollback_trace_<fault>_rejected`): the three code faults (`blind-back`, `multihop`,
`refuse-unknown-change`).

## Running

`ctest -L model -R '^tlc_rollback'`, through `tests/store/tlc.cmake`; the walks need `rollback_walk` built
(`cmake --build build --target model_checks`).
