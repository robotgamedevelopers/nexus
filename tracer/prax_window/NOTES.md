# The Prax window tracer: notes

Roadmap row 4.2. THROWAWAY: this folder proves that v1's Prax window can draw inside v2's application window process and
measures what that costs. The code is not the product; these notes are. The design it tests is
`docs/design/audit-2026-12-22/10-prax-window-tracer.md`.

**Result: the stated end was reached.** In v2's application window process, loaded by `Nexus --window-dylib`, v1's
view code drew its tab strip with one AI tab and its composer; a scripted person typed a prompt and pressed
Command-Enter; v1's sending bubble showed in the frame of the press, then the person's entry, then the AI's reply in
v1's transcript look, from v2's sync, with v2's engine running a stand-in vendor CLI. It cannot ship this way: the
CPU render is 20 ms a frame at 1920x1080 and 60 ms at a laptop's 2x screen. Two gaps to know: the reply grows in
one-second jumps (v2's push rate), and Han ideographs did not draw.

The log below was written as the work went; the numbers, the findings and the layers for the port follow it.

## Log

### 2026-12-22, set-up

- Branch `rowan/v2-window-tracer` from `stella/v2-main-1080-1222` at `0e67abf11` (v2 with main merged through v1.0.80).
- The one change to v2 proper: `--window-dylib PATH` in `app/engine/macos_client_main.mm`. The window child is started
  with that module as its `--dylib`; the server child keeps `application.dylib`.
- One more line outside this folder was needed and the design did not name it: the root `CMakeLists.txt` gains an
  opt-in `NEXUS_PRAX_WINDOW_TRACER` option that adds this directory in the v1-legacy configure. A top-level project of
  the tracer's own that adds the root as a subdirectory was not tried: the root uses `CMAKE_BINARY_DIR` in twenty places.

### 2026-12-22, the first build

- On mini-m5 (macOS 27.3, Xcode 27.3, cmake 3.31, ninja), `sh src/tracer/prax_window/run/build.sh v1` configured the
  v1-legacy tree with `-DNEXUS_PRAX_WINDOW_TRACER=ON` and built the one target `nexus_prax_window_tracer`: 806 steps
  (Prax, QuickJS, v1's libraries, the policy runtime in Rust, the tracer), about ten minutes with the wait for a CI
  slot, no compile cache. It compiled and linked at the first attempt.
- The design's fallback (an option in the v2 configure) was not needed. What made it work: v2's sources are a static
  library of their own inside the tracer, compiled as C++17 with v2's own include roots kept PRIVATE, and the two worlds
  meet only through `v2_side.h`, a header with no include of v1, v2 or Prax. No translation unit sees both worlds'
  headers. (Both worlds have `store/` and `sync/` directories with files of the same names, `codec.h`, `store.h`,
  `journal.h`; one include path holding both `src/` and `app/` would pick the wrong one silently.)
- The dylib is 37,878,824 bytes (Release, Prax's LTO on, not stripped), minimum macOS 26.0, built with SDK 27.3.
- It exports 16,514 symbols, not three: hidden visibility on the tracer's own targets does not reach the static
  libraries it links (Prax, v1's libraries, the Rust policy runtime), whose symbols are default-visible. v2's loader
  opens it RTLD_LOCAL, so nothing clashed. Five of them are Objective-C classes (Prax's media loaders), which live in a
  process-wide namespace whatever the dlopen flags.
- It links AppKit, Metal, AVFoundation, Carbon, UserNotifications, Network and Security, through Prax's app, GPU, media
  and net libraries. The window child never opens a window, but it loads all of them.
- Warnings: 54 `-Wswitch-enum` reports in `core/gen/CoreTable.h`, because the tracer compiles core's generated schema
  code with core's ordinary warnings and v2 compiles it with `-Wno-switch-enum`. Nothing else from v2's or the tracer's
  sources. (The log also has Rust's `rust-objcopy` strip warnings, which are the v1 tree's own.)

### 2026-12-22, the first frame (headless, from an ssh session)

- v2 built as `docs/v2-desktop-acceptance.md` says (`application`, `nexus_unified_client_app`), 228 steps, no warnings.
- `Nexus --headless --once --state-dir <empty dir> --window-dylib <tracer dylib>`, run from the ssh session, printed
  `Nexus.app interactive startup ok: bidirectional local sync and child IOSurface 960x600` and exited 0: v2's loader
  took the 26.0-minimum dylib into its 13.0-target process (settles that UNVERIFIED point: it loads, on macOS 27.3),
  the handshake and sync hello went through the copied transport, and core imported the IOSurface the tracer drew
  into. `evidence/ssh-once/01-first-frame.png` is that frame: v1's own "Connecting to nexus", drawn by v1's view code.
- This also settles the design's Mach-service point for the headless case: the child registered its
  `com.nexus.nxio.<pid>.<n>` bootstrap service and the parent looked it up, both inside one ssh session. (The window
  itself still needs the GUI session; that run is next.)
- Making v1's window before the handshake cost 64 ms in the child: font prefetch 48 ms, shaper warm 5.5 ms, client
  policy 9.7 ms, everything else under 1 ms. Core allows 5 s.
- The first frame's own work was 10.6 ms at 960x600 px, 4.9 ms of it the surface bridge making its three IOSurfaces.
- Not the tracer's, but seen: v2's stock children print five `objc[...]: Class NexusSurfaceView is implemented in both
  .../Nexus and .../application.dylib` warnings each, because the launcher and `application.dylib` both link
  core/window. The tracer dylib links no core/window, so a window child that loads it prints none.

### 2026-12-22, in the desktop session

- The window run needs the logged-in GUI session. A LaunchAgent plist in the run's own folder, started with
  `launchctl bootstrap gui/$(id -u) <plist>` and removed with `launchctl bootout`, did it with no sudo
  (`run/run.sh`). The Mach service worked there too.
- First attempt, the repository's own fixture (`app/tests/desktop_dual_claude_fixture.py`, installed as the desktop
  test installs it), reached the end in 7 s: tab strip with the one AI tab, composer, the prompt typed, Command-Enter,
  the sending bubble in the frame of the press, the person's entry, the reply. No code change was needed between the
  first headless frame and this.
- Surprise: the window was 480x300 px. The launcher hard-codes `viewport 960x600, scale 2.0` and makes the NSWindow
  960/2 by 600/2 points; mini-m5's display is 1920x1080 at 1x, so that is 480x300 px. There is no flag for the size.
  v1's window is cramped at 480x300 points, so the tracer got `NEXUS_TRACER_SIZE=WxH@S`: it draws at that size whatever
  the tick says, and core stretches the surface into its window. The numbers below at 1920x1080, 3024x1964 and
  5120x2880 come from that; the 480x300 ones are the real window.
- The repository's fixture answers one fixed prompt with the whole reply at once, so nothing grows. For the growth,
  `run/fake_claude_stream.py` is that fixture changed to stream `content_block_delta` events over about 5 s (Markdown,
  emoji, CJK). Both ran; the pictures of a reply growing are from the streaming copy.
- Han ideographs did not draw (see "Glyphs"). A probe was added to the tracer's summary to see why.
- Compiling v2's sources as C++20 inside the tracer (`-DNEXUS_TRACER_V2_STD=20`) also built with no error and the
  same warnings. Settles that UNVERIFIED point: v2's core platform, interface, runtime, store and sync sources are
  valid under v1's C++20.

## What ran, and where the evidence is

Machine: mini-m5, Apple M5 Pro, macOS 27.3, one display 1920x1080 at 1x and 60 Hz. Release build, Prax's LTO on.
Each folder under `evidence/` has the run's `tracer.log` (one line per frame with every phase, then SUMMARY lines),
its PNGs (the frame as drawn into the IOSurface slot, before it was committed to core), `processes.txt` (`ps` of the
run's processes, resident KB in the third column) and `launch.txt`.

| folder | what |
|---|---|
| `ssh-once` | headless `--once` from ssh: the first frame ever |
| `gui-repo-real` | the real window (480x300 at 1x), the repository's fixture |
| `gui-stream-real` | the real window, the streaming stand-in |
| `gui-stream-1080` | 1920x1080 at 1x, streaming: the pictures to look at first |
| `gui-stream-mbp14` | 3024x1964 at 2x (a 14-inch MacBook Pro's screen), streaming |
| `gui-stream-5k` | 5120x2880 at 2x, streaming (log and one picture) |
| `gui-stream-1080-rgba` | as 1080, rendered RGBA8 and swizzled as v2's window does (log only) |
| `gui-stock` | v2's own window, for its processes' memory |
| `build-logs` | the configure and build logs |

The pictures, in order: `01-first-frame` ("Connecting to nexus", before sync was ready), `02-ready` (tab strip, one AI
tab, composer), `03-typed`, `04-bubble` (v1's sending bubble, drawn in the frame of the Command-Enter),
`05-person-entry`, `06-reply-growing-1..3`, `07-reply-complete`, `08-idle-end`.

Core accepted every frame: in every run the child got a new tick after each frame, and the launcher sends a tick
only after it has taken the frame before as a valid IOSurface and handed it to the presenter (an invalid one ends the
pair and shows the rescue view, which no run's stderr reports). No screen capture was used, so nobody saw the window
itself; the headless run's `--once` check is core reading the presented surface back and finding it the right size
and not blank.

## The numbers

Per frame, in the window child, milliseconds; every frame after the first. "work" is tick received to surface
committed, less the tracer's own PNG writing. "interval" is tick to tick, which is what the person would see.

| run | pixels | work mean / p50 / p95 | CPU render mean | layout mean | begin + link | commit mean | interval mean | frames/s |
|---|---|---|---|---|---|---|---|---|
| real window, fixture | 480x300 | 3.0 / 2.9 / 4.8 | 2.3 | 0.16 | 0.03 | 0.51 | 20.7 | 48 |
| real window, streaming | 480x300 | 5.8 / 4.1 / 15.5 | 2.5 | 0.31 | 0.03 | 2.95 | 22.4 | 45 |
| 1080 at 1x | 1920x1080 | 19.9 / 20.2 / 22.2 | 19.3 | 0.17 | 0.01 | 0.21 | 27.4 | 37 |
| MacBook Pro 14 at 2x | 3024x1964 | 61.4 / 60.8 / 70.7 | 60.1 | 0.27 | 0.02 | 0.31 | 79.2 | 12.6 |
| 5K at 2x | 5120x2880 | 152.8 / 152.0 / 164.3 | 150.6 | 0.35 | 0.02 | 0.30 | 171 (idle) | 5.8 |

Against the budgets:

- **8.3 ms (120 Hz): met only in the 480x300 window** (p95 4.8 ms with the fixture). **16.6 ms (60 Hz): missed at
  1920x1080 at 1x** (20 ms) and by four times at a laptop's 2x screen.
- Everything that is v1's own work is small at every size: the frame start (link poll, mirror, policy) 0.01 to 0.05 ms,
  building the v1 `sync::Sessions` from v2's replica 0.01 ms (worst 0.19 ms; with a two-entry
  transcript, and v2 sends and decodes the whole transcript on each change, so a long history was not measured), the rounds (v1's build and Prax's
  layout) 0.1 to 0.6 ms, playing the compositor into a draw list 0.01 ms, the commit to core 0.2 to 0.5 ms. **The CPU
  render is the whole cost**: about 9.3 to 10.2 ns a pixel on this machine, every pixel every frame, on one thread
  (Prax's CPU backend has no threads). At that rate 8.3 ms is about 0.85 megapixels and 16.6 ms about 1.7.
- Rendering BGRA8 straight into the IOSurface slot works (`prDrawRendererRenderPixels` takes Bgra8 and a stride), so
  the swizzle v2's window does is not needed. With RGBA8 and a swizzle instead, 1080 was 21.5 ms against 19.9; the
  swizzle itself 0.18 ms.
- One slow layout in each streaming run, 32 to 44 ms, on the frame after the first emoji was typed: v1's known
  fallback-font hitch (`src/font_prefetch.h`), the same in v1's own window.
- The commit had a tail in one run only (`gui-stream-real`: 61 of 510 frames over 8 ms, worst 20 ms; one frame over
  8 ms in the 1080 run). Not explained.
- **Frames per second are capped by the launcher, not by the work, when the work is small**: 3 ms frames came 20.7 ms
  apart, 48 a second. The parent loop sleeps 16 ms, then polls AppKit, presents and ticks, with one frame in flight
  and no display link. When a frame takes longer than one loop (1080: 20 ms) the next tick waits for the loop after,
  so intervals were 24 or 43 ms.

Other measurements:

| | real window | 1080 | MacBook Pro 14 2x | 5K 2x |
|---|---|---|---|---|
| Command-Enter to the sending bubble drawn | 4.3 to 4.7 ms, the next frame | 19.5 ms, the next frame | 60.7 ms, the next frame | 155 ms, the next frame |
| Enter to the person's entry drawn | 124 to 159 ms | 158 ms | 452 ms | 1131 ms |
| server's ack to the state that holds the prompt | 73 to 113 ms | 24 to 49 ms | 73 ms | 159 ms |
| a sync change applied to the frame showing it committed, mean (worst) | 4.5 to 9.0 ms (17.8) | 23.4 ms (41.1) | 71.1 ms (78.7) | 170 ms (184) |
| frames a second while the reply grew | 43.5 | 37.5 | 12.3 | 2.6 (with PNGs between) |
| window child's memory, resident (`ps`) | 99 to 102 MB | 152 MB | 245 MB | 466 MB |

- The sending bubble is always in the first frame drawn after the key: v1's input path keeps its "shows on the
  press" rule here. Core presents that frame at its next loop, up to 16 ms later; that part was not measured.
- Time to first frame, real window: the launch (`launchctl bootstrap`) to the child's start 121 ms, the child's start
  to its first frame committed 212 ms, **launch to first frame 332 to 335 ms**. Of the child's 212 ms, making v1's
  window took 35 ms (fonts 17 to 48 ms, policy 7 to 10 ms) and its first frame's work 7 to 10 ms; the rest was waiting
  for the first tick, which core sends only once the server child is ready. (At the forced sizes the first frame's
  PNG is written before its commit, so those runs' first-frame times are inflated and not quoted.)
- Memory: v2's own window child is 62.6 MB resident at 480x300 (`gui-stock`); the tracer's is 99 MB at the same size
  (its footprint 61 MB), and it grows with the surface, since the bridge keeps three IOSurfaces of the frame's size.
  The parent is 87 MB and the server child 51 MB in every run.
- The dylib: 37,879,080 bytes as built, 29,806,392 stripped (`strip -x`). `application.dylib` is 29,789,568.
- **The 5 s deadline never tripped**: no frame took over 5 s in any run, and the parent never printed "application
  window stopped producing frames". The handshake's 5 s was used to 35 to 64 ms. (Each run's stderr ends with
  `write: Broken pipe` from the window child: that is the agent being removed at the end.)
- v1's `windowWantsFrame` was true after every frame while a prompt was open (the composer's cursor animates), so a
  rule of "draw only when v1 wants a frame" would have skipped none of these frames.
- **v2 pushes a growing reply about once a second.** The stand-in CLI wrote 24 characters every 120 ms; the window's
  replica changed at 4.2, 5.2, 6.3, 7.2 and 8.2 s (70, 260, 547, 738, 925 bytes). The reply grows in one-second jumps,
  each drawn within a frame or two of arriving.

## Findings

### The design's UNVERIFIED points

- An ssh session can register and look up the NXIO Mach service (headless). A LaunchAgent in `gui/<uid>` can too.
- dyld loads the 26.0-minimum dylib into the 13.0-target launcher on macOS 27.3.
- v2's C++17 sources compile in the v1-legacy tree, as C++17 and as C++20, with no change.
- The CPU renderer's speed: see above. It is not a path to ship at any real window size.
- Prax calls that need a `PrApp`: none was needed for what ran (see below).
- Whether Prax's Metal backend can render into an IOSurface it is handed: **not tested**. This tracer cannot answer it.
  (The second tracer did: yes, with no change to Prax. See `NOTES-GPU.md`.)

### View callbacks left unset

The tracer sets none of what `src/main.cpp` sets on the view. Unset: `copy`, `copyClip`, `paste`, `dropFiles`,
`dropText`, `openLink`, `unlock`, `quit`, `hide`, `restartClient`, `playChirp`, `setQuiet`, `selected`, `moved`,
`scaled`, `hideModeChanged`, `restoreTabLayout`. Also null: `view.terminals`, `view.board`, `host.terminals`,
`host.board`, the stores (`host.keep` false), `host.notify`, `host.attending`. FrameHost's `connect` sets the rest.

Nothing broke on screen and nothing crashed in the scripted path: v1's view and frame host run with all of these
unset, terminals and board included. What is missing is behaviour nobody was there to try: no sound on send (the
chirps go nowhere), no copy, no paste handling of v1's own, no link opening, nothing saved (tab order, drafts,
selection, text scale), no notifications, no quit, restart or hide. Each is a service the real port must give the
view from inside the child or ask core for.

### v1 actions with no v2 command

The scripted run sent four actions: one Send or Queue (Command-Enter), mapped onto `session.submit_prompt`, and three
answered locally with no command (Ensure for the AI's tab, and View). None was dropped in any run. Every other kind
would have been dropped and logged, because v2 has no command for it: Stop, TakeQueue, Create, Close, Load,
SetAccount, SetModel, SetEffort, the account and AI kinds, SecretAnswer and SecretCancel, the sign-in kinds,
SignOut, ResolveLimit, and the four terminal kinds. The script pressed none of them.

Two things about answers that the design did not have:

- **v2's ack is not v1's "applied".** v1 drops the sending bubble when the state's `nextAction` passes the action,
  and by then v1's server has the prompt in the transcript. v2 acks the command first and the transcript holding the
  person's entry arrives 24 to 159 ms later. Mapped naively the bubble vanishes and the entry appears some frames
  later. The adapter holds an action as pending until it is both acked and found in the session's transcript or
  queue (`v2_link_port.cpp`). The port needs that as a rule, or a "this state has applied commands through N" mark
  in the replicated state itself.
- A refused command has a reason string and v1's link has nowhere to put it (the tracer logs it). None was refused.

### Input fields the mapping could not fill

Only keys and text were exercised (153 events, no key code missing). By reading `core/interface/interface.h` and
`core/window/apple.mm` against `pr/app_event.h`:

- Key codes: core sends the macOS virtual key code; Prax wants its own `PrAppKeyCode`. Prax's NSView backend has the
  table and exposes no function for it, so the tracer carries a copy (`input_map.cpp`).
- `key_sym` is one UTF-16 unit of `charactersIgnoringModifiers`: a key whose character is outside the BMP has no
  `PrAppKey`, and Prax's printable keys stop at 255 in this mapping. `keyboard.text` is not filled.
- **Paste**: core reads the pasteboard on Command-V and sends the text as an ordinary text input. v1 never sees a
  Paste event, so its own paste path (a long paste becoming an attachment, images, files) is bypassed.
- Composition: core sends marked text with `composing` set and the caret's byte offset in `key_sym`. It maps to
  CompositionUpdate with an empty selection at the caret, and an empty marked text to CompositionEnd. Prax's
  selection range within the marked text is lost. The caret rectangle going back to core (v2's composer caret
  channel) is not sent by the tracer, so an input method's window would sit in the wrong place. Not exercised.
- Pointer: no click count (a double click is two single clicks), no pointer type, pressure or id, left button only.
  Positions were taken to be logical points from the top left; not exercised.
- Scroll: `scroll_phase` is never set by `apple.mm`, so there is no begin, end or momentum; a wheel's line steps are
  already multiplied into pixels. Not exercised.
- Resize and focus inputs have no Prax event. The size comes with the tick. Focus matters to v1 (the overlay hides
  when it loses the keyboard; `host.attending`), and nothing carries it.
- Modifiers map bit for bit (core's `mod::` values are Prax's).
- The layout tree is made for one pixel ratio. The tracer makes it at the first tick and again if a tick names
  another ratio (the window moved to another display); that second case was not exercised.

### Build friction

- C++ standard: none. v2's sources build as C++17 or C++20 beside v1's C++20.
- Headers: the two trees cannot share an include path (`store/`, `sync/` and their `codec.h`, `store.h`,
  `journal.h` exist in both; so do `platform.h` and `client_lock.h`). Solved by never including both in one
  translation unit: `v2_side.h` is the only thing both sides see, and it is plain C++.
- Namespaces did not clash (`nexus::sync` and `nexus::app::sync`, `nexus::store` and `nexus::app::store`), but two
  enums with the same names have different orders: v2's `Activity` is Idle, Busy, Working, Down and v1's is Idle,
  Busy, Down, Working. A cast between them would compile and be wrong.
- Warnings: only the generated schema's `-Wswitch-enum` (above). The tracer's own sources pass v1's `-Werror` set.
- Symbols: 16,514 exported, five Objective-C classes among them; no clash seen under RTLD_LOCAL.
- Deployment target: the dylib is 26.0, the launcher 13.0. It loads on 27.3. On a Mac older than 26 it would not,
  which is Prax's floor and v1's already.
- Frameworks: the window child loads AppKit, Metal, AVFoundation, Carbon and more through Prax and never uses them.
- `engine.cpp` keeps `L6SyncTransport`, `L6WindowHandler` and the manifest in an anonymous namespace, so the
  tracer copies all three (`v2_side.cpp`). The port needs them in a library.
- The root `CMakeLists.txt` needed an opt-in hook; Prax exists only in the v1-legacy configure, and the launcher only
  in the v2 one, so two configures and two build directories are needed to get one running window.

### Prax calls that wanted a `PrApp`

None, for everything that ran: fonts, shaper, layout tree, ui context, kit, compositor, memory device, CPU renderer,
texture cache, glyph decoder, and v1's FrameHost, View and Model all work with no `PrApp`, no window and no GPU.
`prAppDisplayDefault()` needs none. By reading, the calls in v1's window libraries that do take an app or need its
loop are few: `prAppDataWrite` (`src/clip_write.cpp`, the clipboard), `prAppOpenUrl` (`src/url_opener.cpp`,
`src/board.cpp`), `prAppWake` (`src/terminals.cpp`, `src/board.cpp`). Everything else that needs a `PrApp` is in
`src/main.cpp`, which the embedded window replaces: the window's visibility, opacity, position, state and pointer
passthrough, `prAppWindowRequestFrame`, timers, the hotkey, the clipboard reads, power, displays.

### Glyphs

- Latin, Greek, Cyrillic, accents, arrows and maths, kana and hangul drew correctly, at 1x and 2x.
- Markdown drew as v1 draws it: heading, bold, italic, inline code, link, bullets, a fenced code block, a table, a
  numbered list with a wrapped item, a block quote.
- Emoji drew in colour, including a ZWJ sequence and a flag.
- **Han ideographs and CJK punctuation drew nothing, with no width**, in the composer, in the person's bubble and in
  the reply ("日本語" and "、中文文本，" are simply absent from the pictures; the model held the text, since the draft
  compared equal to the prompt). The probe in each log's SUMMARY shows the font set did take the system's family
  for them, `.PingFang UI SC`, from
  `/System/Library/PrivateFrameworks/FontServices.framework/Resources/Reserved/PingFangUI.ttc`, while kana came from
  `CJKSymbolsFallback.ttc` and hangul from `AppleSDGothicNeo.ttc`. So the family is found and its glyphs still do not
  shape or draw. This is Prax's font and text code on this macOS, with nothing of the embedding in it; whether
  v1's own window on macOS 27 has the same gap was not checked (it needs v1's app built and run). Check that before
  the port: if v1's GPU window draws Han, the gap is in the path the tracer used.

## For the port: the layers, bottom up

1. **One build that has both worlds.** Today Prax is only in the v1-legacy configure and the launcher only in v2's.
   Decide where the window module lives, export three symbols instead of 16,514, and settle the 26.0 floor.
   Depends on nothing.
2. **The window child's runtime as a library**: handshake, receive loop, pair transport, WindowSync, the surface
   bridge, drain and handover, lifted out of `engine.cpp`'s anonymous namespace so that a second window module does
   not copy them. Depends on 1.
3. **The frame path.** A render target that is not the CPU: Prax's Metal device drawing into the slot's IOSurface (a
   Prax capability to ask its author for, still unverified), with a fence before commit; or the remote layer. With
   it: a tick driven by the display, more than one frame in flight, a way for the child to say "nothing changed"
   to a tick, RGBA16F slots for HDR. The launcher's window size and scale must come from the real window, not from
   960x600 over 2. Depends on 2, on Prax, and on a minor version of core's interface.
4. **Input.** The interface's Input made whole (click count, pointer type, scroll phase, paste as its own kind, focus
   and active, the key's text), Prax's key code table exposed, composition with its range and the caret rectangle
   going back. Depends on 2 and the same interface version as 3.
5. **Data down**: the adapter from v2's replica to v1's `sync::Sessions`. The tracer's is 200 lines and costs
   0.01 ms. What it cannot fill needs v2's server to publish it: per-session harness, account, model, effort, names,
   goal and clean flag; tool and bus entries and the answer, compaction and detail marks; credits' reset time and
   account; usage; the AIs' accounts and readiness; dashboards; time since the server was heard; a transcript sent
   by change and a growing reply pushed faster than once a second. Depends on 2 and on engine and sync work.
6. **Actions up**: a v2 command for each v1 action kind, the "applied through N" mark (or the pending-until-shown
   rule), refusals shown as notices, and what happens to actions in flight when the pair restarts. Depends on 5.
7. **The services the view asks for** (what `main.cpp` sets): clipboard, links, sounds, notifications, drag and
   drop, attachments and uploads, power and display facts, quit, restart, hide. Each is done in the child with no
   `PrApp`, or becomes a message to core. Depends on 2 and 4.
8. **What the window keeps**: the client home (tab order, layout, selection, drafts and held messages, text scale,
   hide mode), the policy bundle, and the same state as handover bytes for a swap with the window up. Depends on
   5 to 7.
9. **Overlay behaviour**: the hotkey, covering the screen, hiding on losing the keyboard, focus return, zoom and
   fade, opacity, in core or as window-control messages. Depends on 3, 4 and 7.
10. **The other tabs**: terminals (PTYs live in the server's core in v2), dashboards and the board (the page engine,
    network, textures), sprint. Depends on 5, 6 and 7.
11. **Sign-in, the secret dialog and the vault channel.** Depends on 5 and 6.
12. **Mobile**, where there are no child processes: v1's mobile mains with the adapter of 5 and 6.

Layers 1, 2, 5 and 6 can start now and are independent of the frame path. Layer 3 is the one with an open question
that someone else (Prax's author) has to answer, and it decides whether the result can be shipped at all.

## What was not done

- Nobody looked at the screen: no screen capture, by instruction. The pictures are the IOSurface's content.
- Pointer, scroll, paste, input-method composition, resize, a change of scale, and the overlay were not exercised.
- No real provider: the repository's fixture and the tracer's streaming copy of it.
- The display is 60 Hz; nothing here says how 120 Hz behaves beyond the work times.
- v1's own window was not built and run for comparison (Han glyphs, frame cost).
- No swap, no handover, no rescue view with the Prax window up.

## The bench Mac afterwards

- No sudo was used and nothing was installed. Every build held one slot of the CI pool
  (`nova-reserve run --why rowan-window-tracer --dir /var/lib/nova-ci-builds`), niced. The app ran only as a
  LaunchAgent of the tracer's own label, from the run's folder, with its own `--state-dir` and `--no-overlay`; the
  agent was removed after each run and no process was left.
- The working folder (`rowan-working/nexus-v2-window-tracer`: the tree, both build directories, the runs) was deleted
  at the end.
- One thing is left outside it: 27 crash reports named `rust-objcopy-2026-12-22-0312xx` to `-0314xx` in
  `~/Library/Logs/DiagnosticReports`. The bench's Rust toolchain (`~/sdk/rust-1.98.1`) has a `rust-objcopy` that
  cannot load `@rpath/libLLVM.dylib`, so every Rust strip step of the repository's own build aborts, cargo carries on
  with a warning (`evidence/build-logs/build-v1-1.log`), and macOS writes a report. Their times are the tracer's two
  from-scratch builds. They were left in place because the reports themselves do not name the build that caused them.
  A CI job that compiles Rust without its cache will hit the same fault.
