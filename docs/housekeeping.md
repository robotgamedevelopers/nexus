# Housekeeping: nexus cleans up after the AIs

The owner, 2026-12-01: "No AI should ever need to do that manually....", "both locally, and across the fleet."

Every AI works under nexus, so nexus knows where they write. The server cleans those places on a timer, and sooner
when the disk runs low. No AI and no person cleans up by hand.

## What goes, and what only gets listed

nexus removes a directory only when it can be made again, or when nexus made it and its work is finished:

| Class | How nexus recognises it | Default |
|---|---|---|
| build output | a `CMakeCache.txt` whose source directory is somewhere else; a Rust `target` with `CACHEDIR.TAG` | removed |
| `node_modules` | a `node_modules` with a lock file beside it (npm, yarn, pnpm or bun) | removed |
| cache | a Go build cache, or any directory with `CACHEDIR.TAG`, once it is larger than `cache_max_gib` | removed |
| TLC states | a timestamped run folder under `states/` | removed |
| tool output spill | a `.nexus-spill-*` folder in an AI's work dir: a driver's whole copies of tool answers too large for one turn (`docs/policy.md`, "A tool answer too large for one turn") | removed |
| nexus temporary directory | in a temp dir, named `nx-work-`, `nexus-bus-`, `nexus-discovery-` or `nexus-module.` | removed |
| ssh job | a folder in `~/.nexus-jobs` whose exit code reached the caller more than `job_keep_hours` ago | removed |
| leftover | a `.nexus-housekeeping-aside-*` folder from a run that stopped part way | removed |
| whole clone | a git checkout under a host root (below), untouched for `clone_quiet_days`, clean, with nothing unpushed | **listed only** |

Whole clones are listed, not removed, by default. Each run logs them as `listed`, so a person can see what could
go. Set `"remove": {"clones": true}` to remove them. Removal still needs every check below. The other classes are
removed by default; any of them can be switched to listing only.

## What nexus never touches

- **Anything outside the managed roots.** The roots are the process wall's `work_roots` (default
  `~/NexusWorkspaces`), each AI's own directory on this machine, any extra `housekeeping.roots`, the temp dirs the
  wall hands the AIs (only the prefixes above), and `~/.nexus-jobs`. nexus drops a root that is `/`, the home
  directory or anything above it, or anything inside `~/.nexus`, `~/.ssh`, `~/.config`, `~/Library` or a
  person's own folders (`~/Documents`, `~/Desktop`, `~/Downloads`, `~/Pictures`, `~/Movies`, `~/Music`,
  `~/Public`, `~/Applications`, `~/.Trash`, `~/.gnupg`, `~/.aws`, `~/.kube`, `~/.docker`), whatever the policy
  returns (`rootFloor`).
- **Source.** Nothing outside the classes above is touched: no file, and no directory that is not a recognised
  class. An in-source build is source, because its `CMakeCache.txt` sits beside the code.
- **A clone an AI may write.** nexus runs git as the person, and git run in a repository someone else can write
  runs what they planted in its `.git`: a filter driver in its config runs on a plain `git status`, whatever `-c`
  overrides are given (2026-12-12). So nexus runs no git at all in a clone unless it is under a **host root**
  (`housekeeping.host_roots`: roots the person names that no AI writes; the policy drops any that is, holds or sits
  in an AI's work root or directory) and its `.git` is provably the person's alone: the clone's directory and
  `.git` are the person's and writable by no one else, `.git` is a directory of its own (not a link, not a gitfile),
  nothing in it is a link, another user's, or group- or other-writable, it has no `commondir`, and its `config`
  (and `config.worktree`) has no `include` or `includeIf` section, since git would read those from outside the walk (the walk gives up, keeping the clone,
  past 200,000 entries or 64 levels). Every other clone is kept, never removed, whatever the settings, and each run
  logs it as `kept` with the reason. Build trees and the other classes inside such a clone are still cleaned: they
  are judged without git. With no host roots (the default), nexus runs git in no clone.
- **Uncommitted, stashed or unpushed work.** A clone with any of these is kept, even with clone removal on. In a
  clone under a host root, nexus checks with `git status --porcelain`, `git stash list` and
  `git rev-list HEAD --branches --not --remotes`, with `GIT_OPTIONAL_LOCKS=0` so the check writes nothing, no
  system or global config, no hooks, no fsmonitor, and no signature shown or checked (`log.showSignature=false`,
  `gpg.program=`).
- **Anything in use.** nexus keeps a directory when any process has its working directory, its program or an open
  file inside it (libproc on macOS, `/proc` on Linux; on macOS Spotlight's background indexer
  `/Metadata.framework/Versions/A/Support/mdworker` is ignored so transient indexing of newly created files never
  blocks cleanup). It also keeps anything touched within the quiet time
  (`quiet_hours`, default 24; `clone_quiet_days`, default 7, for clones). The newest file's time counts, not the
  directory's.
- **What a person marks.** A directory holding a `.nexus-keep` file is never removed, and nothing below it is
  searched. Paths in `housekeeping.keep` are skipped the same way.
- **Memory, cairns, logins, the server's stores.** These live outside the roots, or are not a removable class.
  `~/.nexus` cannot be a root.

## How one run works

1. **Scan.** nexus walks each root, up to 8 levels deep, using descriptor-anchored `openat(..., O_DIRECTORY |
   O_NOFOLLOW)` traversal so it never crosses into another file system or follows symlinks at the target or along
   intermediate workspace components (`SEC-06`), and checks child start times (`housePidMatches`, `BUG-10`) when
   adopting or checking an existing `housekeeping.status` run across swaps. It lists every directory of a removable
   class that passes the checks.
2. **Claim, one directory at a time.** Each directory is checked again just before it is removed, because a build
   may have started in it since the scan. If it still passes, nexus renames it to
   `.nexus-housekeeping-aside-<time>-<n>-<name>` and then erases it. After the rename, nothing that still names the
   old path can write into it. If the erase stops part way, the next run finishes it.

Every directory gets one log line with its size and the reason. The outcome is one of `removed`, `would remove`
(a dry run), `listed`, `kept` (it changed since the scan) or `failed`:

```
2026-12-01 20:46:39 UTC removed /Users/x/NexusWorkspaces/ada/proj/build (build output, 8.0 GiB): untouched 30 days, no process in it
```

One residual race remains. A process could start using a directory in the few milliseconds between the last check
and the rename. The quiet time makes this unlikely: nothing touched within a day is a candidate. A live session's
scratch directory in a temp dir can be removed if it is quiet for the whole quiet time with no open file and no
process inside. nexus makes those directories again when it needs them.

## When it runs

- **On a timer:** every `every_hours` (6). The first run is `first_minutes` (10) after the server starts.
- **On pressure:** every `pressure_check_minutes` (5) the server reads free space on each root's volume. When it
  is under `low_free_percent` (10%) or `low_free_gib` (50 GiB), whichever is larger, a run starts. A run started
  for pressure repeats at most every `pressure_repeat_minutes` (60).
- **On request:** `nexus-server housekeep [--dry-run]`.

The run is a separate process, `nexus-server housekeep-run`, at nice 10, in its own process group. It inherits no
descriptors, so it never holds the store's lock. The server reaps it and logs its exit. Only one run happens at a
time, across swaps too: a swap is an exec of the same process, so the run its image before started is still its child,
and the image swapped to adopts it by the process its status names (`housekeeping.status`, the line `process <pid>
started <time> reason <why>`) rather than start a second beside it. While the adopted run goes nothing more is started;
after it, the timer and the pressure repeat count from its start (2026-12-05: four runs at once on the Studio, one
left by each swap of the day). A run from before this, whose status names no process, is not adopted.

No run outlives what started it. When the server stops, it ends the run going and reaps it (it says so in its log).
A run whose parent goes away some other way (a server killed outright, or a play's shell gone) ends itself at once.
What a cut run set aside is finished by the next run.

Under a test harness, `NEXUS_HOUSEKEEPING=off` in the server's environment turns off the timer and pressure runs on
that server, whatever the policy says; a run asked for by name still runs. The build sets it for every test
(`cmake/test_env.cmake`), so no server a test starts scans the machine. Any other value, or none, changes nothing.

## Commands and files

- `nexus-server housekeep [--dry-run]`: asks the running server for a run now, waits for it to end, and prints
  what it did.
- `nexus-server housekeeping`: prints the last run's summary and lines, or `running` while a run is going.
- `nexus-server housekeep-run ...`: the run itself, which the server starts. It takes `--root`, `--temp`,
  `--jobs`, `--keep`, `--home`, `--dry-run` and the thresholds, so a fleet play can run it directly. The server
  adds `--parent <its pid>`; the run ends if that process goes.
- `~/.nexus/server/housekeeping.log`: every line of every run, appended.
- `~/.nexus/server/housekeeping.status`: the last run's summary and lines.

## Settings

Set these in `config.json` under `housekeeping`. The policy (`policy/rules/server/housekeeping.star`) turns them
into the run's settings, so a fork changes them as it changes any other policy (docs/policy.md).

| Key | Default | Meaning |
|---|---|---|
| `enabled` | `true` | Whether the timer and pressure runs happen; a run asked for by name always runs |
| `dry_run` | `false` | Whether every run only says what it would remove |
| `every_hours` | 6 | The timer |
| `first_minutes` | 10 | The first run after the server starts |
| `pressure_check_minutes` | 5 | How often free space is read |
| `pressure_repeat_minutes` | 60 | The shortest gap between pressure runs |
| `low_free_percent`, `low_free_gib` | 10, 50 | Low space: under the larger of the two |
| `quiet_hours` | 24 | How long nothing in a directory must have changed |
| `clone_quiet_days` | 7 | The same, for a whole clone |
| `cache_max_gib` | 20 | A cache under this size is kept |
| `job_keep_hours` | 24 | How long a finished ssh job's folder stays |
| `remove` | all `true` except `clones` | Per class: remove (`true`) or only list (`false`) |
| `roots`, `keep` | `[]` | More roots; paths never touched |
| `host_roots` | `[]` | Roots no AI writes, the only places nexus runs git to judge a clone (each also a root). One that is, holds or sits in an AI's work root or directory or a temporary directory is dropped: by the policy on its words, case-folded, and by the server and the run again on resolved, case-folded paths |
| `temp_prefixes` | the four above | Which temp directories are nexus's |

## The model

`models/Housekeeping.tla` models the run against an environment that changes while it runs: processes enter and
leave directories, files are touched, clones gain and lose work, and the disk fills. TLC checks these properties:

- Nothing is removed while in use, dirty, unpushed or within its quiet time.
- Nothing outside the roots is removed.
- Source is never removed.
- Clones are only listed when listing is the setting.
- A clone an AI may write is never a candidate and never removed (`HousekeepingAIClone.cfg`; its witness judges such a
  clone by git and is rejected).
- A dry run removes nothing.
- Every removal is logged.
- Low space is always answered.

Each property has a witness that breaks it and is rejected: no check at claim, unpushed work removed, a path
outside the roots removed, a dry run that removes, and pressure ignored.

`tests/model/housekeeping_walk.cpp` drives the real `Run` and `Schedule` over a simulated file system on random
walks. TLC checks that each trace is a behaviour of `HousekeepingTrace.tla`. Three seeded faults in the code are
caught as broken traces: facts frozen at claim, every clone reported clean, and a root outside the managed ones.

## Across the fleet

**Reachable today.** Each machine that runs a nexus server cleans itself. That covers its AIs' directories, its
temp dirs and its own `~/.nexus-jobs`. The Studio and every machine where AIs live in nexus do this from this
release.

**Not reachable from the server.** Benches run commands for the AIs (`nexus_ssh` jobs, CI runners, bench folders)
but run no nexus server. The server has no ssh path of its own and should not get one for this. A `nova-fleet`
play is the right hand:

- Install the placed `nexus-server` on each bench.
- Add a timer (launchd or systemd) that runs `nexus-server housekeep-run` with that bench's folders as `--root`
  and its `~/.nexus-jobs` as `--jobs`.
- Write the log to the bench's home.

The run is the same code with the same checks. Only the roots differ, and they come from the inventory record, so
changing them is a record change and a play run. These are roadmap rows `fa-hk-benches` and
`fa-hk-status`.

**Rented machines and orphan volumes (design only).** These cost money, so deleting them is not housekeeping. The
fleet's rules already cover them: a rented machine past its return date is ended, and an unattached volume is
deleted, by the fleet admin through `nova-fleet`. The housekeeping run should only report. One step, to be built
later, reads `nova-fleet rented` and the provider's unattached volumes on the same timer, and writes a `listed`
line for each machine past its return date and each orphan volume. The admin is told from those lines. nexus never
calls a cloud API to delete anything (roadmap row `fa-hk-rented`).
