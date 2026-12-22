# v1 parity fixture: PORTS row 68 (v1 #1861)

Row 68 of the sync's PORTS list (v1.0.72): a configured wall root that is, or passes through, a link holds nothing.
Each grant is judged as it resolves. The floor is never granted, whatever root was named. The floor is `~/.ssh`,
`~/.nexus` (a read inside its builds is the one exception), `~/.config/nova-bus` and the credential stores. The v2 home
is `app/wall/policy.cpp` (`wall_floor`, `add_dir_checked`'s `realpath` walk). The test that drives it is
`tests/behaviour/v1-parity/row-68/`.

v1 source: PR #1861, squash-merged as `a4e97a45b`, read at main `01058c7a` (`git show 01058c7a:<path>`),
the same at release v1.0.80 (`6f6b54693`).

## Files

- `floor.txt`: a verbatim copy of v1's `policy/wall_floor.txt`, the one list of the floor (29 entries).
  `policy/wall_floor_gen.py` writes it into every v1 layer.
- `layout.tsv`: the synthetic tree each case runs on. The test makes it inside its own working directory and resolves
  it to its own real path, so the only links are the ones listed. It also makes `home/<entry>/in` for every floor
  entry. Every path is an invented directory: no real home directory, key or credential store is named or read.
- `cases.tsv`: 27 cases written out by hand. Each one gives a seat, the roots, a grant, and whether v1 grants or
  refuses it.

The test also makes the floor cases from `floor.txt`: each entry and a place inside it, as a read and as a write, for
both seats. On macOS it adds the entry in upper case (`~/.SSH` is `~/.ssh`). That is 232 cases off macOS, plus 116
upper-case cases on macOS.

## Seats: v1 layer to v2 field

- **ai**: an AI's configured directory. In v1 these are `limitedWall`'s `--read-dir` and `--write-dir`, judged by
  `configuredDirRefusal`. In v2 they are `WallPolicySpec::extra_read_dirs` and `extra_write_dirs` with
  `SeatRole::ai`. The AI's own directory is a wall root as well (`ai_home`).
- **child**: a `nexus_sandbox` grant inside the caller's outer wall. In v1 the roots are nexus-nova's
  `NEXUS_WALL_READ`/`NEXUS_WALL_WRITE`, judged by nova-sandbox `outerRoots`/`holds`. In v2 they are
  `outer_read_dirs`/`outer_write_dirs` with `SeatRole::child`.

**granted** means the plan is whole and holds the grant. **refused** means the plan is refused and no read or write
grant in it is, or holds, the grant (as named or as it resolves). The assertion is on the outcome. v1's wording is kept
in the `v1_says` column for reference only. v2 reports refusals as its own codes (`Refusal::code`), and its
architecture decides the wording.

## Where each case comes from (source keys in `cases.tsv`)

| key | file at `01058c7a` | lines | what |
|---|---|---|---|
| H | `src/policy/host.cpp` | 825-861 | `configuredDirRefusal`. 835-837: "is not its own real path (it resolves to …)". 839-846: the home directory and the floor stores. 885-908: `limitedWall` applies it to each `--read-dir` and `--write-dir` |
| N | `tools/nova/wall.go` | 54 | `floorReadable = ".nexus/server/builds"`, the one part of the floor that a read may reach |
| N | `tools/nova/wall.go` | 71-91 | `inFloor`: the floor in any case on macOS, with the builds exception for reads |
| N | `tools/nova/wall.go` | 93-112 | `plainRoot`: a root with a link in any component holds nothing |
| N | `tools/nova/wall.go` | 135-145 | `within`: only plain roots that are off the floor hold anything |
| N | `tools/nova/wall.go` | 236-262 | `wallHolds`: a grant is judged as it resolves; "outside the process wall … (a root that is a link, or has one in its path, holds nothing)"; "… which no grant reaches" |
| O | `tools/sandbox/outer.go` | 55-66 | `outerRoots`: a root holds only when `EvalSymlinks(p) == p` |
| O | `tools/sandbox/outer.go` | 73, 82-104 | `outerFloorRead` and `onFloor` |
| O | `tools/sandbox/outer.go` | 107-120 | `holds`: a root on the floor (one that is, holds or is inside an entry) holds nothing; a resolved path on the floor is refused |
| TP | `tests/policy/wall.cpp` | 76-88 | the links `to-ssh`, `to-docs`, `to-other`, `above/sub` and the floor named directly, all refused |
| TP | `tests/policy/wall.cpp` | 89-97 | a directory that is its own real path is granted (the control) |
| TP | `tests/policy/wall.cpp` | 101-121 | every floor entry, inside it and in another case on macOS, refused |
| TN | `tools/nova/wall_symlink_test.go` | 32-70 | `TestALinkedWallRootHoldsNothing` |
| TN | `tools/nova/wall_symlink_test.go` | 72-100 | `TestTheFloorIsNeverGrantedEvenNamedDirectly` (`work/gh` links to `~/.config/gh`) |
| TO | `tools/sandbox/outer_test.go` | 61-89 | `TestALinkedOuterRootHoldsNothing` |
| TO | `tools/sandbox/outer_test.go` | 91-113 | `TestTheOuterFloorIsNeverGrantedEvenNamedDirectly`: a read of `builds/1` is granted, a write is refused |
| TO | `tools/sandbox/outer_test.go` | 115-136 | `TestEveryOuterFloorEntryIsRefused` |
| — | `docs/policy.md` | 511-514 | the rule in prose: "its own real path (no link in any component)" |

Two cases are derived from the code, with no v1 test behind them:

- `child-read-beside-floor-under-floor-root`: a root that holds a floor entry holds nothing (O:107-120), so
  `~/.config/other` under the root `~/.config` is refused.
- `ai-home-is-a-link`: the AI's own directory is a write root (N:93-112), so a link put in its place holds nothing.

## Not in this fixture (decided)

- The writer rule ("not strictly inside a directory an AI writes", `NEXUS_AI_WRITERS`) and `policy/ai_identity.py`.
  Both are roster and identity work, which is out of this card's scope.
- Linux `openat2(RESOLVE_NO_SYMLINKS)` in nova-sandbox. It is a kernel-open race guard, not a planning outcome, so a
  plan-level fixture cannot hold it. It belongs in a live wall test on a bench.
- `withoutRefusedDirs` (the server starts the driver without a refused directory). That is server and driver wiring,
  not the wall's plan.
