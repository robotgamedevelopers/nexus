# Installed builds

**Setting nexus up on a machine for the first time? Stop here and follow [the setup guide](setup.md):
`build/nexus-server setup` places the build, writes the login items and starts everything. This page is for packaging
builds for many machines and for what setup does underneath; nothing on it is a step of a first install.**

Building `nexus-server` also builds the roadmap and Cairn helpers with Go. Stage
`nexus-roadmap` and `nexus-cairn` beside the server, with each tool's `LICENSE` as
`nexus-roadmap.LICENSE` and `nexus-cairn.LICENSE`. Both come from MIT-licensed nova-tools
commit `07c6fed583b731a8b2c285d771136d761da68002`. The drivers invoke them on demand.
Stage the nexus implementation of host reservations, `nexus-reserve`, beside the server as well.
On macOS stage the build tree's `Nexus.app` whole (`ditto`) at the top of the stage, with the links in `bin/` ("One
program" below); there is no separate `nexus-server.app` any more.
The server also builds `nexus-tools` (catalog, manuals and bundled resources) and `nexus-sandbox` (the project wall and host diagnostics). Stage both alongside the server, with their respective `.LICENSE` files. Stage `nexus-config` with its LICENSE for fleet records, and `nexus-sprint` with its LICENSE (`tools/sprint/LICENSE`, as `nexus-sprint.LICENSE`) for nova-sprint's verbs. Also stage `nexus-secrets`, `nexus-sops` and `nexus-age-keygen` in the same bin directory for per-account encrypted vaults. Run `python3 tools/secrets/stage.py build STAGE/bin` to copy the helpers and their license notices. The helpers start on demand. Stage `nexus-nova` (`tools/nova`, the nova-tools commands as MCP tools) beside the server too. nexus_fleet always runs the fleet's installed nova-fleet (the login's `~/.local/bin`, where `nova-fleet install` puts it, else the PATH), never a copy beside nexus-nova: its plays change the fleet, so they are the same plays every other caller runs.

For the fleet controller in `STAGE/drivers/fleet`, use relocatable CPython 3.13.18, uv 0.13.10, the Ansible 14.6.0 wheel and the pinned nova-tools Git repository. Prepare two independent pins for each platform from clean distributions whose archives you have checked against their published SHA-256. Record the SHA-256 of the unpacked uv executable and the digest of the entire freshly extracted Python tree, including its libraries and relative links. To compute the latter from a trusted reference extraction, run the following from the source root.

```sh
python3 -IB -c 'import runpy, sys, pathlib; print(runpy.run_path("tools/fleet/stage.py")["python_digest"](pathlib.Path(sys.argv[1])))' REFERENCE_PYTHON
```

Keep both values in the release profile, separate from the inputs being staged. Computing the expected digests from the incoming files during staging would defeat the check.

```sh
python3 -IB tools/fleet/stage.py STAGE --python-root PYTHON --python-sha256 "$PYTHON_SHA256" \
    --collections WHEEL --source REPO --uv UV --uv-sha256 "$UV_SHA256"
```

The packager verifies the wheel and both private tool copies before running either tool. It then checks versions, installs hash-locked dependencies and reads the plays from the pinned Git commit. The release includes its own Python, Ansible, both required collections, the plays and their roles. The packaged push-guard role uses the nexus helper on the target. Set `nexus_guard_binary` in the operator profile if its installed `bin/nexus-config` lives outside the login’s current nexus release. Verify the staged release with `python3 tests/driver/fleet_package.py STAGE`, and that its plays are the pinned commit's with `python3 -I tools/fleet/check_pin.py --fetch --stage STAGE` (CI's fleet-pin job holds `tools/toolkit/assets/fleet` to the same pin). The pin follows nova-tools main: move it, refresh `tools/toolkit/assets/fleet` and `plays.txt` from that commit, and restage `drivers/fleet`; a deploy carries the current build's `drivers/fleet` forward, so it is only as new as its last staging. For Linux role fixtures, compile the pinned upstream `cmd/nova-fleet` tests with `go test -tags=functional -c`. In a disposable Linux VM with loopback only, run `python3 tests/driver/fleet_roles.py STAGE SUITE` as an unprivileged login. The suite reads the installed plays and treats skips as failures. The separate `fleet_guest_services.py` fixture verifies a service from a native inventory record using the disposable guest’s systemd.

For fleet enrollment, archive a tested release built for the target OS and CPU. On the controller, copy the archive and that release’s original test evidence into the owner-only fleet profile. For example, from outside the staging directory:

```sh
tar -czf release.tar.gz -C "$stage" .
shasum -a 256 release.tar.gz
```

Record that digest as `releaseSHA256` in the `up` profile. Give each target platform its own profile and inventory. The target’s login must be able to run its user service manager. Linux uses the login’s systemd manager with lingering enabled. macOS uses the login’s active launchd GUI domain. The encrypted account vault and the controller’s runtime state belong outside the release tree. In the isolated Linux fixture, `tests/driver/fleet_guest_bootstrap.py` verifies cold enrollment, repeat enrollment and the installed tools. The default installs no PostgreSQL, Redis, runner, or standalone nova-tools service.

## One program

nexus is one program (Glenn, 2026-11-29: "I want a single Nexus.app executable. It runs in client mode by default. It
runs in server mode with a command line flag."). On macOS it is `Nexus.app`, whose executable is
`Nexus.app/Contents/MacOS/Nexus`; on Linux (and inside WSL2) it is `bin/nexus`. Which mode a start is
(`src/launch_mode.h`):

| start | mode |
|---|---|
| no argument (Finder, the Dock, the client's launch agent), or the window's options (`--server HOST`, `--windowed`, ...) | the window, exactly as before |
| `nexus server <verb> ...` (`nexus server <verb> ...` on Linux) | the server: every verb, flag, output and exit status `nexus-server` had |
| under the name `nexus-server` (a link to the program) | the server, the same: `nexus-server <verb> ...` keeps working |
| under the name `nexus-signin-open`, or a browser's name (`open`, `xdg-open`, ...) | in-app sign-in's stand-in for a browser |
| under the name `nexus-link-relay` | the window's link inside WSL2, for the native window on Windows |

The server word is a word, not a `--` flag, because the window already takes `--server HOST` (the machine whose server
it shows), and the window takes no word of its own, so the two cannot be confused. A Linux build without the window
(a server's: `NEXUS_WINDOW` off, the default there) says so for `nexus` with no server word, and exits 2; a Linux
desktop's build (`-DNEXUS_WINDOW=ON`) is the window too, a Wayland client, and its `nexus --toggle` asks the running
window to show or hide, which is what the desktop's shortcut runs (src/overlay_toggle.h).

No other program is built (Glenn, 2026-11-30: "The whole point is nexus is single executable"). A new command is a
word of this program, and what an AI uses is an MCP tool the server serves, never a program it runs. `build_unit_one_program`
holds it: every executable target of a configure is this program, a test (its sources under a `tests/` folder), or
on the list in `tests/build/one_program_check.cmake`, which only shrinks (`docs/roadmap.sexp`, `t-one-app`).

The server mode never touches AppKit: no application is made, so a server started by launchd or over ssh has no Dock
icon or menu (the bundle is also `LSUIElement`) and never takes the focus. Every server process the server starts
(`serve` from `new`, a `service-child`, a bus hook's `bus-deliver`) is started as `<this program> server <verb>`
(`src/server/home.h` `serverCommand`), so it is the server whatever the program is named; its helpers (the Go tools,
`nexus-claude-auth`, the sandbox's bwrap and socat) are found in the build's `bin/` (`helperDirOf`). The server runs only
its own build's `nexus-claude-auth`: the program carries the helper's SHA-256 from its build, and a helper with other
bytes (one copied from another build) is refused and never run, said in the server's log (`builds::helperOfBuild`,
`builds_unit_helper`); an older helper renews a login beside the server's renewer. That compiled digest is held only to
the program's own folder. A placed build's helper checked by another program (install's canary) is held to that
build's own manifest instead ("The canary", "Each build's own helper"), so no step compares one build's helper with
another build's digest. A refusal names the helper, its digest and whose digest it was held to, and a verified Claude
AI is not ready while its helper is refused, never checked without its verified login.

What runs as part of nexus on macOS, then, is Nexus.app and plain child processes it starts; no other application,
bundle or separately signed program:

| before | now |
|---|---|
| `nexus.app/Contents/MacOS/nexus` (the window, `com.robotgamedevelopers.nexus`) | `Nexus.app/Contents/MacOS/Nexus`, client mode |
| `bin/nexus-server` (its own program, `com.robotgamedevelopers.nexus-server`) | `nexus server`; `bin/nexus-server` is a link to the program |
| `bin/nexus-signin-open` (its own program) | the program under that name; `bin/nexus-signin-open` is a link |
| `nexus-link-relay` (its own program, Linux/WSL2 only) | the Linux program under that name; a link |
| `Contents/PlugIns/nexus-client-<rev>.bundle` | unchanged: the renderer, loaded into the window's own process (never a process of its own) |
| the Go helpers in `bin/` (`nexus-roadmap`, `nexus-cairn`, `nexus-reserve`, `nexus-tools`, `nexus-sandbox`, `nexus-secrets`, `nexus-config`, `nexus-sprint`, `nexus-nova`, `nexus-sops`, `nexus-age-keygen`, `nexus-policy`) and `nexus-claude-auth` (a script) | unchanged: plain programs the server and the drivers start on demand, children of the server; becoming verbs of the one program is `t-mh-tools-verbs` |
| the drivers (node, python and the harnesses they start) | unchanged: children of the server |

## Staging a build of the one program

The stage tree for `builds place` (each file as the build made it; the links relative, inside the tree):

```
Nexus.app/                         macOS: the build tree's Nexus.app, whole (ditto build/Nexus.app STAGE/Nexus.app)
bin/nexus -> ../Nexus.app/Contents/MacOS/Nexus     (Linux: bin/nexus is the program itself, the build tree's nexus)
bin/nexus-server -> nexus
bin/nexus-signin-open -> nexus
bin/nexus-link-relay -> nexus      Linux only
bin/nexus-roadmap, nexus-cairn, ... the helpers and their .LICENSE files (from the checkout: tools/<dir>/LICENSE); bin/sandbox/ on Linux
bin/nexus-claude-auth
drivers/, formats                  as before
drivers/source/                    the checkout's tracked files and NEXUS-SOURCE (setup stages them; docs/house.md)
```

`nexus server setup` (First install, below) stages, places and makes current all of this for you; by hand is for a
build going to several machines.

`builds place` requires `bin/nexus-server` to be the program or a link inside the tree that leads to an executable
file (`build_manifest.h` `programProblem`). The supervisor and a handover start a build by `current/bin/nexus-server
serve`, which every build has, one from before the one program included, so a rollback across this change starts the
build it rolls back to. A swap ("The swap" below) execs its target the same way, `<server dir>/builds/<hash>/bin/nexus-server
serve --dir <dir> --swap <fd>`, and the record's `binary` is the running program's own path. An exec of a path not named `nexus-server` (the
resolved `Nexus.app/Contents/MacOS/Nexus` or `bin/nexus`) carries the server word, `<binary> server serve ...`
(`src/server/swap.h` `swapArgv`), so a `--swap-back` lands in server mode and never opens the window; a path named
`nexus-server` carries none, as a build from before the one program does not know the word. The service files name the program itself with the server word: `supervise unit --kind
launchd` writes `<dir>/current/Nexus.app/Contents/MacOS/Nexus server supervise --launchd --dir <dir>` (with
`AssociatedBundleIdentifiers` `com.robotgamedevelopers.nexus`, so System Settings shows the agent as nexus's), and
`--kind systemd` writes `<dir>/current/bin/nexus server supervise --dir <dir>`. A build from before the one program
has neither path: after `back` to one, write that build's unit again (`current/bin/nexus-server supervise unit`)
before the next login or boot. The label stays `com.robotgamedevelopers.nexus-server`, and `~/.local/bin/nexus-server`
stays a link to `<dir>/current/bin/nexus-server`.

How nexus-server keeps the builds it runs from: each one immutable, complete, and switched to in one atomic rename.
This is placement, layer 2 of replacing a running server with a new build (docs/roadmap.sexp, `takeover-placement`):
it places builds and switches between them, and never starts, stops or signals a server, writes a service file or
touches the store. The code is `src/server/builds.h` (the verbs) and `src/server/build_manifest.h` (the text and the
decisions); the model is `models/placement/Placement.tla`.

## The layout

Under the server's directory (`~/.nexus/server`, or `--dir`):

```
builds/
  <hash>/                 a build, named by the hash of everything in it but its manifest
    bin/nexus-server      what a build is started by: a link to the one program (below), or in a build from before
                          it the server program itself; the helpers beside it, and bwrap and socat on Linux
    bin/nexus             the one program on Linux; on macOS a link to Nexus.app/Contents/MacOS/Nexus
    drivers/              the driver tree (drivers/claude/...)
    Nexus.app/            the one program on macOS, the window and the server (nexus.app/ in an older build)
    formats               the formats this build writes and reads (below)
    drivers/source/       the tracked files of the checkout it was built from, as they were, and NEXUS-SOURCE (the
                          commit, whether it held changes not committed, the version, how many files): what
                          nexus_source reads, so an AI reads the code that runs it (docs/house.md). Under drivers/
                          because a program from before it takes only bin/, drivers/, formats and Nexus.app/ at a
                          build's top: a build with its source stays one an older nexus-server places and reads.
                          Optional: a build staged from no git checkout has none, and runs the same
    manifest              every file, directory and link in the folder, with its hash
  pair-<c>-<p>/           a pair: current -> ../<c>, previous -> ../<p> (pair-<c>-none: no previous)
  active -> pair-<c>-<p>  the pointer: the one pair in force
  .tmp-*  .pair-*  .active-*  .gone-*
                          what an interrupted run left: removed by the next run that takes the lock
current -> builds/active/current
                          the stable path
```

Once a folder has its hash name it is read-only (directories 0555, files 0555 or 0444) and nothing writes it again;
a build is removed whole or not at all.

The stable path, `<server dir>/current`, resolves through the pointer to the current build, so every path that names
the running build goes through it and moves with one rename: the program on the PATH
(`<server dir>/current/bin/nexus-server`), a driver in the drivers file (`<server dir>/current/drivers/claude/...`),
and the application link (`<server dir>/current/Nexus.app`). `current` makes the stable link the first time; making
the PATH link, the drivers file and the application link is the install's (a later layer).

A running server finds its build from its own resolved path (`builds/<hash>/Nexus.app/Contents/MacOS/Nexus`,
`builds/<hash>/bin/nexus`, or in a build from before the one program `builds/<hash>/bin/nexus-server`), holds that folder's
lock shared for its life, and answers `status` with it: `nexus-server status` prints `SERVING` and `build <hash>` (or
`build none`, a program outside the placed builds, such as a build tree).
Each driver the server starts inherits that hold as descriptor 3, so a build stays held while any driver started from
it lives, also after the server has swapped to another build and adopted the driver: prune and remove keep it until
the last such driver ends.

## The manifest and the hash

```
nexus-build 1
tree 3f2a...                         the folder's name: the hash below
format store-record 3 3              the formats file, one line each
format store-snapshot 4 4
format config 2 2
format link 4 1
format driver-protocol 1 1
tested 3f2a... pass ctest: 412 tests, 0 failed
dir	bin
file	x	1834512	9c1e...	bin/nexus-server
dir	drivers
link	claude/main.js	drivers/main.js
file	-	2210	77ab...	formats
end
```

Each entry is a tab-separated line: `dir <path>`, `file <x|-> <size> <sha256> <path>` (x: executable), `link <target>
<path>` (a relative link inside the build). The tree hash is the SHA-256 of every entry line in path order: the
program, the whole driver tree and the formats file are in it, so a driver changed is another build. A manifest
without `end`, or whose tree is not the hash of the entries it lists, does not read, and the build is damaged.

## What binds tested to the content

A build is tested only by evidence that names its exact hash. Whatever ran the tests writes, after they passed:

```
nexus-test-evidence 1
tree <the hash `nexus-server builds hash <tree>` printed for the tree that was tested>
result pass
run <one line: what ran, and its counts>
```

`place --evidence` hashes the tree as it copies it and refuses evidence for any other hash: a file changed since the
tests (the driver tree among them) is other bytes, and evidence for another tree is not this one's. The `tested` line
goes into the manifest, which names the same hash, inside the read-only folder named by that hash; `current` reads the
whole folder back against the manifest before it switches. So the mark cannot cover the program but not the driver,
cannot be stale (it lives in the folder whose bytes it names), and cannot be added later to a build placed untested:
that build is removed and placed again.

## The formats rule

The formats file lists `format <name> <writes> <reader>`: the version the build writes, and the oldest reader that
can read it (`nexus-server builds formats` prints this program's). `current` refuses, in one line, a build that cannot
read what the current one writes: for each of `store-record`, `store-snapshot` (store/store.h) and `config`
(accounts.json and ais.json), the current build's `reader` must be at most the target's `writes`. The link's state
format and the driver protocol are agreed between their two ends at each connection, and are listed but not checked.

When `current` downgrades `writes` on any checked format (including a multi-hop step such as `5/5 -> 5/3 -> 3/3` where
the adjacent versions pass `formatsRefusal`), and whenever `back` switches to an older writer or past a format bump,
`builds` also inspects what `<serverDir>/store` and `<serverDir>/nexus-config/{accounts,ais}.json` hold on disk
under the store's shared lock (`src/server/builds.h` `readDiskFormats`, `diskFormatsRefusal`; refused while a running
server holds the store open for writing):

- If a newer build (`5/5`) failed or stopped before writing a format-5 record or snapshot, the store on disk still
  needs only reader `3`/`4`, so `nexus-server builds back` to `3/3` succeeds.
- Once a record, snapshot or config file on disk requires a reader higher than the target build's `writes`, both `back`
  and `current` refuse (exit 3), naming the build, the format, the record or file and both versions.
- `nexus-server store check --for <build-hash>` runs the same non-mutating check on demand (exit 0 when `<build-hash>`
  can read the store and config on disk, exit 3 when refused).

## The lock

Every verb that changes anything takes `flock(LOCK_EX)` on the builds directory's own descriptor, waiting up to 60 s
(then exit 4), and holds it until it ends; the OS releases it however the process ends. Where it is is checked as the
store's lock is (store/fs.h): a network or FUSE filesystem is refused, and so is one where a second exclusive lock is
granted. Under the lock the directory is synced first (so that a rename an interrupted run made is durable before it
is judged), and then every leftover is removed: only the lock's holder makes `.tmp-`, `.pair-`, `.active-` and
`.gone-` names and pairs, so whoever made one has ended. `list` and `verify` take the lock shared.

## Placing

`nexus-server builds place <tree> [--evidence <file>]`, step by step (the model's names), and what a crash between
two steps leaves:

| step | what it does | a crash after it leaves |
|---|---|---|
| lock, settle, clean | the lock; fsync the directory; remove leftovers | the builds as they were |
| mktmp | `mkdirat .tmp-<pid>-<n>` | a leftover, removed by the next run |
| write (per part) | each file: `openat(O_CREAT\|O_EXCL\|O_NOFOLLOW)`, every byte hashed and written, `fchmod`, `F_FULLFSYNC`/`fsync`, `close` checked; links by `symlinkat`, directories by `mkdirat` | a leftover |
| manifest | the evidence checked against the tree's hash (refused: the folder is dropped); the manifest written and synced | a leftover |
| sync | directories made 0555 from the leaves up, each synced, the folder last | a leftover |
| verify | every file read back against the manifest, nothing more | a leftover |
| rename | one `renameat(.tmp-…, <hash>)`; a build already under the name is kept and this copy dropped | the build under its name, whole (it was synced before), or the leftover |
| syncdir | fsync the directory | the build, durable |
| unlock | | |

Placing never changes a build already placed or which build is current. Every call's result is checked: a failed
write, sync, close, rename or link (a full disk among them) is said in one line, exit 1, and the folder is dropped.

## Switching

`nexus-server builds current <hash>` (and `back`, which makes previous current):

| step | what it does | a crash after it leaves |
|---|---|---|
| lock, settle, clean | as placing | the old pair in force |
| check | the target placed, read back whole, tested, and the formats rule kept; the stable link made if it is not there | the old pair |
| pmk, psync | `.pair-<pid>-<n>/` with the links `current -> ../<target>` and `previous -> ../<current>`, synced | the old pair; a leftover |
| prename, pdsync | renamed to `pair-<target>-<current>`; fsync the directory | the old pair; a pair not in force (a leftover) |
| anew | `symlinkat(pair-<target>-<current>, .active-<pid>-<n>)` | the old pair; a leftover |
| arename | THE switch: one `renameat(.active-…, active)` | the old pair or the new, never a mix |
| async | fsync the directory | the new pair, durable |
| unlock | | |

Current and previous change together, in that one rename: there is no moment when one has moved and the other has
not, and previous is always the build that was current before (`PrevIsLastCurrent`).

## Retention

`prune [--keep <n>]` removes every build but current, previous and the n (default 2) most recently placed of the
rest; `remove <hash>` removes one (never current or previous). Each, under the builds lock: the folder's own lock tried
exclusive without waiting (refused: a running server holds it shared, and the build is kept), the folder renamed to
`.gone-…`, the directory synced, the folder's lock released, the folder removed. A server starting from a build being
removed does not start (its shared lock is refused, or its folder is no longer under the name).

## The verbs

`nexus-server builds help [<verb>]` prints each verb's steps, outputs and exit statuses: `place`, `hash`, `formats`,
`list`, `verify`, `current`, `back`, `prune`, `remove`. Exit statuses: 0 done (or nothing to do, said so); 1 a
filesystem call failed, a build is damaged, or locks cannot be trusted where the directory is; 2 usage; 3 refused by a
rule (untested, the formats rule, not placed, in use, a tree a build cannot be, evidence for other bytes); 4 the lock
was held for the whole wait. Every failure is one plain line on standard error.

```
$ nexus-server builds hash ./stage
3f2a...
$ nexus-server builds place ./stage --evidence ./stage.evidence
placed 3f2a... tested
$ nexus-server builds current 3f2a...
current 3f2a...
previous 9be0...
$ nexus-server builds list
9be0... previous tested - formats:store-record=3/3,store-snapshot=4/4,config=2/2,link=4/1,driver-protocol=1/1
3f2a... current tested in-use formats:store-record=3/3,store-snapshot=4/4,config=2/2,link=4/1,driver-protocol=1/1
```

## The privacy grant (macOS)

On macOS the AIs' drivers (node, python, codex, agy and what they start) read protected places, such as an external
volume under `/Volumes`, only under a privacy grant: **Full Disk Access** (or **Removable Volumes**) given to
**Nexus.app** once, in System Settings > Privacy & Security. Without it they get "Operation not permitted". It is the
one grant nexus asks for: the window and the server are one program with one identity, so a grant to Nexus.app (Full
Disk Access, notifications, anything else macOS asks for) is a grant to both.

nexus never puts up the prompt itself. Before it opens an AI's directory (or an old home it reads) on another
volume, a network volume or in Documents, Desktop or Downloads, the server asks macOS privacy what is recorded for it,
without a prompt (TCC's preflight: Full Disk Access, then the place's own grant). Until the answer is granted it opens
nothing there and starts no driver: the AI is not ready, with this grant as the fix (`nexus-server check-ais` says
the same). The first access with nothing recorded is what puts up the prompt, whether from the server's check, the
driver, its shell or a sub-agent (t-fa-subagent-cwd, Johnny): all of them are the server's responsibility, below, so
once the grant is made none of them asks again. Measured on mini-m5, 2026-12-04, with a disk image attached at
`/Volumes`: `check-ais` run as its own responsible process (launchctl submit) said not ready with the grant to make,
and tccd logged no prompt.

Whose grant it is: launchd makes an agent's own process responsible for everything it starts, and children inherit
that unless they disclaim it, so the server's supervisor (`nexus server supervise --launchd`, the launch agent's job)
is responsible for `serve`, every `service-child`, the bus hooks, in-app sign-in's helper, the Go helpers and every
driver: all are Nexus.app's executable or plain child processes of it, none an application of its own. Measured on a
Mac with `responsibility_get_pid_responsible_for_pid` (before the one program): every one of them names the
supervisor, and the supervisor's own path is the resolved one. Measured again on the Studio, 2026-12-04, with a Grok
AI whose directory is on `/Volumes`: its driver (Python.app), grok, grok's `nc` to the tool socket and the git its
shell ran all name the supervisor, Nexus.app. Nothing in nexus disclaims responsibility. The window,
started by its own launch agent or from Finder, is the same program, so the same grant covers what it reads.

Why the grant lasts across builds: TCC (macOS privacy) records a grant with the program's designated requirement and
checks it at each access, and it knows a program by one of two names. A program outside an application bundle is
known by its path, whatever its signature: measured 2026-11-29 on the Studio (PR #180), a build signed with the team's
Apple Development identity asked as `Sub:{.../builds/<hash>/bin/nexus-server}` with "Auth Right: Unknown" for
Removable Volumes, and the dialog (UserNotificationCenter) came up, after every build was placed. That dialog took the
keyboard from the app that had it, the nexus window included: the "focus leaves nexus" of 2026-11-29. A program in a
bundle is known by its bundle identifier, wherever the bundle is (`Sub:{com.robotgamedevelopers...}`, measured with a
probe bundle run from a temporary path and through a symbolic link), and so is every child it is responsible for.

PR #180 made a second bundle for that, `bin/nexus-server.app` (`com.robotgamedevelopers.nexus-server`,
`LSBackgroundOnly`), which the launchd supervisor exec'd into. The one program folds it into Nexus.app: the program
the launch agent runs is the executable of Nexus.app itself (`current/Nexus.app/Contents/MacOS/Nexus server
supervise`, or an older agent's `current/bin/nexus-server supervise` through the link to it), so the supervisor and
everything it starts are known to TCC by Nexus.app's bundle identifier, in every build, with no copy and no exec.
Server mode keeps what `LSBackgroundOnly` gave: it makes no application, so it has no Dock icon, no menu and never
becomes active (Nexus.app is also `LSUIElement`, and only the window's mode makes an application).

The build signs Nexus.app (cmake/package_client_module.cmake, cmake/macos_signing.cmake) after every link with:

- the identifier `com.robotgamedevelopers.nexus` (`NEXUS_SIGN_ID`, also the bundle's identifier), and
- the designated requirement `identifier "com.robotgamedevelopers.nexus" and anchor apple generic and
  certificate leaf[subject.OU] = <team>`: the identifier and the team, no cdhash and no certificate name, so a rebuild
  and a renewed certificate of the same team both satisfy it.

So the grant is made once, and every later build, and every copy of the app (the placed build's
`~/.nexus/server/current/Nexus.app` the launch agent runs, and the window's `~/Applications/Nexus.app`), keeps it.
`codesign -d -r- ~/.nexus/server/current/Nexus.app` shows the requirement; two builds of different source show the
same one.

Until the one program the server was signed apart, as `com.robotgamedevelopers.nexus-server`: a grant made to
**nexus-server** does not carry over to Nexus.app, so the move to the one program needs the grant once more, to
Nexus.app, and the old **nexus-server** entry can then be removed.

The identity is `NEXUS_MAC_SIGN_IDENTITY`:

- `auto` (the default): the first, by name, of the keychain's valid "Apple Development" identities
  (`security find-identity -v -p codesigning`). The configure signs a trial file with it and says which identity and
  team it found. Configure in a login session: from ssh the login keychain is locked (`errSecInternalComponent`), and
  the configure warns and signs ad hoc.
- `-`: ad hoc. **What it costs:** every build is a new program to macOS, so the grant must be made again after every
  build is placed, and until it is, drivers cannot read protected places. A machine without an identity, and a CI run
  (`CI` or `GITHUB_ACTIONS` set), sign ad hoc.
- a name or SHA-1: that identity; the configure fails if it cannot sign.

Signing happens at link, before the build is tested, staged and placed: the bytes tested are the bytes hashed and
placed, and `place` and `verify` read them back as any other file. A real signature differs on every signing, so two
builds of the same source have different hashes (two placed builds, not one); nothing relies on their being equal.
Signing requests no timestamp. With an Apple Team ID, the build signs the app and renderer with
`--options runtime,library` for the hardened runtime and
[macOS library validation](https://developer.apple.com/documentation/bundleresources/entitlements/com.apple.security.cs.disable-library-validation).
This applies to the server too, since it runs from the same executable. Team builds reject renderer sections for
eager initializers, non-lazy Objective-C classes and categories. Local and ad hoc builds report these as warnings.

The window keeps the copied module open through verification and checks its file identity and metadata before
and after loading. These checks cannot rule out a temporary swap between observations. On team builds, macOS
checks the signer at load. The window also checks the running process's library validation flags and compares
the mapped CodeDirectory hash with the hash it verified from the module file before calling the renderer entry
point. An unavailable hash or unconfirmed validation leaves the previous renderer active. A different same-team
module's initializers could already have run inside `dlopen` before the window detects a mismatch.

**Local signing and ad hoc builds** have no Apple team. They retain package and file checks without a team
match at load. An ad hoc install also lacks the updater's signer pin. These builds trust the local user.

**The one-time grant:** System Settings > Privacy & Security > Full Disk Access, the + button, then the application
`~/.nexus/server/current/Nexus.app` (in the open panel, Command-Shift-G and paste the path; Command-Shift-. shows the
hidden folder). The list then shows **nexus**. Turn it on, and restart the server (`nexus-server handover` to the
current build, or `launchctl kickstart -k gui/$(id -u)/com.robotgamedevelopers.nexus-server`; on Linux `systemctl --user
restart nexus-server`) so the supervisor starts
under it.

## The model and its tests

`models/placement/README.md` lists the model's variables, actions, invariants and liveness, its reversed witnesses,
and the trace walk that binds the code to it. The tests: `builds_unit_*` (unit: the text and the decisions),
`builds_functional_*` (functional: real files, real crashes), `tlc_placement_*` (the model, its witnesses and the
walks).

## Handover

Layer 3 (`docs/roadmap.sexp`, `takeover-handover`; `src/server/handover.h`, `src/server/drain.h`,
`models/handover/Handover.tla`) replaces the running server with a placed build under an OS lock, keeping durable
step-by-step state on disk so a handover cut anywhere resumes from what is on disk.

Under `<server dir>/`:

```
handover/
  gate                    writers' gate (store/fs.h)
  state                   active handover record (absent when no handover is in flight)
  .state-*                interrupted state write, removed by the next holder after syncing handover/
```

`handover/state` is written through a synced `.state-*` file, renamed over `state`, with `handover/` synced before each
stage acts:

```
nexus-handover 1
target 3f2a...
previous 9be0...
stage switching
end
```

`stage` is one of `switching`, `draining`, `starting`, or `rolling-back`; `previous` is `none` when no working build
was current before.

### Steps and crash recovery

Every `nexus-server handover <hash>` or `nexus-server handover [resume]` takes `flock(LOCK_EX)` on `handover/`'s own
descriptor (checked with `unlockable_filesystem` and `locks_kept`), syncs `handover/`, removes `.state-*` leftovers,
and inspects `handover/state` first:

1. **Unfinished `handover/state` present**: whatever command acquired the lock finishes resuming that interrupted
   handover first before starting any new target, so `previous` (the last working build) is never overwritten by a
   broken build that never reached `SERVING`.
   A new `handover <hash>`, before anything changes, asks whether the supervisor that will start the target can read
   it: where a launchd agent's `supervise` job runs a build other than the target, that build's own
   `builds verify <hash>` must pass. If it does not, the handover is refused, says so, and names `nexus-server install
   <hash>`, which starts a supervisor of the target's own build. An older supervisor that cannot read a newer build
   finds it damaged and halts, and then nothing serves (`ServingOrRestarting`, witness `HStarterUnread`).
2. **`switching`**: switches `builds/active` atomically to `(target, previous)` (`Builds::makeCurrent`).
3. **`draining`**: asks the running server on `server.sock` to `drain` (`nexus-server drain`). While draining, the
   server keeps answering `SERVING` (`build <hash> draining`) and serving open windows until it reaches a quiet point:
   no session has an open turn, a starting driver, or a background agent its driver reports (`child-agents`). Then it
   closes `server.sock`, ends its drivers, and exits `75` (`EX_TEMPFAIL`). An upgrade never interrupts a working AI
   (`docs/roadmap.sexp`, `t-takeover-no-interrupt`; `NeverCutsWork` in `models/handover/Handover.tla`): work still
   running when the 10-minute drain deadline passes is not cut. The server withdraws the drain, says so in its log,
   and serves on; the handover then switches `builds/active` back to the build still serving, clears
   `handover/state`, and exits `6` (deferred), with nothing stopped. `nexus-server handover <hash> --interrupt` is the
   operator's override: it gives a draining server 10 s to reach a quiet point by itself, then stops it and the work it
   kept with `handover-stop`, which exits `75` and leaves no `supervise/stopped` (a server from before `handover-stop`
   is sent `stop`, and every start clears the marker that leaves). `--interrupt` never asks a swap: the target is
   started fresh, so the override never rests on the running build reading the target (`InterruptNeverSwaps`). A
   server from before
   `drain` is stopped with `stop`. A server from before the quiet point (one that counts only open turns and exits at
   its deadline) still does that: the first handover away from it can end background agents.
4. **`starting`**: starts `<server dir>/current/bin/nexus-server serve --dir <server dir>` and waits up to 30 s for
   `status` to answer `SERVING` with `build <target>`. Where a launchd agent in the person's gui domain runs
   `nexus-server serve` or `supervise` for this server directory (any plist in `~/Library/LaunchAgents`, whatever its
   label, loaded in `gui/<uid>`), the server is started by that agent (`launchctl kickstart gui/<uid>/<label>` for a `supervise` job, which a
   `-k` would kill along with a server that was slow to answer; `kickstart -k` for a `serve` job),
   never forked from the session that ran `handover`: from ssh or a room's shell that is a Background session, whose
   login keychain is locked, so a server forked there gives every AI a session where gh and keychain reads fail, and
   the agent then starts again every `ThrottleInterval` and exits because the socket is held
   (`src/server/launch_agent.h`). Only the agent's own job (launchd's `XPC_SERVICE_NAME` is its label), a machine with
   no such agent loaded, and Linux fork the server themselves.

   An agent whose job is `nexus-server supervise` starts the server only while `handover/`'s lock is free: its
   supervisor waits while a handover holds the lock, then resumes `handover/state` itself (below, Supervision step 1),
   forking the build as the agent's own job. So once `starting` is synced, `handover` kicks the agent, releases the
   lock to that supervisor, and waits without it until `handover/state` is gone: the supervisor has started `target`,
   or, when `target` fails, rolled back and started `previous` (step 5, done by the supervisor). `handover` then
   reports what serves: `0` for `target`, `5` for `previous`. If it had first resumed another's interrupted handover,
   it takes the lock again and goes on with its own. If no supervisor finishes within 150 s, `handover` exits `1` and
   `handover/state` stays for the supervisor or `nexus-server handover resume` to finish. Until 2026-11-29 `handover`
   held the lock while it waited, so the supervisor never started anything: the start and then the rollback's start
   both timed out (`did not answer SERVING within 30000 ms ... rollback ... failed`), and the supervisor rolled back
   only after `handover` had exited (`StartServes` and the `hold_lock_start` witness in
   `models/handover/Handover.tla`). An agent whose job is `serve` starts the server at once, and `handover` waits for it
   under the lock as before.

   The `handover` that runs is the binary invoked, usually the build handing over (`current/bin`). A build from before
   this fix holds the lock: hand over to the first build with it by running that build's own binary,
   `<server dir>/builds/<hash>/bin/nexus-server handover <hash>`.
   A start clears `supervise/stopped` and a supervisor never honours it while `handover/state` is unfinished:
   until 2026-11-29 `--interrupt` stopped the old server with `stop`, which wrote the marker, so the supervisor the
   start was handed to exited `stopped` and launchd, seeing a clean exit, started nothing (`ServingOrRestarting` and
   the `HInterruptMarksStopped` witness in `models/handover/Handover.tla`).5. **`rolling-back`**: if `target` exits non-zero or does not answer `SERVING` in time, any hung started child is
   ended, `rolling-back` is synced to `handover/state`, `builds/active` is switched back to `previous`, `previous` is
   started until it answers `SERVING`, and `handover/state` is removed and synced.

Exit statuses of `nexus-server handover`: `0` ok (for `resume`, recovered to `SERVING`); `1` failed; `2` usage; `3`
refused (not placed, untested, incompatible formats, no current build); `4` lock busy; `5` target failed to serve and
rolled back to `previous`; `6` deferred: work outlasted the drain, nothing was cut, and the old build serves on (hand
over again at a quiet point, or with `--interrupt`).

Handover does not touch `<server dir>/policy.bundle.json`. If the server has one, apply it again from the new build's
commit after the handover ([docs/policy.md](policy.md#after-deploying-a-build)); until then the new build warns at
its start and on `nexus-server status` that the applied bundle is not the one it packages.

### The swap

A drain waits for a quiet point, and an AI whose background agents run for hours never has one: the handover defers, or
the deploy stops the server and every turn and agent with it (the studio, 2026-11-28: nine installs, each ending session
1's six background agents and leaving a `/model` pair in the transcript that Glenn never typed). So where it can, a
handover **swaps** instead (`docs/roadmap.sexp`, `t-takeover-no-interrupt`; `SrvSwap` in
`models/handover/Handover.tla`): the running server replaces its own build in place, and nothing it runs ends.

- **When.** In the `draining` stage, when the running server is of a build that takes a swap and the target's
  `formats` file states `server-swap` at version 1 or later (the line `format server-swap 1 1`), the handover asks the server `swap <hash>` instead of `drain`. A server from
  before the swap answers the request as unknown, and is drained as before. A target without `server-swap` is never
  swapped to: its image would leave the drivers it was handed running with nothing holding them and start new ones
  beside them (`NoOrphanDriver`, witness `HSwapToOlder`).
  A swap asked of a server already draining (a supervisor's drain) sets the drain aside: a draining server never
  finishes a usage refresh, so its swap point would never come (`SwapNotDraining`, witness `HSwapKeepsDrain`; the
  studio, 2026-11-30, where a rollback's swap back waited until the supervisor killed the server).
- **The server's steps.** It answers at once, from the target's manifest (placed, tested, its formats), and reads the
  target back against its manifest (every byte hashed: seconds for a build of a gigabyte) on a thread of its own, never
  on its loop. Then at the end of a round of its loop (no batch held, nothing staged
  for a driver unwritten) with the target read back whole, no driver starting (its hello not yet read), no secret request open, no pasted value held
  until its file is written, no sign-in running (one being cancelled included), no usage refresh or config push
  running, no `stop-turn` waiting and no stop taken (its swap point; it waits for one up to the drain's deadline), it
  closes and removes its control socket, ends
  its bus listeners (delivery retries through nova-bus, as at any stop), writes the swap record to an unlinked file,
  clears close-on-exec on what it carries, and execs `<server dir>/builds/<hash>/bin/nexus-server serve --dir <dir>
  --swap <fd>` (the link that is the one program in server mode by its name, or an older build's own server: "Staging
  a build of the one program"). The process stays the same process: its pid, its store lock (the open descriptor of the store's
  directory, never closed), its children (every driver and every service), and its login session, so a keychain that
  was readable stays readable.
- The server writes swap record version 1 for sessions carrying ordinary prompts. An open, queued, waiting or steered
  Codex native goal command requires version 2, so the receiver can distinguish it from identical literal input.
  The build advertises `server-swap 2 2` because reading its largest record requires a v2 reader. It can read both versions.

- **The swap record.** Versioned text (`nexus-swap 1` or `nexus-swap 2`): the build swapped from and its binary; the store lock's
  descriptor; for each driver, its session, pid, the descriptors of its standard input and output, the bytes not yet
  written to it, the part of a line read but not yet whole, and its supervisor's whole state (the open turn, what was
  written into it, the queue it reported, its hello's features, its model and effort as started); and for each service,
  its name, its helper's pid and lifetime socket and its schedule.
  A line written only when set reads in every build of version 1 that knows it, and is absent otherwise: `continuing`
  (the AI's text gathered goes on a block a message taken into the turn cut, `Supervisor::continuing`), and
  `sign-in-held` with the `sign-in-account` line after it (starting is held for a sign-in, `Supervisor::signInHeld`,
  so an admin's start after the swap still never asks for a login). A build from before one refuses a record that has
  it, and the swap goes back, as below; one without them reads everywhere.
- **The new image.** Before anything else it reads the record and checks it (its version, every descriptor open and of
  the kind named). It takes the store lock from the inherited descriptor and never opens the store again, replays the
  store, listens, and adopts each driver and service as they were: no driver is started, no prompt is written again
  (`PromptOnce`), no `settings` line and no "please continue" is sent, and nothing is shown in any conversation
  (`NothingAsPerson`). A turn in progress reads on from the byte where the old image stopped, and its background
  agents never notice (`SwapKeepsWork`). It logs `swapped from <hash>: <n> drivers, <m> services adopted`.
- **The record names only open sessions, and no entry costs another.** A session archived (Command-W) keeps its
  supervisor in the drivers after its driver has exited, and the store finds no closed session: so the record names a
  closed session's supervisor never, and there is no swap point while a closed session's driver is still ending. An
  entry the new image cannot adopt anyway (a session its store does not hold, a reader state that does not restore) is
  dropped with a line in the log, `the swap record's entry for this session is dropped: <why>`, and every other driver
  is adopted; the build gone back, should it come to that, does the same. Nothing of a dropped entry is touched until
  the image serves, so a refusal before that hands the build gone back the record whole, every descriptor open. Then
  its driver's whole tree is ended as any driver's end (its background jobs in groups of their own too), its exit is
  collected when it comes and never waited for (one still running after the grace is said in the log), and a session
  the store still holds is started as a start starts one, its open turn recovered by a fresh driver. A swap point
  waiting on a closed session's ending driver names it and how long since the close; past the swap's deadline the
  swap is given up and the server drains, as for any swap point that does not come. Until
  2026-12-05 one such entry refused the whole record: on the studio a session archived at 02:17 was named in the record
  of the swap at 02:24, both images refused it, and every driver ended with the server, a turn and four background
  agents among them (`models/SwapAdopt.tla` `RecordHeld`, `SwapKeepsAdoptable`, `NoOrphan`; witnesses
  `WSwapAdoptRecordClosed`, `WSwapAdoptAllOrNone`, `WSwapAdoptBefore`, `WSwapAdoptClosedLive`, `WSwapAdoptDropEarly`,
  `WSwapAdoptDroppedIdle`; bound by
  `swap_adopt_walk`). A swap that ends the server all the same is never reported as a quiet point: the handover says
  the server it asked to swap ended without serving again, and `install` fails (exit 1) saying the drivers' work was
  cut, even though the target serves.
- **An adopted driver retires at idle.** An adopted driver still runs the old build's code and was told the old
  build's helper paths, so it is ended quietly at its next idle point: no turn open, nothing queued, no child agents,
  its harness not busy, and no sign-in it asked for waiting (at the adoption itself when it is already idle, else when
  its turn or its agents end). It is closed as a stop is, nothing is shown, the activity stays grey, and its exit is
  neither a failed start nor a crash; the next prompt or bus wake starts a fresh driver from the new build that resumes
  the conversation, and a prompt that arrives while it ends waits for it. It logs `driver <pid> retired at idle: it
  runs build <old>, the server <new>` (`Supervisor.tla` `RetireStale`, `StaleRetireNeverCutsWork`,
  `StaleEventuallyFresh`; witnesses `WSupStaleCutsTurn`, `WSupStaleNeverRetired`). Until 2026-12-01 an adopted driver
  kept the old build forever.

  Only a driver whose harness reports every kind of live work it runs between turns is retired, since idle with no
  agents and not busy has to mean nothing runs. By default that is the rpc driver's harnesses, `codex`, `muse`, `grok`
  and `antigravity`: the driver keeps a harness's process past its turn only while child agents or background
  programs it counts run or their results wait, and says busy all that while; otherwise it ends the process before
  the turn's done. A Codex code-mode cell, which Codex 0.167.2 reports to no one, ends with the app server at its
  turn's end (`drivers/rpc/fixtures/codex-0.167.2-code-mode-cell.json`). Never `claude`: Claude Code keeps Monitor
  watchers and session schedules (CronCreate, ScheduleWakeup, `/loop`) alive between turns, and its driver reports
  neither. A driver of any other harness runs the old build until its next natural restart (`Supervisor.tla`
  `reports`; witness `WSupStaleHiddenCut`, a retirement that trusts a harness that hides work).

  The server's config changes the list: `retire-at-idle codex muse` names the harnesses, `retire-at-idle none` keeps
  every adopted driver. An AI whose entry in `ais.json` says `"retire_at_idle": false` is held: its adopted driver is
  kept while the entry says so, and a reload that lifts it retires the driver at its next idle point
  (`docs/accounts.md`; `Supervisor.tla` `hold`). `nexus-server stale` lists each adopted driver still running and why
  it is kept, one line each: `session <id> <ai> (<harness>): driver <pid> runs build <old>, kept: <why>`.
- **A swap refused.** A request it cannot carry out (the target not placed or not tested) is answered `ERROR` with the
  reason, and the server drains instead, exactly as it would have been asked to. A swap taken whose target does not
  read back whole, or with no swap point before the deadline, is given up in the log, and the server drains.
  An exec that fails returns to the old image, which says why in its log, listens again and drains. A new image that
  refuses the record execs the old binary back with it (`--swap-back`), which adopts it all again and drains. In every
  one of these nothing it runs ends.
- **What the swap point keeps.** The record carries the drivers, the services, the store's lock and the directory, and
  nothing else, so the swap point waits for whatever else the server holds: a pasted value held for its file (it has
  one chance), a sign-in's process being cancelled, a config push's child (`ExecDropsNothing` in
  `models/SwapPoint.tla`, witness `WSwapPointHeld`). A stop taken in a round (`stop`, a handover's stop, a signal)
  wins: that round never execs and the server ends (`StopWins`, witness `WSwapPointStop`). Until 2026-11-30 the exec
  dropped these and could override a stop. `swap_point_walk` drives the server's own decision through random rounds,
  and TLC checks each trace against `SwapPointTrace.tla` and rejects the walks of both faulty fillings.
- **The read-back off the loop.** On the studio, 2026-12-04, the read-back of a 1 GB build (11,826 files) ran inside
  the `swap` request, on the loop: the request's answer came after its asker had stopped reading, and every `status`
  probe and window waited behind it. The read-back now runs on a thread (`SwapCheck` in `src/server/swap.h`), the swap
  point waits for it whole, and the last look before the exec compares each entry's kind, size and mode with the
  manifest without reading bytes. `ControlAnswered` (witness `WSwapPointInline`) and `ExecOnlyWhole` (witness
  `WSwapPointUnchecked`) in `models/SwapPoint.tla`; `swap_point_walk --faulty-inline` is rejected.
- **A crash once exec'd.** A target that crashes after the exec ends the process as any crash does: the drivers' pipes
  close, they end, and their open turns are cut and shown as cut (sequence rule 9 of `docs/driver-protocol.md`). The
  handover then starts the target and rolls back to `previous` as for any target that fails to serve (`SwapCrashed` is
  the one exemption from `NeverCutsWork`). Placed builds carry test evidence, so this is a broken build, not a deploy's
  ordinary path.
- **`status`.** A server that takes a swap answers `status` with a third line, `pid <n>`, which a swap leaves the same,
  with ` swapping <hash>` while a swap it took waits for its swap point; it is not `draining` then (it ends only by the
  swap, or, the swap given up at the deadline, by draining). A drain asked before the swap (by a supervisor, or a
  handover before this one) is set aside when the swap is accepted, as Handover.tla's DrainStep has it: a swapping
  server goes on serving everything a draining one stops (the usage refresh, the bus listeners, the health check), and
  a usage refresh already running is always finished, so nothing it holds keeps the swap point away. Until 2026-11-30 a
  swap asked of a draining server waited for a usage refresh nothing would ever finish, and never came. The handover waits while it says `swapping`, and while
  the control socket is gone during the exec it waits on that pid rather than concluding the server is down. A `swap`
  with no answer (the server busy past the socket's 4 s) may have been taken, so the handover waits on that pid the
  same way and starts nothing beside it (the studio, 2026-12-02: the gap read as a server gone, and a start was asked
  mid-swap). A probe that connects and gets no answer within the socket's 4 s is a server whose loop is held: it holds
  its socket, so it is neither exec'ing nor gone. The handover waits for it under the drain's own deadline, never the
  exec's 30 s (that limit runs only while no socket answers at all), starts nothing beside it, and past the drain's
  deadline fails saying the loop is held. It succeeds only when `status` reports the target build serving, not
  draining (`NoFailMidSwap` in `models/handover/Handover.tla`, witness `HHeldIsGap`; the studio, 2026-12-04: a loop
  held some 30 s took the `swap` late and swapped to the target, while install had timed the silence as the exec's
  gap and exited 1).
- **The supervisor.** The launch agent's or systemd's supervisor sees its child go on serving. It judges a child stale
  by the build the child reports on `status`, never by the build it spawned, and looks again just before it drains
  (a swap may have finished between its look and the handover's lock coming free), so it never drains a swapped child
  that serves `current` (`NeverDrainsCurrent` in `models/supervision/Supervision.tla`, witness `SSwapDrainsCurrent`).
  Its start takes a child it spawned serving whatever build the child reports, so a swap that comes before the start
  has seen its child serve is kept, and a stop is answered at once (witness `SSpawnWaitsSpawned`).
  A drain it asks of a stale child ends the child only at a quiet point; past the drain's deadline a child that still
  answers SERVING withdrew it, and the supervisor watches on and kills nothing (`SupNeverCutsWork`, witness
  `SDrainKills`). Only a child that no longer answers is ended. A build whose supervisor does this states
  `format supervise-swap 1 1`; install swaps only under such a supervisor (Install, step 4). A supervisor that cannot
  read or verify `current` (a build newer than it reads, or one damaged on disk) while its child answers SERVING keeps
  the child, says why once, and looks again at each poll; it halts only when no child serves, since its exit ends its
  child (witness `SHaltStopsServing`).
  A child swapped in place to `current` is taken by its supervisor as the build it watches (its crash count, the
  handover's pick), so a crash of it is counted against the build that crashed and a rollback shuns that build; until
  2026-11-30 it was counted against the build first spawned and forgiven once (`SwapAdopted`, witness
  `SSwapNotAdopted`).
  A supervisor from before (the studio's on 2026-11-30, build 89af07c1) drained a swapped server as stale and killed
  it, and every driver, at the drain's deadline: the confirm saw `serves <target> and is draining`, the rollback asked a
  swap back that never came, and ten minutes later the kill cut three AIs' turns.

## First install

`nexus server setup` (`src/server/setup.h`, [the setup guide](setup.md)) is the first install on a machine, run from
the build tree (`build/nexus-server setup`): it runs the build's unit tests and writes their evidence, stages the tree
above (the program, its helpers, the Claude driver built with production modules only and without the Agent SDK's
optional bundled Claude, and the formats file),
places it tested and makes it current, makes the drivers' Python environment in `<server dir>/venv`, writes the
drivers file for one AI (the installing harness as the primary conversation), writes and loads the login item this
page's supervision runs under (and on macOS the window's), and confirms `SERVING`. It records what it made in
`<server dir>/setup`; run again it changes nothing. Where a server it did not make is already set up (a build placed,
a server serving, its login item there, or a login item of that name loaded from another file) it refuses, exit 3,
and points here: a newer build goes in with `install`.

`install` and `supervise` need the login item loaded (launchd, or a systemd user manager); without one they refuse,
exit 3. On a machine with no service manager, `nexus server setup --no-login-item` starts the server from the current
session instead (it does not come back after a restart). `nexus-server serve --dir <dir>` runs the server in the
foreground with its log on stderr, for debugging; `server.log` is written only by a server started for you (`setup`,
`supervise` or `new`).

## Install

`nexus-server install <build-dir|hash> [--evidence <file>] [--interrupt] [--force] [--dir DIR]` (`docs/roadmap.sexp`, `install-command`;
`src/server/install.h`; `models/Install.tla`) puts a tested build in place of the running server and leaves it serving
under the service manager. It replaces the old deploy's `builds current`, `stop` and `supervise --start`, which ended
every driver, turn and background agent. It is safe to run from ssh or an AI's room: it never starts a server itself.
The server is always the service manager's child, or the same process after a swap. A server forked from such a
session would run in a Background session, whose login keychain is locked, so every AI's gh and keychain reads would
fail (Handover, step 4).

The steps:

1. **check.** A build directory is placed (`builds place`) with its `--evidence`. Without evidence it is refused (exit
   3): an untested build is never installed. A hash must be placed and tested.
2. **find.** The service manager's job for DIR: on macOS the launch agent in `gui/<uid>` whose program is
   `nexus-server supervise`, or the one program's `nexus server supervise` (`nexus server supervise` on Linux), for DIR (found as Handover finds it, whatever its label); on Linux the systemd user unit
   `supervise unit` names (`nexus-server.service`, or with the directory's suffix). No job, a job not loaded, or one
   whose program is `serve` is refused (exit 3) with what to do: install does not write or load units.
3. **inspect.** The running server's `status` (its build and process) and `processes`, a control request that answers
   the server's process, its session and the process of each driver and service:

   ```
   pid 4242
   session login
   driver 1 4301
   service sprint-board 4310
   OK
   ```

   The server runs under the job when its process is the job's or the job's child (`launchctl print` names the job's
   process, `systemctl --user show -p MainPID` the unit's). Otherwise it runs outside the job (a `serve` forked from
   ssh, or a `supervise` run by hand), and install repairs that. Its parent is that outside supervisor when the
   parent's command line is `nexus-server supervise` (or the one program's `nexus server supervise`) for DIR.
4. **handover.** `handover <target>` (above) with two of its ports wrapped:
   - A swap is asked only of a server under the job, and only when the job's supervisor keeps a swapped server: the
     build of the job's process (its executable, under `builds/<hash>/`) states `supervise-swap`. A swap keeps the
     process, so a server outside the job would stay outside; and a supervisor from before the swap would drain the
     swapped server as stale and kill it with its work at the drain's deadline (says `not swapped: ...`). Such a server
     drains instead. The handover waits for a quiet point (no turn open, no driver starting, no background agent).
     Work that outlasts the drain's deadline is never cut: the handover defers, and install exits 6 with nothing
     changed. Install again at a quiet point.
   - `--interrupt`, the operator's override, never asks a swap. The handover runs with `--interrupt`: work that
     outlasts its grace is stopped, and the job starts the target under a supervisor of the target's own build
     (the job's supervisor is ended once its server has gone, whatever its build). The rollback is never
     `--interrupt`.
   - A start never forks. When the server has gone (drained, or none ran), an outside supervisor, and the job's own
     supervisor from before the swap or of another build than the target (it may not read the target's files: on
     2026-11-30 an older supervisor found the target damaged and halted), are ended first: SIGTERM, then SIGKILL
     after 10 s. Neither has a server then, so
     nothing it ran ends. A supervisor that outlived its server would otherwise restart it outside again, or keep the
     next install from swapping. Then the job is started (its supervisor now of the current build) (`launchctl kickstart` without `-k`, or
     `systemctl --user start`), and its supervisor finishes the handover. It resumes `handover/state` once the lock is
     free and starts the target, or rolls back (Handover, steps 4 and 5).
5. **confirm.** The server answers SERVING with the target's build, not draining. Its process runs under the job,
   and `processes` says `session login`. On macOS that is a security session with graphic access, the person's
   login session, where the login keychain is readable. A Background session (ssh, a room) has none. On Linux it means
   the process runs under the person's systemd user manager (`user@<uid>.service`). After a swap (the same process
   before and after), every driver and every service that was up before is still up under the same process, or, for a
   driver, was retired at idle by the target ("Stale drivers" above): `processes` names it on a `retired <session>
   <pid>` line, and the confirm takes it as carried through, since it ended at a quiet point by the server's own rule
   with nothing of its work cut. Install says which (`1 idle driver of the build before retired at idle (session 5)`).
   On 2026-12-02 the studio's install rolled a good build back for this: aurora's driver was idle (her account at its
   usage limit), the target retired it at once, and the confirm read it as a driver that "did not go on through the
   swap" (`models/Install.tla` `Confirm`, witness `retired-lost`). A driver whose session the person archived (or
   closed) while the install ran is carried through the same way: `processes` names each session the store holds
   closed on a `closed <session>` line, the close ended that driver as it asks, and install says so (`1 driver ended
   by the person's archive of its session during the install (session 5)`); a deploy never fails because Command-W
   was pressed at the wrong moment (witness `archived-lost`).
6. **canary.** Each AI's driver of the target is started fresh, with `--check` and never `--check-provider`, so no
   provider is asked: it lists its tools and passes its health check, all AIs at once ("The canary" below). An AI ready
   on the build before and not on the target is named with why in one line (`not kept: the target stops <ai>: <why>`),
   and install rolls back. `--force` keeps the target anyway, saying which AIs it stops.
7. **rollback.** When the confirm or the canary fails, install swaps back to the build that served before: the same process, its
   drivers and turns going on. It exits 5 and says why (`not confirmed: ...`). A rollback is only ever a swap: a server
   that serves and cannot be swapped back (it runs outside the job, the job's supervisor is from before the swap, or
   the build before takes no swap) is left serving the target with nothing stopped, and install exits 1 saying so
   (`not rolled back: ... a rollback never stops work`; `NeverCutsWork` in `models/Install.tla`, witness
   `rollback-stop`). A swap back ends no supervisor: the job's one supervised the build rolled back to and kept the
   swap, so a start asked in the swap's gap finds the job running and restarts nothing (witness `rollback-restart`;
   the studio, 2026-12-02: a swap back whose answer was lost, the server's loop busy past the socket's 4 s, read as a
   server gone; the job's supervisor was ended mid-swap, its SIGTERM ended the server and three turns, and the job was
   started afresh). Only when no server serves at all does the job start the build before. When the swap back does not
   finish (no swap point before its deadline: the server then drains at a quiet point by itself), install exits 1 and
   says to run `nexus-server handover status`. The rollback is a handover to the old build, so `builds/active`
   afterwards holds the old build current and the failed build previous.

Exit statuses: `0` installed; `1` failed; `2` usage; `3` refused (untested, not placed, formats, no job); `4` another
handover held the lock; `5` rolled back (the target did not serve, or failed the confirm or the canary), and the build before serves;
`6` deferred: work outlasted the drain, nothing was cut, and the old build serves on.

### The canary

On 2026-12-01 a build whose rpc driver listed a tool schema Antigravity refuses (a lookahead in nexus_sprint's
pattern, which Go's regexp lacks) was installed, confirmed and kept, and every session of an Antigravity AI ended
before its first turn. The confirm could not see it: after a swap the server's drivers are adopted, and run the build
before's code until each retires, so the AIs went on working until their drivers started again from the new build.

The canary runs each AI's driver of the target as a new session would: the drivers file's lines, every path through
`<dir>/current/` pinned to `<dir>/builds/<target>/` (`install.h` `pinDriversToBuild`), started fresh by the install
process with `--check` (docs/driver-protocol.md, "Checking that a driver can start"), never a driver the server runs.
Each driver's check now has a `tools` step: every tool it lists, with every binding on, has arguments that are an
object and patterns Go's regexp compiles. The rpc drivers run from the server's Python environment (`<dir>/venv`),
which no build holds: the canary's fresh process runs what is installed there now, which is what every new session
runs. The same check runs on the build before at inspect, from the same process, so an AI not ready for a reason of
this machine (not signed in, a session whose privacy differs) is not counted against the target: only an AI ready
before and not after is. With no server before there is nothing to compare, and install says so; with no AI ready
before (or none configured) nothing is compared either, and install says so in one line with each AI's why, its
summary saying 0 AIs compared, its exit unchanged (`install::nothingComparedLine`). A canary that
cannot check the target at all (the AIs do not read) is not kept either.

**Each build's own helper.** A Claude AI on a verified account (an email configured) is checked as a session starts
it: its driver gets `--account-email`, `--auth-claude` and `--verified-helper`, and its check reads Claude's OAuth
settings through that helper (`checkRenewal` in drivers/claude/src/check.ts). The canary gives each build's drivers
that build's own helper, `<dir>/builds/<hash>/bin/nexus-claude-auth`, held to the digest that build's own manifest
lists for it (`builds::helperOfPlacedBuild`, `server/ai_check.h` `canaryOfBuild`), so the build before is checked with
its helper and the target with its, whichever program runs the install: the target's own from its stage, or the
build before's. Until 2026-12-08 every helper was held to the digest compiled into the program running the install,
another build's whenever the two builds' helpers differed: the studio's install of de69eac1 (run by its own program)
refused cc17167e's helper and checked that build's Claude AIs without their verified login, and an install run by
the build before's program would have done the same to the target's, so a target with a broken helper was kept. A
helper that is not the one its manifest lists is refused and never run, and each verified Claude AI is then not
ready, the reason naming the helper, its digest and the build whose manifest it was held to: on the target, the
install rolls back naming the AI (`install_canary_functional` `differs`, `broken`, `refused`). A signed-out AI says
`helper` too, not `account`: signing in runs the same helper. On the build before, such an AI counts as not ready
before, so the target is not held to it; install says so in one line per cause, `canary: stella not checked before on
<build>: <why>`, never dropping it silently (`before_refused`, `install::uncheckedLines`). The verified
arguments are left out only when no helper was asked for (a check given no program) or no Claude CLI is found to
name; the driver's check then says the account has no login it can use.

The model's `Canary` step (`models/Install.tla`) holds `BrokenNeverKept`: a target whose drivers stop an AI that was
ready is never installed, unless `--force`. Its reversed witnesses are the canary left out (`no-canary`, the code
before 2026-12-01) and the canary asking the drivers the server adopted through a swap (`canary-adopted`): both keep
the broken build. The walk's seeds 225 to 448 have a target whose drivers stop an AI, 449 to 672 the same with
`--force`; the walks of both faulty engines are rejected (seed 225, swapped in place).

**With an AI mid-turn.** Under the job, the server swaps at its swap point. The AI's driver keeps its process and pipes,
and its turn reads on from where the old image stopped. Its background agents never notice. No prompt is written
again, and no settings line or "please continue" is sent. The confirm checks the driver's process is the same.
A window's link session is not carried across the exec: the window reconnects to the same process by itself, as after
any takeover, and is shown the turn as it went on.
Outside the job, the server drains: install waits up to the drain's deadline for the turn and its agents to end. It
then hands over at that quiet point, or it defers and cuts nothing.

**With the sprint board service** (a `services.json` service, such as nova-sprint's board): a swap adopts its helper
and its lifetime socket, so the board keeps its process and its port, and the confirm checks its helper's process is
the same. A drain stops every service as the server exits at its quiet point, and the target starts them again once it
serves: the board is down for the moment between, and comes back on the same address.

Install does not place the client (`nexus.app`), the PATH link or the policy bundle. Those stay with the deploy
(`docs/roadmap.sexp`, `install-client`). The client policy bundle the deploy applies on the server's machine reaches every linked
window over the link (`docs/ui-configuration.md`, "The UI comes from the server").
The deploy is `tools/nexus-deploy-main [<commit>]` (`DRY_RUN=1` builds, tests, stages and places only), run from a copy
kept outside the checkout it deploys from (`NEXUS_DEPLOY_SRC`, `NEXUS_DEPLOY_WORK`). The claude driver's non-compiled
files are copied by the list in `drivers/claude/package.json` (`tools/nexus-deploy-driver-files.cmake`), never by a
list in the script (`build_unit_deploy_driver_files`). It does not write, load or change a service unit.

The model (`models/Install.tla`) states install's own decisions above the handover, whose steps are
`models/handover/Handover.tla`. Its properties: `NeverForks`, `NeverCutsWork` (a rollback too), `OkIsConfirmed`
(installed means the target serves under the job, confirmed), `HealthyInstalls` (a target that passes the confirm is
installed or deferred: a server outside the job is repaired, and one that serves the target under the job is confirmed),
`NeverHalts` (a supervisor that cannot read the target never starts it), `BrokenNeverKept` (a target whose drivers
stop an AI that was ready is never kept, unless `--force`), `InterruptNeverSwaps`,
and `Ends`. Its reversed witnesses are a forked start, an outside supervisor ended before its server drained, a swap of
a server outside the job, an install taken as done without the confirm, a swap under a supervisor from before the swap
(`swap-stale`: the confirm refuses a server that serves the target), and a rollback that cannot swap handed over anyway
(`rollback-stop`: the rollback cuts work), `--interrupt` asking a swap (`interrupt-swaps`), the job's supervisor
of another build kept to start the target (`keep-unreader`: it halts), and the confirm reading a driver the target
retired at idle as lost (`retired-lost`: a good build swapped in under an idle AI is rolled back), and a swap back
whose answer is lost ending the job's supervisor of the build rolled back to (`rollback-restart`: its SIGTERM stops the
swapping server and cuts its work). `install_walk` drives the real engine (`Engine::run`) over a world of its own
from every start (seeds 1 to 56: with the job's supervisor current or from before the swap, and the build before taking
a swap or not; every third seed of 57 to 224 again with the job's supervisor of another build, with `--interrupt`,
and both; 225 to 280 with a target whose drivers stop an AI, every fourth of 449 to 504 that with `--force`). TLC
checks each trace against `InstallTrace.tla`, and rejects the walks of eleven faulty engines. Wherever a server serves, a
second driver may be idle at the swap, and the target retires it; a swap back's answer may be lost, and a start is
asked in its gap. The tests:
`install_unit_*` (unit), `tlc_install*` (the model, its witnesses and the walks), and `link_e2e_install_swap`,
`link_e2e_install_swap_idle`, `link_e2e_install_stale_supervisor`, `link_e2e_install_interrupt` and (macOS)
`link_e2e_install_rollback_supervised` (functional, every pull request). The last runs the server under a real
supervisor of the build before, rolls the install back, and holds the server past the socket's timeout at the swap
back so its answer is lost: the same server process serves the build before, the supervisor still runs, the job is
never asked to start, and the open turn ends with every word. `link_e2e_install_swap_idle` is the first with a second AI whose driver is idle at the swap: the target
retires it at once, install keeps the swap (exit 0, nothing rolled back), and that AI's next prompt starts a driver of
the target. The first serves a placed build as the test's child, with a fake driver streaming a
turn and a service under it, and installs a second build mid-turn with the test's process as the job. It checks the
same server, driver and service processes, the turn's done arriving after the swap, the prompt written to the driver
once and nothing after the swap, and the person's entries only the one prompt. The confirm's session is the test's own
there (`Options::session`), as ssh and CI jobs have no login session. The second plays a supervisor from before the swap
as well, on a thread (it drains a child serving another build than the one it spawned, and kills it at the drain's
deadline), and installs mid-turn: no swap, the drain outlasted by the turn, exit 6, the same server and driver, the turn
done with every word, and that supervisor never drains or kills anything.

`link_e2e_swap_keeps_work` (every pull request) holds the swap to both kinds of AI at once, each with a turn open and a
background agent running at the swap: one on the real rpc driver (`drivers/rpc`, harness `codex`) over the offline
Codex fake replaying Codex's own recording of a sub-agent that outlives its turn (`tests/link/swap_rpc_driver.py`),
and one on the fake driver playing the Claude driver's `child-agents`, `busy` and `wake` (the real Claude driver runs
offline only over a scripted query with no background task, and only once built with Node). It checks the same server
and driver processes, both turns done with every word after the swap, both agents' results arriving as wakes whose
turns the new image opens on the adopted drivers, each driver's whole input holding the prompt once and the wake's send
and nothing else (no settings line, no "please continue"), the person's entries only the prompts sent, and then the
rpc driver retired at idle, its next prompt on a fresh driver started from the target's `bin/`, while the Claude one is
kept (`nexus-server stale` says why) and answers its next prompt on the same process. `link_e2e_swap_refused_keeps_work`
(nightly) does the same toward a target whose formats state no `server-swap`: the server is drained, not swapped, the
turns and agents outlast the drain, install exits 6, and the same processes finish both turns and both wakes.

## Supervision

Layer 4 (`docs/roadmap.sexp`, `takeover-supervision`; `src/server/supervision.h`, `src/server/supervise_state.h`,
`models/supervision/Supervision.tla`) keeps the active placed build running across boots, drain handovers (`exit 75`),
intentional stops (`exit 0`), and post-start build failures (a build that reaches `SERVING` during handover and crashes
later).

Under `<server dir>/`:

```
supervise/
  gate                    writers' gate (store/fs.h)
  state                   durable supervision record (written under supervise/'s flock)
  stopped                 atomic intentional-stop marker (created by stop / Reap(0))
  picked                  atomic explicit-handover target marker (<hash>\n)
  .state-*                interrupted state/marker writes, removed by the next holder after syncing supervise/
```

`supervise/state` is written through a synced `.state-*` file, renamed over `state`, with `supervise/` synced:

```
nexus-supervise 1
build 3f2a...
crashes 0
halted 0
stopped 0
shun 7cd1...
end
```

### Lifecycle, post-start rollback, and shunning

`launchd` (macOS LaunchAgent) and `systemd` (Linux and WSL2 user unit) run:

```
<server dir>/current/Nexus.app/Contents/MacOS/Nexus server supervise --launchd --dir <server dir>   (macOS)
<server dir>/current/bin/nexus server supervise --dir <server dir>                                 (Linux, WSL2)
```

(the one program in server mode; a unit written before it runs `<server dir>/current/bin/nexus-server supervise`, the
same program through its compatibility link).

The serving process also runs the selected Nova services for this machine. Use
`nexus-server services status` to see their state. [Configure and transfer a service](service-migration.md).

A `supervise` (with or without `--start`) run anywhere but as the job of the launch agent that runs this server (above,
under Handover's `starting`) starts no server of its own: it clears `supervise/stopped` for `--start` (with neither,
a stopped server stays stopped), runs `launchctl kickstart gui/<uid>/<label>`, says so, and exits `0`. While `handover/state` is unfinished it
kicks the agent even with `supervise/stopped` set.

At most one supervisor runs per `<server dir>` under `flock(LOCK_EX)` on `supervise/`'s own descriptor:

1. **Cold start and handover adoption**: checks `handover/`'s lock (waiting if an external `handover` is in flight, and
   resuming any interrupted `handover/state` left unlocked on disk, which is also how a `handover` that kicked this
   supervisor's launch agent hands it the start: Handover, step 4), verifies `builds/active`'s `current` build has
   passing test evidence, and either adopts an already-serving `current` server or spawns
   `<server dir>/current/bin/nexus-server serve --dir <server dir>`.
2. **Drain (`exit 75`)**: when `serve` finishes draining open turns and exits `75`, the supervisor resets `crashes` to
   `0` and adopts or starts the active `current` build once `handover/` is unlocked.
3. **Intentional stop (`exit 0`) vs OS shutdown (`SIGTERM`)**: `nexus-server stop` creates the atomic marker
   `supervise/stopped` before `serve` exits `0`, so background `supervise/state` writes never clobber an intentional
   stop, the supervisor exits `0`, and any subsequent restart stays stopped until `nexus-server supervise --start` or
   `nexus-server handover <hash>` clears `supervise/stopped`. The marker yields to an unfinished `handover/state`: the
   supervisor clears it and resumes the handover, and an `exit 0` while a handover holds the lock or has a state
   counts as a drain (a handover's stop), never a person's stop. Every outcome a supervisor reports (stopped, failed,
   a spawn failure) is also appended to `<server dir>/server.log`, so a server that did not start says why there. `SIGTERM` or `SIGINT` sent to `supervise` during OS
   shutdown stops `serve` cleanly and exits `0` without setting `supervise/stopped`, so the next boot starts `current`.
4. **Post-start failure rollback and shunning**: if `current` crashes (`exit != 0, 75`) `2` times
   (`kDefaultMaxCrashesBeforeRollback`) after starting and an unshunned `previous` build exists in `builds/active`, the
   supervisor acquires `handover/`'s exclusive lock, checks whether `previous` can read `<server dir>/store` and
   `nexus-config` on disk via `Builds::rollbackTo`, and either switches `builds/active` back to `previous` (recording
   the failed build in `shun`) or, when `current` already wrote a newer breaking format to disk that `previous` cannot
   read, shuns `previous` without spinning so `current` finishes its remaining retries cleanly. Persisting `shun` in
   `supervise/state` prevents a dual-broken pair or a refused format rollback from ping-ponging or spinning across
   supervisor restarts; an explicit `nexus-server handover <hash>` (including one resumed after a mid-handover cut)
   unshuns `<hash>`. Once a build serves stably for `60 s` (`kStableMs`), `crashes` resets to `0` while keeping `shun`.
5. **Bounded halt (`exit 78`) and the old layout refused**: if no unshunned, format-compatible `previous` build
   exists, the supervisor backs off and halts after `5` consecutive crashes (`kDefaultMaxRestarts`), persisting
   `halted 1` and exiting `78` (`EX_CONFIG`). Before entering the supervision loop (or running `nexus-server handover`
   on `~/.nexus/server`), a layout from before `~/.nexus/server` existed is refused, never moved: exit `3` (`0` under
   `--launchd`), naming each path found and what to do, without starting a server or counting a crash against
   `current` (`server/home.h` `oldLayoutRefusal`; the server itself refuses it the same way).

### OS service units

`nexus-server supervise unit --kind systemd|launchd` prints the deterministic service definition without invoking
`systemctl` or `launchctl`:

- **Linux and WSL2 (`systemd` user unit, `~/.config/systemd/user/nexus-server.service`)**: `ExecStart` runs
  `<server dir>/current/bin/nexus server supervise --dir <server dir>` with `KillMode=process`, `Restart=on-failure`,
  `RestartPreventExitStatus=3 78`, and `WantedBy=default.target`.
- **macOS (`launchd` LaunchAgent, `~/Library/LaunchAgents/com.robotgamedevelopers.nexus-server.plist`)**:
  `ProgramArguments` runs `[<server dir>/current/Nexus.app/Contents/MacOS/Nexus, "server", "supervise", "--launchd",
  "--dir", serverDir]` with `AssociatedBundleIdentifiers=com.robotgamedevelopers.nexus`, `RunAtLoad=true`,
  `KeepAlive.SuccessfulExit=false`, and `ThrottleInterval=10` (`--launchd` persists `halted 1` and exits `0` when
  permanently halted or refused so `launchd` does not respawn a permanently halted supervisor every 10 s).
- Non-default `--dir` paths append a deterministic 12-hex SHA-256 suffix to the unit/label name so isolated instances
  never collide.

Exit statuses of `nexus-server supervise`: `0` stopped cleanly; `1` failed; `2` usage; `3` refused (no current build or
untested); `4` lock busy; `78` halted after exhausting rollback and restart bounds.

## Server and managed service logs

Nexus rotates `server.log` and each managed service log at 16 MiB. It keeps one
previous generation at the same path with a `.1` suffix. A supervisor follows
renames and leaves rotation to the server and its relay. A server that swaps in
place inherits the running relay, so a relay that predates rotation waits for a
fresh server start.

A fresh server can still share its log with a surviving older relay. Nexus marks
server logs it creates with the `user.nexus.rotation` extended attribute. It
rotates an unmarked log to `server.log.legacy` so that the older relay can keep
appending to that file through subsequent rotations. This additional file can
grow while the old writer runs. Its modification time is a heuristic. Nexus
replaces it only if another unmarked log needs the slot and the last write was
more than seven days ago. A writer silent that long may still be alive and lose
its next lines if its file has been replaced. A rollback can also start a
pre-rotation relay on an already marked file. If that relay is still writing
when the next two rotations move the file to `.1` and then replace it, later
output from that relay is lost.

On filesystems without extended attributes all server logs are treated as
unmarked. If the legacy slot was recently written, the active file can grow
by about seven days of output instead of staying within the usual 32 MiB
combined budget. Continued writes to the legacy slot can extend that period.

When a recent `.legacy` file occupies the slot or rotation is otherwise refused,
each writer warns once and keeps appending past the limit until rotation succeeds.
If a writer cannot finish appending by name, it tries only the unwritten suffix
on its existing descriptor. This can put lines in an archive. The descriptor
must still name a linked regular file owned by the user and open for append.
The writer reports the first failure of each named destination to the system
log even when the inherited descriptor saves the bytes. A successful append
by name resets that warning. The notice omits the path and the failed input.

A fresh start refuses a multiply linked `server.log` and names the hard links
in its error. A log open error before spawn does not consume a build restart
or trigger rollback. Remove the extra links before starting the server again.

A service has its own logger, which drains stdout and stderr until the last writer
closes them. After a service group exits, the guard waits within its shutdown
grace for the logger to drain queued output. A detached writer can continue
logging after that point.
