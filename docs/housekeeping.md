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
| whole clone | a git checkout, untouched for `clone_quiet_days`, clean, with nothing unpushed | **listed only** |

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
- **Uncommitted, stashed or unpushed work.** A clone with any of these is kept, even with clone removal on. nexus
  checks with `git status --porcelain`, `git stash list` and `git rev-list HEAD --branches --not --remotes`, with
  `GIT_OPTIONAL_LOCKS=0` so the check writes nothing.
- **Anything in use.** nexus keeps a directory when any process has its working directory, its program or an open
  file inside it (libproc on macOS, `/proc` on Linux). It also keeps anything touched within the quiet time
  (`quiet_hours`, default 24; `clone_quiet_days`, default 7, for clones). The newest file's time counts, not the
  directory's.
- **What a person marks.** A directory holding a `.nexus-keep` file is never removed, and nothing below it is
  searched. Paths in `housekeeping.keep` are skipped the same way.
- **Memory, cairns, logins, the server's stores.** These live outside the roots, or are not a removable class.
  `~/.nexus` cannot be a root.

## How one run works

1. **Scan.** nexus walks each root, up to 8 levels deep, never crossing into another file system or following a
   link. It lists every directory of a removable class that passes the checks.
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
time.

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
| `temp_prefixes` | the four above | Which temp directories are nexus's |

## The model

`models/Housekeeping.tla` models the run against an environment that changes while it runs: processes enter and
leave directories, files are touched, clones gain and lose work, and the disk fills. TLC checks these properties:

- Nothing is removed while in use, dirty, unpushed or within its quiet time.
- Nothing outside the roots is removed.
- Source is never removed.
- Clones are only listed when listing is the setting.
- A dry run removes nothing.
- Every removal is logged.
- Low space is always answered.

Each property has a witness that breaks it and is rejected: no check at claim, unpushed work removed, a path
outside the roots removed, a dry run that removes, and pressure ignored.

`tests/model/housekeeping_walk.cpp` drives the real `Run` and `Schedule` over a simulated file system on random
walks. TLC checks that each trace is a behaviour of `HousekeepingTrace.tla`. Three seeded faults in the code are
caught as broken traces: facts frozen at claim, every clone reported clean, and a root outside the managed ones.

## Across the fleet

A machine that runs a nexus server cleans itself: its AIs' directories, its temp dirs and its own `~/.nexus-jobs`.
A bench runs commands for the AIs (`nexus_ssh` jobs, CI runners, bench folders) and may run no server. It keeps house
with the same run, started by the fleet. The fleet is changed only by changing the record and running a play; ssh only
reads.

**A bench keeps house through the services play.** `nexus-server housekeep-run` takes everything a run needs on its
command line, so a bench needs only the program and a timer. The program is the bench's own nexus build, made as
[setup.md](setup.md) steps 1 and 2 say for a server, in a folder the hourly clean leaves alone (`~/nexus`). No
server has to run. The timer is one `services` row per bench, every 6 hours. The row's `argv` holds the bench's
folders as `--root`, so the roots are the record's. The `services` play writes the unit:

```sh
nova-config service add housekeep-bench-1 --machine bench-1 --every 21600 --actor <you> \
  --argv '["/home/nova/nexus/build/nexus-server","housekeep-run","--home","/home/nova","--jobs","/home/nova/.nexus-jobs","--temp","/tmp","--root","/home/nova/bench","--root","/home/nova/cards","--reason","timer"]'
nova-secrets exec --only NOVA_PG_PASSWORD -- nova-fleet services -- -l bench-1 -e nova_service_only=housekeep-bench-1
```

The run is the same code with the same checks. It is niced, removes only the classes above, and only lists whole
clones. Its lines go to `~/.nexus/server/housekeeping.log` on the bench, and its last run to
`~/.nexus/server/housekeeping.status`. A home cannot be a root (`rootFloor`). The login's top-level work clones are
the health play's hourly clean (nova-tools cmd/nova-fleet/README.md, "health"). On amd-2, a dry run over
`~/bench`, `~/cards`, `/tmp` and `~/.nexus-jobs` took 4 minutes and said `would remove 1 (11.5 MiB), listed 4
(822.7 MiB)`. A bench that later serves nexus (roadmap row `fn-l1`) keeps house on the server's own timer instead,
with its folders in `config.json` `housekeeping.roots`. Then the row is removed.

**Every machine's last run, in one place.** nova-fleet's `health` play reads the first line of each machine's
`housekeeping.status` into a `HOUSEKEEPING <machine> ...` line, or `HOUSEKEEPING <machine> none: no <file>` where no
run has happened yet. With `--check` and the `housekeeping` tag it changes nothing, and it reads the whole fleet from
the control node:

```sh
nova-secrets exec --only NOVA_PG_PASSWORD,AWS_ACCESS_KEY_ID,AWS_SECRET_ACCESS_KEY -- nova-fleet health -- --check --tags housekeeping
```

**Rented machines past their date, and unattached volumes, reported only.** These cost money, so ending or deleting
them is not housekeeping: the fleet admin does that by name. The same run of the health play reads, on the control
node:

- the record (`nova-fleet rented`): a `RENTED-PAST` line for each rented machine past its `return_by`;
- AWS, in every region the account has: a `VOLUME-UNATTACHED provider=aws region=<r> id=<vol> size=<n>GiB
  created=<time>` line for each volume in the `available` state, and a `VOLUME-UNREAD` line for a region that does
  not answer;
- then `COST past=<n> unattached=<n>`.

A read that cannot run shows `?` in the COST line, with why and the command that can. nexus never calls a cloud API
to delete anything. Latitude's volumes are not read: no fleet tool reads its storage API.
