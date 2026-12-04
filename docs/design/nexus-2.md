# nexus 2: core, application, scripting

Status: design, on branch `v2` (from main at bb73e4f9, 2026-12-04). No code yet. Everything marked **proposed** goes
beyond Glenn's words and is his to overrule. The core's internal layer list is **proposed, to be settled with Glenn**
before any building starts.

## The brief, in Glenn's words (2026-12-04, in order)

- "The core design requirement is that we can work inside nexus, on nexus apps, and we won't brick it."
- "consider if I were traveling, and we did nexus work inside nexus, we would probably brick the nexus, and not come
  back up after a change, and then i don't have physical access to fix it"
- "I want to work on nexus \"game\" (not the core, not \"engine\") from inside nexus, add and customize how it works,
  including AI tabs, dashboard tabs, terminal, and add new tab types or apps or whatever, eg. mail, web browser,
  calendar). I want to be able to do all this inside nexus, SAFELY, while I'm traveling for MONTHS with no physical
  access to my homelab."
- "the bottom layer that must never break is \"core\". nexus core." / "the next layer that we can work on is
  \"application\" layer" "(game)" / "above this is the scripting layer, starlark"
- "i just see the key in that we need some binary slice between engine/game" / "Rather than. a plugin per-tab"
- "this is SEPARATE from the C++ vs. starlark" / "within the \"game\" layer, yes, starlark is awesome"
- "I should be able to edit script/config dynamically, without reloading client or server." / "it should be very
  fast. live edits talking with the AI inside nexus" / "and config and so on"
- "the worst case if I do this is we go, whoops it doesn't work, we have to roll back." / "i should be able to work
  on the application layer, without losing the core connection or reloading the window at all."
- "it's basically the kernel, if it were an OS" / "you don't want to work on the nexus core, while traveling, from
  inside nexus. you might brick it."
- "OK I'd like us to do this new, in a new branch, and it will become the next major release."

The test of the design: a change made from inside nexus, remotely, can never leave nexus unable to come back.

## The three layers

| | nexus core | application layer | scripting layer |
|---|---|---|---|
| What | the kernel: OS window and input, the link, store and secrets, supervisor of application processes with rollback, rescue view | C++ on Prax: AI tabs, dashboard, terminal, sprint, new apps (mail, browser, calendar), new tab types, Glenn's and Patrick's customizations | Starlark: customization and config |
| How it changes | its own build and version, installed by hand | an application build, swapped live by core | a file saved, picked up live by the application hosts |
| Who, from where | from outside nexus, with physical access; never from inside nexus while Glenn travels | from inside nexus, remotely, for months | from inside nexus, talking with an AI |
| Safety contract | never breaks; a new core that fails its first start boots back to the fallback core | worst case is "whoops, roll back": core rolls back by itself; the link stays up and the window never reloads | a failing edit keeps the last good version live and says what is wrong; save to screen under 100 ms |

Starlark runs inside the application layer's hosts; C++ vs Starlark is a separate axis from core vs application.

## nexus core

### Responsibilities

1. **Boot**: started by launchd/systemd from a stable path outside any application build; keeps a fallback core.
2. **Store and secrets**: journal and snapshot, versioned records, `nexus-config`, accounts, notes, AI memory.
3. **The link**: ssh bootstrap, the UDP link, reconnect, channels for the application layer.
4. **Held processes**: children that must outlive an application swap (drivers, terminal ptys), lent to the
   application server.
5. **Application supervisor**: place, start beside, check, switch, roll back, last good.
6. **The window**: OS window, GPU, input, presenting the application's frames; a rescue chord no application can take.
7. **Rescue view**: a bare terminal and one AI session, reachable whatever the application layer does.

### Process model

Today launchd runs `current/.../Nexus server supervise`, inside a placed build: a broken build takes its own
recovery with it. In nexus 2 nothing launchd runs is inside an application build.

| host | process | layer | role |
|---|---|---|---|
| server | `core` (from `~/.nexus/core/current`) | core | store, secrets, link endpoint, held processes, supervisor, rescue terminal and rescue AI |
| server | application server | application | sessions, drivers' logic, sprint, bus, services, server Starlark |
| server | drivers, ptys, Go helpers | held by core | spawned on the application server's ask; survive its swap |
| window device | `core` window | core | OS window, input, link client, presenter, rescue view, `~/.nexus/client` |
| window device | application window | application | views and layout (Prax), tab logic, client Starlark; draws into the core's window |

**Proposed: still one program.** Glenn ruled on 2026-11-30 "The whole point is nexus is single executable", and
macOS knows every child by Nexus.app's bundle identifier (docs/builds.md, TCC). The binary slice he asked for is kept
as a library: every process above is Nexus.app run with a word (`core`, `app server`, `app window`), and the
application layer is one signed library, `application.dylib` (`.so` on Linux, `.dll` on Windows), loaded by the
application processes only. Core's executable is the program; the application build is the library. Today's
`client_reload.mm` already loads a signed client module through dyld with a compatibility check; nexus 2 keeps that
mechanism and moves it out of the window's process.

### The core/application interface

One versioned interface, `schema/Core.schema` (**proposed** name), major.minor. An application build's manifest
states the major it speaks and the lowest minor it needs. Core refuses a build whose major differs or whose minor is
newer than its own, names both versions, and leaves the last-good build running. An old core never runs an
application it does not understand.

| crosses | direction | what |
|---|---|---|
| drawing | application window → core | one frame's draw list per frame (**proposed**: Prax draw commands in a shared-memory ring), with damage |
| input | core → application window | keys, text, pointer, scroll, resize, focus; the rescue chord is never delivered |
| state | both | core-owned state (sessions, drafts, scroll, selection per tab) read and written through core; anything else in a versioned handover blob given to core at a swap and given to the new build |
| store | application → core | records by namespace: read, write, subscribe; the journal stays core's |
| secrets | application → core | by handle: core puts the value into a held process's environment or file; the application never reads the bytes (**proposed**) |
| link | both | named channels over core's link between the application window and the application server; reconnect is core's alone |
| processes | application server → core | spawn, hold, lend descriptors, stop; core reaps |
| health | application → core | hello with interface version, ready, a heartbeat per frame (window) and per loop round (server) |

### Swapping the application layer

An application build is one build holding both the server and the window side (**proposed**: they speak an internal
protocol to each other, so they swap as a pair).

1. **Place**: under `~/.nexus/core/apps/<hash>`, signed and hashed; placing is not running.
2. **Start beside**: the new pair starts beside the running one, reads core-owned state and the handover blob, and is
   lent the held processes.
3. **Check**: hello with a version core accepts; ready within a deadline; the new window's first frame drawn
   off-screen; the new server's self-check (store reachable, held drivers adopted).
4. **Switch at a frame boundary**: core routes input, link channels and presentation to the new pair between two
   frames. The window does not reload; the link never drops.
5. **Probation** (**proposed**: 2 minutes): the old pair stays alive and idle. A crash, a missed heartbeat (hang) or a
   failed check switches back at the next frame boundary, with nothing reloaded, and the new build goes on the shun
   list (as `supervise/state` keeps `shun` today).
6. **Last good**: after probation core records the build as last good and stops the old pair.

After probation a crash restarts the last-good build; its crash loop opens the rescue view. Core keeps the last
frame on screen meanwhile.

### Updating core from home

| path | what |
|---|---|
| `~/.nexus/core/boot` | a launcher of a few hundred lines, changed almost never; what launchd and systemd run |
| `~/.nexus/core/current` | the core in force |
| `~/.nexus/core/fallback` | the core before it, kept |

`core install` places the new core and points `current` at it. The launcher starts `current`; the new core writes a
first-start-good mark only after its own checks pass (store opens, link listens, an application build starts). No
mark within a deadline, or a crash before it: the launcher boots `fallback` and records the refusal. The fallback is
replaced only by a core that has passed its first start. **Proposed**: `core install` refuses when its caller
descends from a nexus process or arrives over the link, so it cannot be run from inside nexus; it is run from a local
console.

### Rescue view

Drawn by core, with no application code in it. It opens on the rescue chord, when no application build can run, or
when the last-good build crash-loops. It holds a bare terminal (a pty held by core) and one AI session (**proposed**:
a pinned Claude driver shipped with core). From it Glenn and the AI read logs, roll back, and place a fixed build. It
says which build failed and why.

## The application layer

What moves into it: everything but the roughly 30k core-like lines (store, durable, secrets, link, sync wire and
formats, builds, handover, install, supervision, control socket, platform). That is the tabs and their views, the tab
strip and groups, drivers' logic, sessions, sprint, bus, services, MCP tools, housekeeping, and every customization of
Glenn's and Patrick's. **Proposed**: the Starlark host moves to the application side, since
Starlark lives in the application layer; core's own config is plain data.

Built from inside nexus: an AI edits the application source, builds on the server host or a bench, and asks core to
place and swap the build. The AI's own session is a held process, so it survives the swap. New tab types and apps
are C++ in the application build. This replaces the per-tab plugin DLL row (#920, `t-tab-dlls`).

The window stays up because it is core's: core keeps presenting the old pair's frames until the switch, then
switches between two frames.

## The scripting layer

Starlark carries customization and config, in both application hosts, from the `nexus-config` repository.

The live edit path: a file is saved (by the AI or by hand) → the store's change notice reaches the host → the host
parses and runs it with the last-good state as input, and runs the file's checks → on success it swaps the module
between two frames (the window) or two rounds (the server); a server change reaches the window over the link → the
next frame shows it. No client or server reloads.

**The 100 ms bar**: from the save to the first presented frame with the change, under 100 ms, on the local server
and on a remote one over the link. A functional test (it uses real time, so it is not a unit test) measures it on a
bench and fails if slower.

**On failure**: the last good version stays live; the error is shown in nexus with file, line and message, and
handed to the AI that made the edit.

**What Starlark can reach** (**proposed**): config values; the description of tabs, groups, views and keys; policy
hooks the hosts call (credentials, fleet, wall, sessions); bus and sprint glue. Not the file system, the network,
processes or secret bytes; every call bounded in steps and time (as `src/policy/limits` does today).

## nexus core's internal layers (proposed, to be settled with Glenn)

Bottom up. Each is secured before the next starts: a TLA+ model with reversed witnesses, a code-bound trace check in
CI, a layout model where it does index arithmetic, tests on a real store including every refusal, a second reader's
probes, then locked with Glenn.

1. **Platform and files**: durable writes, locks, process spawn and reap, paths (today's `store/fs.h`, `durable`).
2. **Store and secrets**: journal, snapshot, versioned records, namespaces, secrets by handle.
3. **Boot and fallback core**: the launcher, `current` and `fallback`, the first-start-good mark, booting back.
4. **Link**: ssh bootstrap, UDP link, reconnect, named channels (today's `src/link`, `models/Reconnect.tla`).
5. **Held processes**: spawn, hold, lend and reap children that outlive an application swap.
6. **Core/application interface**: the versioned protocol, its refusals, the handover blob.
7. **Application supervisor**: place, start beside, check, switch, probation, roll back, last good, shun.
8. **Window core**: OS window, input, the presenter of draw lists, the frame-boundary switch, the rescue chord.
9. **Rescue view**: the bare terminal and the one AI session, reachable in every failure of layers above.

The acceptance test for core: from inside nexus, over the link, install each of a set of broken application builds
(crashes at start, hangs at start, fails its check, wrong interface version, crashes after one minute, hangs after
one minute, draws nothing) and nexus comes back to the last good build each time, with the link up and the window
never reloaded.

## The road from one program to nexus 2

| step | what | done when |
|---|---|---|
| 0 | This document and the core layer list agreed with Glenn | his word |
| 1 | Carve: core-like code into its own tree and CMake target with its own version; no behaviour change | today's tests green |
| 2 | Boot: the launcher and `~/.nexus/core`; launchd and systemd point at it, not at a placed build | layer 3 secured; the biggest gap closed |
| 3 | Server split: application server as core's child, held processes | layers 4 to 7 secured |
| 4 | Window split: application window process, draw lists, frame-boundary switch | layer 8 secured; frame budget met |
| 5 | Rescue view | layer 9 secured; core acceptance test green |
| 6 | Application layer: today's tabs moved behind the interface; swapped from inside nexus | Glenn swaps a build while away from the homelab |
| 7 | Scripting: the live edit path and its 100 ms test | the test green on a remote server |
| 8 | Release nexus 2.0 | the repo's release tooling |

**Proposed**: nexus 2 reads a 1.0 store as it is (`~/.nexus/server`, `~/.nexus/client`); core owns it from the
first start, so going to 2 loses nothing, and going back to 1.0 is possible until nexus 2 writes a record version
1.0 cannot read.

**On main**: 1.0.x point releases continue there. A fix on main is ported to `v2` where the code it touches still
exists. No v2 work lands on main.

## Open questions, each with a recommendation

1. **Drawing across the process boundary.** Draw lists in shared memory, or a shared GPU surface (IOSurface, a
   shared texture)? *Recommend draw lists*: core keeps the GPU and the fonts, and a crashed application window leaves
   core's last frame intact. Measure against the frame budget (docs/frame-budget.md) before step 4 is called done;
   a GPU surface only if draw lists miss it.
2. **iOS and Android** allow no child processes and no loaded code. *Recommend*: there, core and the application
   window are linked into one app updated by store builds; the remote safety the brief asks for is the server's core
   at home, which is where bricking would strand Glenn.
3. **Store record changes and rollback.** A new build may write a record the last-good build cannot read.
   *Recommend*: application record changes are additive only, and the manifest states the record versions a build
   reads; core refuses a switch whose rollback target could not read what the new build writes.
4. **Proving "from outside nexus".** *Recommend*: `core install` refuses from nexus's process tree and from the
   link, and the fallback core covers a bad install; no stronger proof of physical presence.
5. **The rescue AI's harness.** *Recommend*: one pinned Claude driver shipped and updated with core only; its memory
   directory is the AI's own, as today.
6. **Probation length, and keeping the old pair warm.** *Recommend*: 2 minutes with the old pair alive, set in
   core's config; a crash after probation restarts the last-good build.
7. **Version numbers.** *Recommend*: core has its own version line and the interface its major.minor; "nexus 2.x"
   names the release of a core and an application build together.
8. **Windows.** *Recommend*: core window native, core server in WSL2, the relay inside core's link layer.
