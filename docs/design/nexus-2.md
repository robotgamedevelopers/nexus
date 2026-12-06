# nexus 2: core, application, scripting

Status: design, on branch `v2` (from main at bb73e4f9, 2026-12-04). No code yet. Everything marked **proposed** goes
beyond Glenn's words and is his to overrule. The core's internal layer list is settled with Glenn, 2026-12-04.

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
- On core: "so i think we can say, the nexus core should not include prax. must not." / "that's application layer." /
  "nexus core should be minimal dependencies." / "as small as possible." / "Make sure the nexus core is a minimal,
  maximally portable, minimally dependent externally layer. It should compile EVERYWHERE"


The test of the design: a change made from inside nexus, remotely, can never leave nexus unable to come back.

## The three layers

| | nexus core | application layer | scripting layer |
|---|---|---|---|
| What | the kernel: the OS window and input, the connection, the supervisor of application processes with rollback, the rescue view | C++ on Prax: AI tabs, dashboard, terminal, sprint, new apps (mail, browser, calendar), new tab types, Glenn's and Patrick's customizations; and (**proposed**, see Core size) the store, secrets, sync and every service | Starlark: customization and config |
| How it changes | its own build and version, installed by hand | an application build, swapped live by core | a file saved, picked up live by the application hosts |
| Who, from where | from outside nexus, with physical access; never from inside nexus while Glenn travels | from inside nexus, remotely, for months | from inside nexus, talking with an AI |
| Safety contract | never breaks; links no Prax; a new core that fails its first start boots back to the fallback core | worst case is "whoops, roll back": core rolls back by itself; the connection stays up and the window never reloads | a failing edit keeps the last good version live and says what is wrong; save to screen under 100 ms |

Starlark runs inside the application layer's hosts; C++ vs Starlark is a separate axis from core vs application.
Prax is the application layer's.

## nexus core

### Responsibilities

1. **Boot**: started by launchd/systemd from a stable path outside any application build; keeps a fallback core.
2. **Core record**: last good, shun list, probation, the held-process table, and the handover bytes during a swap.
3. **The connection**: one connection per window that an application swap never drops.
4. **Held processes**: children that must outlive an application swap (the AI sessions, terminal ptys), lent to the
   application server.
5. **Application supervisor**: place, start beside, check, switch, roll back, last good.
6. **The window**: the OS window, input, presenting the application window's surface; a rescue chord no application
   can take. Core does not draw application frames.
7. **Rescue view**: a bare terminal and one AI session, drawn by core's own small renderer.

### Process model

Today launchd runs `current/.../Nexus server supervise`, inside a placed build: a broken build takes its own
recovery with it. In nexus 2 nothing launchd runs is inside an application build.

| host | process | layer | role |
|---|---|---|---|
| server | `core` (from `~/.nexus/core/current`) | core | core record, connection endpoint, held processes, supervisor, rescue pty |
| server | application server | application | store, secrets, sync, sessions, drivers' logic, sprint, bus, services, server Starlark |
| server | drivers, ptys, helpers | held by core | spawned on the application server's ask; survive its swap |
| window device | `core` window | core | OS window, input, connection client, surface presenter, rescue view |
| window device | application window | application | Prax: views, layout, rendering into its own surface, tab logic, client Starlark |

**Proposed: still one program.** Glenn ruled on 2026-11-30 "The whole point is nexus is single executable", and
macOS knows every child by Nexus.app's bundle identifier (docs/builds.md, TCC). The executable is core and links no
Prax. The application layer is one signed library, `application.dylib` (`.so`, `.dll`), holding Prax, starlark-rust
and everything above core; the application processes are Nexus.app run with a word (`app server`, `app window`) that
loads it. A change to Prax is an application change and swaps like one. Today's `client_reload.mm` already loads a
signed module through dyld with a compatibility check; nexus 2 moves that out of the window's process.

### The core/application interface

One versioned interface, `schema/Core.schema` (**proposed** name), major.minor, in core's own binary framing (no
JSON). An application build's manifest states the major it speaks and the lowest minor it needs. Core refuses a
build whose major differs or whose minor is newer than its own, names both versions, and leaves the last-good build
running. An old core never runs an application it does not understand.

| crosses | direction | what |
|---|---|---|
| surface | application window → core | the handle of the shared GPU surface it rendered the frame into, with a frame number |
| frame tick | core → application window | the display's frame boundary, size and scale |
| input | core → application window | keys, text, pointer, scroll, resize, focus in core's own event types; the rescue chord is never delivered |
| handover | both | sessions, drafts, scroll, selection: bytes the old build gives core at a swap and core gives the new one; core never parses them |
| channels | both | named byte channels over core's connection between the application window and the application server |
| processes | application server → core | spawn, hold, lend descriptors, stop; core reaps |
| health | application → core | hello with interface version, ready, a heartbeat per frame (window) and per loop round (server) |

### The window: core presents, the application draws

**Proposed.** The application window process (Prax) renders each frame into a shared GPU surface it owns. Core only
presents that surface in the OS window it owns and forwards input; it has no renderer for application frames.

| OS | surface | core presents it with |
|---|---|---|
| macOS | IOSurface (a remote CALayer through CAContext as the alternative; private API) | a CALayer's contents |
| Linux | dma-buf, shared memory where there is no GPU | a Wayland subsurface buffer (`linux-dmabuf`, `wl_shm`) |
| Windows | DXGI shared handle | DirectComposition |

The application keeps two or three surfaces and names the newest finished one each frame; core presents the newest
at the frame boundary. A crashed application window leaves core showing its last surface. On resize core keeps the
old surface stretched until one at the new size arrives.

### Swapping the application layer

An application build holds both the server and the window side (**proposed**: they speak an internal protocol to
each other, so they swap as a pair; the window side is fetched by the window's core over the connection).

1. **Place**: under `~/.nexus/core/apps/<hash>`, signed and hashed; placing is not running.
2. **Start beside**: the new pair starts beside the running one, takes the handover bytes, and is lent the held
   processes.
3. **Check**: hello with a version core accepts; ready within a deadline; the new window's first frame rendered into
   its surface, not yet presented; the new server's self-check (its store opens, held drivers adopted).
4. **Switch at a frame boundary**: core presents the new process's surface and routes input and channels to the new
   pair from the next frame. The window does not reload; the connection never drops.
5. **Probation** (**proposed**: 2 minutes): the old pair stays alive and idle with its last surface. A crash, a
   missed heartbeat (hang) or a failed check switches back at the next frame boundary, with nothing reloaded, and the
   new build goes on the shun list (as `supervise/state` keeps `shun` today).
6. **Last good**: after probation core records the build as last good and stops the old pair.

After probation a crash restarts the last-good build; its crash loop opens the rescue view.

### Updating core from home

| path | what |
|---|---|
| `~/.nexus/core/boot` | a launcher of a few hundred lines, changed almost never; what launchd and systemd run |
| `~/.nexus/core/current` | the core in force |
| `~/.nexus/core/fallback` | the core before it, kept |

`core install` places the new core and points `current` at it. The launcher starts `current`; the new core writes a
first-start-good mark only after its own checks pass (record readable, connection listening, an application build
starts). No mark within a deadline, or a crash before it: the launcher boots `fallback` and records the refusal. The
fallback is replaced only by a core that has passed its first start. **Proposed**: `core install` refuses when its
caller descends from a nexus process or arrives over the connection; it is run from a local console.

### Rescue view

Drawn by core, with no application code and no Prax. It opens on the rescue chord, when no application build can
run, or when the last-good build crash-loops. It holds a bare terminal (a pty held by the server's core, its bytes
over the connection) and one AI session. From it Glenn and the AI read logs, roll back, and place a fixed build. It
says which build failed and why.

**Its renderer (proposed)**: one built-in monospace bitmap font (8x16 cells, ASCII, Latin-1, box drawing and block
elements, about 400 glyphs and 7 KB of data; anything else shows as a box; doubled on high-density displays), a
plain VT parser (CSI cursor and erase, SGR with 256 and true colour mapped down, alternate screen, bracketed paste,
UTF-8), a cell grid with bounded scrollback, drawn into a pixel buffer that layer 8 presents with the platform's
simplest 2D path (a CGBitmapContext into a CALayer, a `wl_shm` buffer, a GDI DIB section). Budget: 1,600 lines,
inside core's line budget.

**Its AI session (proposed)**: core spawns the vendor's CLI (`claude`) directly in a second rescue terminal, with no
nexus driver. That is the smallest dependency: a program already on the machine, run as any terminal program; no
driver protocol, no Node or Python code of ours. If it is missing, the bare terminal remains.

**What core adds for the rescue, and nothing more** (**proposed**; Glenn: "And the least we need to extend nexus
core, the better."):

| addition | what | lines |
|---|---|---|
| the rescue CLI's own login | core holds no credential at all. The rescue `claude` keeps its own login in its own config directory (the vendor's own file, signed in once from home); core only passes that directory to it, and never reads or writes a secret. The binary is the path in core's config, by default the newest verified copy in `harness-binaries`; core never updates it | 30 (layer 9) |
| one fixed OS sandbox profile per platform | for the rescue CLI only, not a general sandbox: read-write its work directory and its config directory, read-only the rest it needs, outbound TCP 443 only, no listening. Seatbelt (macOS), Landlock and namespaces (Linux), AppContainer (Windows). The OS profiles restrict by port, not by host, so "the vendor only" is 443 outbound; a host allow-list would need a proxy, which core does not carry | 350 (layer 1, platform code) |
| four recovery verbs in the rescue terminal | `status`, `logs`, `rollback`, `last-good`; no others | 200 (layer 9) |

Any further extension of core needs Glenn's word.

## Core dependencies

Glenn: "nexus core should be minimal dependencies." / "nexus core may of course depend on mosh, schema" / "Yes we
should replace protobuf" / "Yes we should be vendored for crypto" / "I agree regarding tailscale". The allowed list,
each because core cannot work without it:

| dependency | why | status |
|---|---|---|
| the OS and its system frameworks: libSystem, AppKit, QuartzCore, IOSurface, CoreGraphics (macOS); the kernel and libc, `libwayland-client` and `libxkbcommon` on a Linux desktop; kernel32, user32, gdi32, ws2_32, dxgi, dcomp (Windows) | the window, input, presenting a surface, processes, sockets and files exist only through them | decided |
| the C and C++ standard library | the language | decided |
| mosh's transport (mosh 1.4.0: `network.cc`, `transportfragment.cc`, `compressor.cc`, `crypto.cc`, `base64.cc`, `ocb_internal.cc`, `timestamp.cc`) | the connection: SSP over UDP with roaming, heartbeats, pacing, fragmentation | decided (Glenn) |
| schema (mas-bandwidth/schema), its generated C++ checked in | every wire format core has: its record, the core/application interface, the handover bytes, and mosh's Instruction message in place of protobuf | decided (Glenn) |
| a vendored AES block cipher under mosh's OCB | mosh's AES-128-OCB, with no OpenSSL, nettle or CommonCrypto | decided (Glenn) |
| zlib, pinned and vendored | mosh's compressor, only if compression stays | **proposed**: drop it (below) |
| the OS's `ssh` and Tailscale, as external programs | `ssh` only to bootstrap the link, as today; Tailscale is the route home | `ssh` as today; Tailscale decided (Glenn) |

Build and check time only, never shipped: the test framework, TLC, and the schema compiler (Go).

**What today's link pulls in** (`cmake/mosh.cmake`, verified on main): mosh's seven transport files above, compiled
unmodified; no protobuf at all (the one message, Instruction, is nexus's own hand-written protobuf wire format in
`src/link/instruction`); AES from CommonCrypto on Apple and OpenSSL 3 libcrypto elsewhere (Android builds its own);
zlib for `compressor.cc`. mosh never builds on Windows today; the window there reaches WSL2 through the relay.

What core takes, each at the minimum mosh needs:

- **Instruction over schema** (decided): the message is defined in core's schema file and encoded by schema's
  generated code behind the header name mosh's sources include, so mosh still compiles unmodified. Both ends are
  core, so leaving protobuf's wire costs nothing.
- **AES-OCB, vendored** (decided): OCB stays mosh's own `ocb_internal.cc` (Ted Krovetz's reference OCB; Krovetz is an
  author of RFC 7253). The AES-128 block under it is **BearSSL's `aes_ct64`** (MIT; constant-time, portable C, no
  tables, no CPU features required; compiles with any C compiler), vendored at a pinned release. `ocb_internal.cc`
  picks its AES at compile time from OpenSSL, CommonCrypto or nettle (verified in mosh 1.4.0); core builds it with
  the nettle choice over a small header of its own under nettle's names that calls BearSSL, as Instruction is done
  today, so mosh compiles unmodified. Unit tests: every RFC 7253 Appendix A test vector for AEAD_AES_128_OCB_TAGLEN128,
  and the FIPS-197 AES-128 vectors for the block alone. Nothing else of BearSSL is vendored.
- **zlib** (**proposed**: dropped): `compressor.cc` is replaced, under its own header, by a pass-through, so core
  carries no zlib. The cost is more bytes for large screens; measure the link's bytes on a terminal workload, and
  bring zlib back (pinned, vendored, deflate and inflate only) if the measure says it is needed.
- **ssh**: the OS's program bootstraps the link (starts the server's core and passes the key), as today.
- **Tailscale** (decided): the OS's own Tailscale system service, outside nexus, so a nexus failure never cuts the
  route home. The embedded tsnet shim is an application-layer option only.

Vendored and generated code does not count toward core's line budget; it is pinned, listed with its licence, and
built with core's compilers on every platform below.

What core-like code uses today that goes:

| today | goes to |
|---|---|
| Prax (`pr/json.h` in 13 files of `src/server` and `src/policy`, `pr/vterm.h` in the terminal host, the window, fonts, text, drawing) | the application layer; core uses schema for its formats and has the rescue view's own VT parser |
| starlark-rust and the Starlark host (`src/policy`) | the application layer; core's config is plain data, `key value` lines |
| OpenSSL, CommonCrypto (for mosh's AES), zlib, libssh2 | the vendored AES; zlib dropped (proposed); libssh2 to the application layer (open question 2) |
| the Tailscale shim (Go, tsnet) | the application layer, as an option; the route home is the OS's Tailscale |
| the Claude driver (Node), the rpc driver (Python), Go helpers, services | the application layer, run as held processes; the rescue AI is the vendor CLI in a terminal |
| parsing launchd plists and systemd units | core writes its two service files and never parses them |

**The build check (`build_unit_core_inputs`)** lists core's allowed link inputs per platform, reads the link closure
of the core target and the libraries the built executable loads (`otool -L`, `ldd`, `dumpbin /dependents`), and fails
the build on anything else, Prax first.

### The connection

Core's connection is today's link, moved into core: ssh bootstraps it, then mosh's SSP over UDP carries it, with
roaming, so a change of network or a long drop resumes the same session with nothing redialled. Core multiplexes its
named channels over it. An application swap never touches it.

**Tailscale updates without nexus** (Glenn: "I want to be able to update tailscale without having to update and
restart nexus."): core never links or bundles Tailscale. When the OS's Tailscale is updated or restarted (the tunnel
down for seconds, its addresses kept), core and the application keep running, and the mosh link resumes by itself
when the tunnel is back: no nexus restart, no window reload. Tests: a functional test that takes the path between
window and server down and up (simulated, as the link tests do) and checks the session resumes; and a fleet check on
the Studio that restarts `tailscaled` with a window attached over the tailnet. Updating Tailscale remotely is fleet
work, done by the play, outside nexus.

## Portability

Glenn: "Make sure the nexus core is a minimal, maximally portable, minimally dependent externally layer. It should
compile EVERYWHERE".

- **C++17**, not 20: every compiler below supports it fully, including the older ones FreeBSD's base system and the
  Android NDK ship; core needs nothing of C++20 (no coroutines, modules or ranges), and schema's generated code
  compiles as C++17 with warnings as errors (checked on main's `schema/gen`, clang, 2026-12-04). The vendored AES
  is C99.
- **No compiler extensions**: `-std=c++17`, not `gnu++17`; `/permissive-` on MSVC; no `__builtin_*`, attributes or
  intrinsics outside the platform layer.
- **Warnings as errors on every compiler**: `-Wall -Wextra -Wpedantic -Werror` (gcc, clang), `/W4 /WX` (MSVC,
  clang-cl). Vendored code builds with its own flags and is not ours to change.
- **Platform code only in layer 1 (platform) and layer 8 (window)**; every other layer is plain C++ over their
  interfaces. The rescue view draws into a pixel buffer and layer 8 presents it.

**Targets**, each building core alone:

| target | compilers | where in CI |
|---|---|---|
| macOS, arm64 and x86-64 | clang | the `nexus-pr` macOS ARM64 runner, native |
| iOS, arm64 | clang | the same runner, the iOS SDK, compile only |
| Linux, x86-64 | gcc, clang | the `nexus-pr` Linux X64 runner, native |
| Linux, arm64 | gcc, clang | cross-compiled on the Linux X64 runner (no arm64 runner) |
| FreeBSD 14, x86-64 | clang | cross-compiled on the Linux X64 runner against a pinned FreeBSD base sysroot (no FreeBSD runner) |
| Android, arm64 | clang (NDK) | cross-compiled on the Linux X64 runner |
| Windows, x86-64 | MSVC, clang-cl | the `nexus-pr` Windows X64 runner, native |

On iOS and Android core compiles even where it runs as one app with the application (open question 2). mosh's
transport is POSIX; on Windows core builds it through a small Winsock shim under the POSIX names it uses (open
question 7).

**The check (`core-everywhere`)** runs these ten builds per PR, as parallel jobs. Core is about 11k lines of its own
plus the vendored transport, AES and generated schema code: expected under 30 seconds of compile per job and about a
minute per job with configure, well inside the 2-minute per-PR budget. A job that compiles nothing, or is skipped,
fails the check.

## Core size

Glenn: "as small as possible." The test for each responsibility: **if a broken application build would still leave
nexus recoverable without it, it moves up.**

| responsibility | stays in core? | why |
|---|---|---|
| store (journal, snapshot, records, accounts, notes, AI memory, `nexus-config`) | **no** (**proposed**) | recovery needs none of it; core keeps only its own record. Rollback across a record change is held by the additive-only rule (open question 3) |
| secrets | **no** (**proposed**) | the rescue AI uses the vendor CLI's own login; nothing in recovery needs a secret of ours |
| sync, the application's wire schema, formats | **no** | what crosses a channel is the application's |
| the link (mosh, roaming) | **yes** | "without losing the core connection"; Glenn named mosh as core's |
| embedded Tailscale | **no** (decided) | the route home is the OS's Tailscale |
| control socket | only place, swap, roll back, status | everything else is the application's |
| held processes | **yes** | the AI that runs a swap is one of them; it must survive the swap it runs |
| OS window, input, surface presenter | **yes** | "without ... reloading the window at all" |
| supervisor, boot, fallback core, rescue view | **yes** | they are the recovery |

**Line budget (proposed): 12,000 lines**, counted as non-blank, non-comment lines of C, C++ and Objective-C++ in
core's own tree; tests, TLA+ models, the font table, vendored code (mosh, AES) and schema's generated code excluded.
How: the estimate per layer below (11,780, the rescue additions included), plus 220 of margin. For scale, today's core-like code is about 33k lines
(sync 12.2k, builds, handover, install and supervision 8.9k, Tailscale 5.4k, store 3.0k, link 2.2k, policy 1.1k). A
CI check (`build_unit_core_size`) fails when core grows past it; the number lives in one file, raised only in a
commit citing Glenn's word.

## nexus core's internal layers (settled with Glenn, 2026-12-04)

Glenn: "OK sounds good." Bottom up. Each is secured before the next starts: a TLA+ model with reversed witnesses, a
code-bound trace check in CI, a layout model where it does index arithmetic, tests on a real directory including
every refusal, a second reader's probes, then locked with Glenn. The dependency, size and `core-everywhere` checks
run from core's first commit. The line estimates are proposed.

| # | layer | owns | lines |
|---|---|---|---|
| 1 | Platform | durable file writes, a lock, process spawn and reap, sockets, descriptor passing (POSIX and Win32), the rescue CLI's fixed sandbox profile per OS, no Prax | 1,850 |
| 2 | Boot and fallback core | the launcher, `current` and `fallback`, the first-start-good mark, booting back, the two service files | 400 |
| 3 | Core record | last good, shun, probation, the held-process table, the handover bytes; schema, versioned | 250 |
| 4 | Connection | ssh bootstrap, mosh's transport with roaming, Instruction over schema, the vendored AES under OCB, named channels; resumes by itself across a Tailscale update or restart, with no nexus restart | 1,500 |
| 5 | Held processes | spawn, hold, lend and reap children that outlive an application swap | 600 |
| 6 | Core/application interface | the versioned protocol over schema, its refusals, handover, health | 650 |
| 7 | Application supervisor | place, start beside, check, switch, probation, roll back, last good, shun; server and window sides | 2,000 |
| 8 | Window core | OS window, input, surface presenter, frame-boundary switch, rescue chord (macOS, Wayland, Windows) | 2,700 |
| 9 | Rescue view | its own renderer (bitmap font, VT parser, grid), the bare terminal, the vendor CLI's terminal with its own config directory, the four recovery verbs | 1,830 |

### Layer notes

**Layer 2, boot and fallback core** (`core/boot`, model `core/models/CoreBoot.tla`). Decided in layer 2, where the
design left the choice open:

- `current` and `fallback` are link files, each naming one build, written by layer 1's `durable_replace` (whole and
  durable when written), not symlinks: the same on every OS, and Windows needs no symlink right.
- A build is placed at `cores/<id>/core` (`core.exe`), `<id>` the 64-bit FNV-1a of its bytes; a placed build is never
  changed. Its marks are files beside it: `tried` (written before its first start), `good` (written by the build
  itself, `boot::mark_good`, once its own checks pass), `refused` (why its first start failed).
- A build gets one first start. A `tried` build with neither mark (the launcher or the host died during its first
  start) is refused: a build that takes the host down cannot loop the launcher (the model's `notried` witness).
- One writer per link: `core install` writes `current`; the launcher writes `fallback`, only to a build with its
  `good` mark, when it sees the mark and again at every start of a good `current`. Booting back starts the fallback
  and leaves `current` as it is; a refused `current` is never started again. The fallback is therefore the newest
  build that passed its first start. Installing an older placed good build makes it current: a rollback by hand.
- At the deadline the build's group is killed and reaped before it is judged (the `killnoreap` witness). The deadline
  is 60 s, polled every 100 ms, a launch option until core's config exists (layer 3 on).
- The launcher makes one start per `launch` and returns when the build ends; the `boot` verb starts again a second
  later, and launchd (`KeepAlive`) and systemd (`Restart=always`, no start limit) restart the launcher itself.
- A build is started as `cores/<id>/core run <root> <id>`. Its standard input is the launcher's lifeline: the other
  end of a pair the launcher holds. When it ends, the launcher is gone, and the build exits. A dead launcher's build
  is never left running beside the next one, on launchd too, where the build leads a process group of its own.
- The launcher at `boot` is a copy of a core executable placed once by `install-boot`. `core install` never replaces
  it.
- The two service files are launchd's plist (`com.robotgamedevelopers.nexus-core`) and systemd's user unit
  (`nexus-core.service`), written by `service` and never parsed. Windows gets no third file: the server's core on
  Windows runs in WSL2 under systemd (the process model, open question 7). The launcher's code builds and is tested
  on Win32.
- The very first install has no fallback. If its first start fails, the launcher says so and boots nothing. That
  first core is set up at home.
- `core install` refusing from inside nexus (open question 4) is not part of layer 2. It needs the process tree and
  the connection, so it belongs to layers 4 and 5.
- Layer 1 gained three calls for layer 2, each with its tests: `durable_make_directory` (a directory whose entry is
  flushed into its parent, so a link never names a build a power loss would take away: the model's `noplacesync`
  witness), an executable flag on `durable_replace`, and `standard_handle`.
- Each layer has a row in `core/budget.txt` (its directory and its share, from the table above), checked by
  `build_unit_core_size` beside the total.

**Layer 5, held processes** (`core/held`, model `core/models/CoreHeld.tla`). Decided in layer 5:

- Held children (AI drivers, PTYs, helpers) are spawned by `core` with `NEXUS_CORE_HELD=<token>` stamped into
  their environment (overriding any caller-supplied value) and channel descriptors paired via `platform::local_pair`.
  All child-side descriptors are closed in `core` immediately after `Process::spawn`; core retains only its held ends.
- Across application-server disconnects (`disconnect_app`) and hot swaps (`begin_app`), active leases revoke so the
  new application epoch can re-lend descriptors via `platform::send_handle`, while held children keep running
  uninterrupted with no stdin EOF.
- `lend` polls the child first so an already-exited child atomically captures and delivers `ExitStatus` alongside
  residual descriptors (`DeadLentHasStatus`), refusing duplicate lends in the same active epoch without `reclaim`.
- `stop` calls `kill_group` and `wait` once (`StatusOnce`), refusing subsequent calls (`Code::closed`) without
  touching OS PIDs (`NoStrangerKilled`); `retire` closes core-held handles and prunes the record (`NoLeakedHandles`).
- `HeldTable` provides a narrow persistence adapter (`load`, `save_meta`, `upsert`, `remove`) for layer 3's
  `held_processes` table. Across a core restart (`open`), prior-epoch `running` rows become `State::lost` and are
  never re-attached by stale raw PID (`NoStaleAdopt`), and `adopt` checks `core_epoch` and identity `token`.
- Layer 1 gained `environment_value`, `environment_entries`, and `process_group_id`. `held::install` enforces the
  layer 5 origin guard for open question 4 (refusing calls carrying `NEXUS_CORE_HELD` or sharing a live held child's
  process group while `boot.lock` is held).

The acceptance test for core: from inside nexus, over the connection, install each of a set of broken application
builds (crashes at start, hangs at start, fails its check, wrong interface version, crashes after one minute, hangs
after one minute, presents no surface) and nexus comes back to the last good build each time, with the connection up
and the window never reloaded.

## The application layer

The application and scripting layers' own bottom-up lists (proposed, to be settled with Glenn) are in
[nexus-2-layers.md](nexus-2-layers.md).

What moves into it: everything that is not core. The tabs and their views, the tab strip and groups, Prax, the store,
secrets, sync, embedded Tailscale (as an option), drivers' logic, sessions, sprint, bus, services, MCP tools,
housekeeping, the Starlark hosts, and every customization of Glenn's and Patrick's.

Built from inside nexus: an AI edits the application source, builds on the server host or a bench, and asks core to
place and swap the build. The AI's own session is a held process, so it survives the swap. New tab types and apps
are C++ in the application build. This replaces the per-tab plugin DLL row (#920, `t-tab-dlls`).

The window stays up because it is core's: core presents the old pair's surface until the switch, then the new one's
from the next frame.

## Application dependencies

Glenn: "yes, i think C++, prax, and it can depend on schema too if we need." / "OK in the transition to the
core/application layers, I want application layer also to have minimal dependencies."

| allowed | why |
|---|---|
| C++ and its standard library | the language |
| Prax, and what Prax itself carries (QuickJS, TLS, audio and the rest) | the UI and the application's platform; what Prax depends on is Prax's own business |
| schema | the application's wire formats and records (`schema/Nexus.schema` today) |
| starlark-rust | the scripting engine |
| the vendor CLIs (`claude`, `codex`, `agy`, `grok`, `muse`) | only as external programs the drivers run, never linked |
| embedded Tailscale (Go, tsnet) | an optional application module only; the route home is the OS's Tailscale |

**Hard rule: no Node, TypeScript or Python.** Glenn: "I really really do not want node + typescript in application
layer, nor python." nexus 2 ships with none of them in the application layer at all, not "over time": the Claude
driver and the rpc driver are rewritten in C++ as part of nexus 2, and the old Python policy is deleted. The vendor
CLIs are external programs and do not count (`claude` happens to be a Node program; that is the vendor's business).

Everything else goes during the transition, folded into C++ as verbs of the one program (continuing `t-one-app`,
`t-mh-tools-verbs` and `t-mh-claude-no-node`):

| today | becomes |
|---|---|
| the Claude driver, Node and TypeScript (`drivers/claude`) | rewritten in C++ in the application server, running `claude`; part of nexus 2 |
| the rpc driver, Python (`drivers/rpc`, `nexus_rpc`): Codex, Antigravity, Grok, Muse | rewritten as C++ drivers, each running its vendor CLI; part of nexus 2 |
| the old Python policy (`policy/nexus_policy.py`, `nova_steer.py`, `ai_identity.py`) | deleted; what is still needed is C++ or Starlark |
| `nexus-claude-auth` (Python) | a verb |
| `nexus-policy` (the Rust CLI over the Starlark engine) | a verb; the engine stays |
| the Go helpers: `nexus-sprint`, `nexus-secrets`, `nexus-nova`, `nexus-tools`, `nexus-sandbox`, `nexus-config`, `nexus-roadmap`, `nexus-cairn`, `nexus-reserve` | verbs, one fold each |
| `nexus-sops` and `nexus-age-keygen` (Go, third-party) | **proposed**: the vault in C++, reading today's vaults, its crypto vendored as core's is |

Build and check time only, never shipped: test frameworks, TLC, the schema compiler, Cargo, and the Python and Go
scripts under `tools/` and `.github/` that build, stage and check.

**The build check (`build_unit_app_inputs`)**, like core's, lists the application library's allowed link inputs and
the programs it may run (the vendor CLIs; **proposed**: the OS's `ssh` and `git`, which it runs today), and fails the build on anything else. From the start of the application layer's work it refuses any `.js`, `.ts`
or `.py` runtime file in the application build and any `node` or `python` invocation by it; no exception list. A
Go helper not yet folded is on the list by name with its roadmap row, and that list only shrinks.

### Keeping the vendor CLIs up to date

Glenn: "when we use vendor programs (like claude CLI), i would like nexus to keep them up to date. Make sense?" An
application-layer responsibility, built on what nexus does today (docs/harness-updates.md, `models/HarnessUpdate.tla`,
the canary of PR #588, the Claude self-update of #596 and #795, codex placed in `harness-binaries`, rollback copies in
`harness-keep/<harness>/<version>`, pins in `harness_updates`). The details are **proposed**:

1. **Check**: each vendor CLI's official release channel, on a schedule (today: once a day, and once more when a
   start is refused as too old).
2. **Fetch** a new version from the vendor's own source only, and **verify** it by the vendor's signature or published
   checksum; a version that cannot be verified is not placed. Where a vendor publishes neither (Muse today), its own
   updater runs at a safe moment, as today.
3. **Place** it beside the current one, `harness-binaries/<name>-<version>`; the current version stays untouched.
4. **Canary**: the same as a build install: each AI on that harness starts on the new version with `--check`.
5. **Switch** new turns to it at each AI's next turn boundary, never mid-turn (today an install waits until no AI on
   the harness has a turn open; side by side placement removes that wait).
6. **Roll back** automatically to the previous version, kept, if the canary or the first real turns fail; the failed
   version is never tried again (`BrokenOnce`).
7. **Tell** the person and the AIs in one line what changed (today it is a server log line only).
8. **Pin**: a pin per harness stops its updates (today's `pins`, in Starlark config).

**nexus's own copies, only of harnesses in use.** Glenn: "assume somebody using nexus is simply not running the other
harnesses". nexus never relies on a CLI the person installed globally, nor on its config, login directory or updater.
It fetches each vendor CLI itself into its own folder (`harness-binaries` under the server's directory) the first time
an AI on that harness is added, and keeps it current; a harness no AI uses is never fetched or updated. The runtime a
CLI needs comes with the vendor's own distribution where the vendor ships one (a standalone binary); otherwise nexus
fetches the vendor-pinned runtime into the same folder, never a system install. Sign-in data stays per AI account
inside nexus's folder, as today. What each vendor ships today (read from docs/harness-updates.md):

| harness | the vendor ships | runtime nexus fetches |
|---|---|---|
| Claude Code (`claude`) | a native standalone binary per version (`claude-code-releases`) | none |
| Codex (`codex`) | a standalone binary per release and target (GitHub releases) | none |
| Grok (`grok`) | a binary per version and target (`grok-<version>-<target>`) | none |
| Antigravity (`agy`) | one binary | none |
| Muse (`muse`) | one binary; no update channel known | none; its source and channel to be found before it is fetched |

## nova-tools and nova-sprint in the application layer

Glenn: "for v2, consider all the things we need to do in nova-tools and nova-sprint as well, will move into the
application layer." / "Preferentially, the more we can do in application layer for nova-tools/sprint the better."
Later the same day: "plus the whole integration of nova-tools/nova-sprint, reimplemented from scratch inside
application layer and scripting layer (with as much in scripting layer as we can get away with)". Where each part
lands now is in [nexus-2-layers.md](nexus-2-layers.md); the "in nexus 2" column below is superseded by it where they
differ. Everything goes to the application layer; core gains nothing from them beyond the rescue additions above. Read from
mas-bandwidth/nova-tools (v2.0.107; Go 1.26, pgx, go-redis, hujson, yaml) and mas-bandwidth/nova-sprint (Go, pgx,
go.starlark.net, nova-tools) on 2026-12-04. Where each lands is **proposed**:

| tool | does | depends on today | in nexus 2 |
|---|---|---|---|
| nova-bus | short messages between named inboxes; `send`, `hook`, `who` | Go, Redis 6.2+ (streams) | C++, extending nexus's own bus (`src/server/bus_*`); messages in the application store |
| hooks | `nova-bus hook` per harness, waking a Claude, Codex, Grok or Antigravity session on a message | Go, each harness's hook mechanism | dropped as replaced: an AI in nexus is woken by its driver |
| nova-cairn | notes kept and searched across sessions | Go, local files | C++ verb and MCP tool; the files stay |
| nova-config | machines, services, AI friends and models as rows with history; Ansible inventory | Go, PostgreSQL | C++; rows in the application store with history; inventory written for the plays |
| nova-fleet | the fleet's plays: machines, services, runners, secrets deployed | Go, Ansible (`ansible-playbook`, Python), Tailscale API, PostgreSQL, Redis, ssh | C++ orchestration and records; the plays are the open question below |
| nova-reserve | a limit on jobs sharing a machine | Go, file locks | C++ verb |
| nova-sandbox | files and network a command may reach | Go, Landlock or macOS sandbox | C++, merged into nexus's process wall |
| nova-secrets | a command gets only the secrets it needs | Go, sops, age, git | C++ vault (row `n2-fold-sops-age`) |
| nova-roadmap | roadmap data and its rendered tables | Go, local files | C++ verb |
| nova-worker | runs a dealt card on a bench: git, the forge, the command, finish or failure (`modules/edge/worker`) | Go, git, GitHub | C++ in the application server of the bench's own nexus, which runs headless |
| nova-sprint | cards, deals, reviews, landing, rows, the dashboard | Go, PostgreSQL, Redis (the bus), Starlark (go.starlark.net) | C++ card machine and run service; policy stays Starlark, on starlark-rust; the dashboard is a nexus dashboard tab |
| services | the units the fleet installs: the run service, the dashboard, worker units, bus hooks, PostgreSQL, Redis, runners | launchd, systemd | the application server's own services; PostgreSQL and Redis dropped; GitHub runners stay external programs the plays install |

**PostgreSQL and Redis are replaced by the application store** (**proposed**): nova-config's rows, the sprint's cards
and the bus's messages are versioned records in the journal of one home server's application store (the Studio),
reached by the fleet's nexus servers over the link. Open: the sprint relies on PostgreSQL transactions today, so the
application store needs a transaction over several records before the sprint moves (row `n2-nova-sprint`).

**Ansible: needs Glenn's decision.** nova-fleet runs `ansible-playbook`, which is Python, and Glenn's standing rule is
"fleet = Ansible, always" (a fleet change is a record change plus a play run). The two ways:

- *Recommended*: Ansible stays an external program nexus runs, as a vendor CLI is: fetched with its own pinned
  runtime into nexus's folder, never linked, outside the application's own code. The rule holds, the plays stay, and
  no Python is in the application layer.
- Re-express the plays in Starlark over a C++ ssh executor: no Python anywhere, but every play rewritten and the
  standing rule changed.

## The scripting layer

Starlark carries customization and config, in both application hosts, from the `nexus-config` repository.

The live edit path: a file is saved (by the AI or by hand) → the application's store notices it → the host parses
and runs it with the last-good state as input, and runs the file's checks → on success it swaps the module between
two frames (the window) or two rounds (the server); a server change reaches the window over a channel → the next
frame shows it. No client or server reloads.

**The 100 ms bar**: from the save to the first presented frame with the change, under 100 ms, on the local server
and on a remote one. A functional test (it uses real time, so it is not a unit test) measures it on a bench and
fails if slower.

**On failure**: the last good version stays live; the error is shown in nexus with file, line and message, and
handed to the AI that made the edit.

**What Starlark can reach** (**proposed**): config values; the description of tabs, groups, views and keys; policy
hooks the hosts call (credentials, fleet, wall, sessions); bus and sprint glue. Not the file system, the network,
processes or secret bytes; every call bounded in steps and time (as `src/policy/limits` does today).

## The road from one program to nexus 2

| step | what | done when |
|---|---|---|
| 0 | This document agreed with Glenn (the core layer list is, 2026-12-04) | his word |
| 1 | Core's tree, new, with the dependency, size and `core-everywhere` checks from its first commit; core is written bottom up, not carved out of today's code | layers 1 and 2 secured; launchd and systemd point at the launcher: the biggest gap closed |
| 2 | Server side: core record, connection, held processes, interface, supervisor; today's server becomes the application server | layers 3 to 7 secured |
| 3 | Window side: the application window renders into its surface; core presents it | layer 8 secured; frame budget met |
| 4 | Rescue view | layer 9 secured; core acceptance test green |
| 5 | Application layer: today's code behind the interface as `application.dylib`; swapped from inside nexus | Glenn swaps a build while away from the homelab |
| 6 | Scripting: the live edit path and its 100 ms test | the test green on a remote server |
| 7 | Release nexus 2.0 | the release gate: the core acceptance test, `core-everywhere`, the core size and input checks, the 100 ms test, and **no Node/TypeScript/Python** in the application build (`build_unit_app_inputs`); then the repo's release tooling |

**Proposed**: nexus 2's application layer reads a 1.0 store as it is (`~/.nexus/server`, `~/.nexus/client`), so
going to 2 loses nothing, and going back to 1.0 is possible until nexus 2 writes a record version 1.0 cannot read.

**On main**: 1.0.x point releases continue there. A fix on main is ported to `v2` where the code it touches still
exists. No v2 work lands on main.

## Open questions, each with a recommendation

1. **Surface latency and the swap's frame boundary.** Presenting another process's surface adds one process hop per
   frame. *Recommend*: measure it against docs/frame-budget.md, and measure that the switch at the frame boundary
   shows no blank or torn frame, before layer 8 is called secured; a remote CALayer (CAContext) on macOS only if
   IOSurface misses the budget.
2. **iOS and Android** allow no child processes, no loaded code and no `ssh` program. *Recommend*: there, core and
   the application window are one app updated by store builds, with the application's in-app ssh (libssh2) to
   bootstrap the link there; the remote safety the brief asks for is the server's core at home, which is where bricking would
   strand Glenn.
3. **Store record changes and rollback.** A new build may write a record the last-good build cannot read.
   *Recommend*: application record changes are additive only, and the manifest states the record versions a build
   reads; core refuses a switch whose rollback target could not read what the new build writes.
4. **Proving "from outside nexus".** *Recommend*: `core install` refuses from nexus's process tree and from the
   connection, and the fallback core covers a bad install; no stronger proof of physical presence.
5. **Probation length, and keeping the old pair warm.** *Recommend*: 2 minutes with the old pair alive, set in
   core's config; a crash after probation restarts the last-good build.
6. **Version numbers.** *Recommend*: core has its own version line and the interface its major.minor; "nexus 2.x"
   names the release of a core and an application build together.
7. **Windows.** mosh's transport is POSIX and has never built on Windows. *Recommend*: a small Winsock shim under
   the POSIX names it uses, so mosh compiles unmodified and the core window on Windows holds its own link (the OS's
   OpenSSH client to bootstrap, DirectComposition to present); until then the relay in WSL2 carries it, as today.
8. **Compression.** *Recommend*: core without zlib, measured on a terminal workload before layer 4 is secured; zlib
   back, vendored and pinned, only if the bytes say so.
9. **Ansible** (needs Glenn's decision; see nova-tools and nova-sprint). *Recommend*: Ansible stays an external
   program nexus runs, with its own pinned runtime in nexus's folder, never linked; the plays and "fleet = Ansible,
   always" stay.
