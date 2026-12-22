# 10. The Prax window tracer: v1's view inside v2's application window

A read-only design study for row 4.2 of the swap table, written 2026-12-22 at `e78f32ba9`. Nothing was built or run. Every path is relative to the v2 tree. "V2-PORT-PLAN" is the plan of 2026-12-10 for moving v1's window code to upstream Prax. Anything that could not be confirmed is marked UNVERIFIED.

## Summary

1. On the Mac today, the Nexus.app parent owns the NSWindow. The window child draws a full frame in software for each `frame_tick`, writes it into one of three BGRA IOSurfaces, and hands it over as a Mach-port capability. There is no damage, and only one frame is in flight.
2. v1 runs inside Prax's own app, window and GPU swap chain (`prStudioAppRun`). But v1 can already draw its whole window with no window and no GPU (`OffscreenFrame`). It can also run its frame logic against any `LinkPort` (`test_frames.cpp`'s `FakeLink`).
3. Recommended embedding: (a) Prax renders offscreen in the window child into the IOSurface that core presents. The tracer uses the CPU path that exists today. The real port moves to a GPU render into the IOSurface, which needs a Prax capability that could not be confirmed. This keeps Prax out of core and keeps the window core's across a swap.
4. The smallest data adapter is a `V2LinkPort : nexus::LinkPort`. It builds a v1 `sync::Sessions` from v2's `roster`, `session_transcript`, `session_cursor` and `session_prompt_queue`, and maps v1's `Send` action onto `session.submit_prompt`. v1's FrameHost, Mirror, Model and View stay unchanged.
5. The tracer is one new dylib with the window entry (built in the v1-legacy configure, which already has Prax and v1's libraries) plus a `--window-dylib` flag in the v2 launcher. It runs on a macOS 26 Mac in a logged-in GUI session and measures frame cost and key-to-screen latency.

## 1. How v2 presents a window today

**Who owns the OS window.** The Nexus.app parent process runs `core::window::Presenter` with `AppleHost`.
- It creates the NSWindow (`core/window/apple.mm:193-242`). In overlay mode it is borderless at `NSStatusWindowLevel` (`apple.mm:201-210`), with a Carbon Command-backtick hotkey (`apple.mm:489-506`).
- The parent's main is `app/engine/macos_client_main.mm` (`run_live_window`, lines 396-453). It is linked with `nexus_app_engine` (`app/CMakeLists.txt:250-258`). So on the desktop today the "core" process is not a core-only binary.
- It refuses to start without a GUI session (`macos_client_main.mm:414-416`; `apple.mm:144-147`).
- The default size is 960x600 px at scale 2.0 (`macos_client_main.mm:467-469`).

**The surface (macOS).**
- The child's `MacSurfaceBridge` makes three BGRA32 IOSurfaces (`app/application/surface_bridge_mac.mm:237-269`).
- It registers a Mach bootstrap service named `com.nexus.nxio.<pid>.<n>` (lines 73-89) and answers port requests on a thread (lines 286-348).
- On commit it writes an "NXIO" capability (magic, slot, token, service name) into an unlinked temp file. That file's descriptor is the handle sent to the parent (lines 180-211).
- The parent reads the capability, asks the service for the IOSurface's Mach port, and imports it with `IOSurfaceLookupFromMachPort`. It caches up to 6 imports (`apple.mm:132-143, 276-289, 575`).
- It presents by setting `CALayer.contents` to the IOSurface (`apple.mm:328-346`).

**The surface (Linux).** The bridge uses memfd, with a `shm_open` fallback, and mmap (`surface_bridge_linux.cpp:26-37, 179`). Core presents through `wl_shm` (`core/window/linux.cpp:33-34, 75`).

**The frame protocol.** Core asks for every frame.
- The parent loop calls `presenter.tick_frame`, then `pair->step`, then sleeps 16 ms (`macos_client_main.mm:422-452`).
- `tick_frame` polls AppKit, reads geometry and scale from `backingScaleFactor`, and commits the newest ready surface (`core/window/presenter.cpp:416-479`; `apple.mm:161-174`).
- `step` sends a `frame_tick` only when no frame is pending. One frame is in flight, with a 5 s deadline (`macos_client_main.mm:228-240, 70`).
- `FrameTick` carries the frame number, pixel size, logical size and scale (`core/interface/interface.h:84-88`).
- The child renders at exactly that size (`app/engine/engine.cpp:4346-4359`). It swizzles RGBA to BGRA into the slot (4369-4378). It sends the composer caret on its own channel (4386-4389). Then it sends `Surface{frame_number, w, h, scale, kind=iosurface, stride, format=2}` with the handle, and a heartbeat (4380-4392).
- The parent accepts only the pending frame number, kind iosurface and a valid handle (`macos_client_main.mm:276-288`).
- There are no damage rectangles: `Surface` has none (`interface.h:90-96`).
- On resize, the presenter queues a resize input event (`presenter.cpp:426-435`) and stretches the old surface until one of the new size arrives (`presenter.cpp:198-222`; `apple.mm:88-111`).

**Input.**
- `AppleHost::poll_events` reads NSEvents. Keys go through `NexusCoreTextInputView` for IME. Command-V is read from the pasteboard in the parent. Pointer and scroll events are translated. The rescue chord is intercepted (`apple.mm:378-453`).
- Events queue in the presenter (256 deep, `core/window/window.h:22`). `step` pops them and sends `Input` messages to the window child (`macos_client_main.mm:209-226`).
- `Input` carries the kind, modifiers, mac `key_code`, `key_sym`, text, composing flag, pointer x/y and deltas, and resize/scale (`interface.h:32-34, 98-109`).
- In the child, `AppHost::recv_once` dispatches to `L6WindowHandler::on_input`, which calls `route_input` (`engine.cpp:4336-4339, 3923-3975`).
- The child has no loop of its own. It blocks in `recv_once` (`engine.cpp:4622-4629`). It is started as `Nexus --app-window --dylib <path>` and `dlopen`s the dylib (`macos_client_main.mm:82-95, 321-345`; `app/runtime/loader.cpp:109-120`).

## 2. How v1's window gets on screen

**Creation.** `src/main.cpp` does it. `src/window_app.cpp` does not: it is the Starlark window description compiled into key captures and panel draws (`src/window_app.h:1`).
- main makes the font set (`main.cpp:2296-2299`) and a `PrStudioWindowDesc`. That holds the Overlay or Normal role, backdrop, transparency, hidden-at-start, `PrGpuSwapChainIntent_Hdr`, and the callbacks `open`, `palette`, `beginFrame`, `event`, `build`, `laidOut`, `close` and `trace` (`main.cpp:2320-2342`).
- It sets `PrAppOptions` (Desktop window model, Accessory presence) and calls `prStudioAppRun` (`main.cpp:2343-2359`). Prax then owns the NSApplication, the window, the GPU device, the swap chain, the kit, the UI and the shaper (V2-PORT-PLAN, section 2).

**Frame loop.** Prax drives it.
- `beginFrame` (`main.cpp:986`) runs `FrameHost::beginFrame`. That polls the link into the model (`src/frame_host.h:396-421`; `frame_host.cpp:799`).
- `build` calls `FrameHost::build`, which calls `buildWindow` (`main.cpp:1321-1331`).
- `laidOut` returns `windowWantsFrame`, so Prax draws only while frames are wanted (`main.cpp:1333-1345`). Other paths ask with `prAppWindowRequestFrame` (`main.cpp:451, 512, 595`).
- The budget is 120 Hz, 8.3 ms a frame (`frame_host.h:12`; `docs/frame-budget.md:3`).

**Input.** Prax delivers `PrAppEvent`s to `event` (`main.cpp:1284-1319`), which calls `FrameHost::event`. Anything not taken goes to `prUiPushEvent(ui, kPrUiViewportMain, ...)`, as `tests/window/test_frames.cpp:466-473` shows.

**The link.** FrameHost reads the server only through `LinkPort`: `poll(LinkState*)` and `send(Action)` (`src/link_port.h:23-41, 78-111`; `frame_host.h:363-387`). That interface carries "no Prax and no OS" so the Windows relay can serve it (`link_port.h:1-4`). The tests use `FakeLink` (`test_frames.cpp:146-182`).

**What Prax needs from the platform.**
- A live window needs Prax's app backend and an `NsView` surface. v1's overlay code works on that NSView: cover screen, focus return, foreground priority, notch, app-switcher watch (`src/platform.h:53-150`; `src/platform_mac.mm:272-481`).
- Prax can lay out and draw with no window and no GPU. `OffscreenFrame` uses a memory GPU device (`src/offscreen.cpp:85`), records the compositor into a draw list (174-189), and renders it on the CPU with `prDrawRendererRenderPixels` into an RGBA8 or RGBA16F buffer (190-210).
- The frame-budget test runs FrameHost, View and Model headless on `prGpuMemoryCreate` (`test_frames.cpp:260-360, 384-423`).
- v1 already splits a host that owns the window from a dyld-loaded module that draws (`src/client_module.h:7-14`). It is the same seam v2 wants, one level coarser.

**What could not be confirmed without Prax's source.** Prax is not on disk in the audit tree: there is no build directory.
- UNVERIFIED: whether Prax's Metal backend can render into an IOSurface-backed texture it is handed. The only surface kinds nexus uses are `NsView`, `UiView`, `Hwnd` and `Wayland`. Upstream's `PrLayoutCompositorDesc.target` and lib/draw presenter (V2-PORT-PLAN) may cover it.
- UNVERIFIED: how fast the CPU renderer is at full screen and 2x.
- UNVERIFIED: whether Prax calls that need a `PrApp` (`prAppData*` clipboard, `prAppWake`, timers) have any windowless form.

## 3. Embedding options

**(a) Prax renders offscreen in the window child, into the IOSurface core presents.**
- (a1), CPU: `OffscreenFrame`'s path renders RGBA, which is swizzled into a bridge slot. It needs no Prax change. Risk: CPU raster time at screen size, probably far from 8.3 ms (UNVERIFIED; the tracer measures it). It is also SDR only, because the slots are BGRA8 (`surface_bridge_mac.mm:24, 240-247`).
- (a2), GPU: Prax's Metal device renders into an `MTLTexture` made on the slot's IOSurface. It needs a Prax API for an external render target (UNVERIFIED) and a GPU fence before commit. Risk: Prax API work, which goes to Prax's author as a request.
- Both keep core free of Prax, keep the window core's, and use the existing presenter swap at a frame boundary (`presenter.cpp:321-330, 455-469`).

**(b) The window child owns a real Prax window, and core's window role shrinks.**
- It needs v1's mains nearly as they are.
- It fails the contract. A swap starts a new process, so the NSWindow is torn down and remade, but the window must never reload (`docs/design/nexus-2.md:52`). The rescue view must be drawn by core in core's window (`nexus-2.md:67-69`), so a child crash flips windows.
- It fits only iOS and Android, where there are no child processes (`nexus-2.md:563-566`).

**(c) A remote layer.** The child renders with Prax into its own CAMetalLayer and exports it through CAContext. Core hosts it with CALayerHost.
- It is zero-copy, synced to the display, and HDR comes free. The design already names it as the alternative (`nexus-2.md:115, 559-562`).
- It needs a private API and a Prax surface kind for a bare CAMetalLayer (UNVERIFIED). Risk: macOS updates breaking a private API inside core.

**(d) Core draws the child's draw lists.** Rejected: core would link Prax.

**Fit with the safety contract.** (a) fits it fully: core links no Prax, and core keeps the window, the last surface and the rescue view. (c) also fits, at the cost of a private API. (b) does not fit on the desktop.

**Recommendation: (a).** The tracer uses (a1). The real port targets (a2), with (c) as the fallback if (a2) misses the frame budget.

## 4. The data side

v1's view reads the Model (`src/model.h:88-246`: tabs, transcript entries, draft, queue, held text) and the View's callbacks (`src/view.h:539-829`). FrameHost and Mirror fill these from `sync::Sessions` (`src/sync/sessions.h:62-375`; `src/sync/mirror.h:37-80`). v2's window reads the kinds the server exposes (`engine.cpp:4241-4245`) through `sync_from_engine` (`app/window/window_shell.cpp:907-1000`).

| v1 needs | v2 sync carries | gap |
|---|---|---|
| AI list (`ServerAI`, sessions.h:140-150) | `roster`: `session:<id>` to AI, `primary:<ai>` to id (engine.cpp:2135-2174) | no accounts, readiness, model or harness |
| Session info: harness, account, model, effort, names, clean, goal, limit offers (sessions.h:62-99) | name lives in `session_name`, which is not exposed (engine.cpp:4241-4245) | all of it |
| Entries: Person, AI, Notice, Tool, Bus; closed/open, continues, peer, answer, compaction, detailStart (sessions.h:101-136; model.h:25-48) | `session_transcript`: Person, Ai, CommandNotice; sealed, continues, peer (app/sync/session_cursor.h:359-372) | no Tool, Bus, answer, compaction or detail; the whole transcript is sent again on every change |
| Streaming open entry (Mirror::open) | an unsealed Ai entry plus `open_turn_id` | carried, but the server pushes about once a second |
| Work groups and tool rows (view.h:780; EntryKind::Tool) | none | a tool kind in the projection |
| Activity and active agents (sessions.h:155, 196-199) | `session_cursor` (session_cursor.h:38, 143-149) | a mapping only |
| Credits: out, resetAt, account (sessions.h:164-169) | `credits_out` only (cursor; `session_status`) | resetAt and account |
| compacting, attention, viewing | none | all three |
| Usage (`SessionUsage`, sessions.h:171-186) | `session_meter` is exposed but never published | publish it |
| /agents | `session_agents` (session_cursor.h:189-203) | carried |
| Queue | `session_prompt_queue` (app/sync/prompt_outbox.h:28) | carried |
| Action acks for the sending and held bubbles (`Sessions::nextAction`; frame_host.cpp:871-915) | command results by `cmd_seq` and `acked_command_watermark` (app/sync/sync.h:401-427) | map numbers |
| Drafts and held text | both sides keep them in the window (frame_host.h:353-357; v2 composer checkpoint) | none |
| Attachments | none; v2 refuses non-plain drafts (engine.cpp:1883-1886) | uploads |
| Reply images (`LinkPort::requestImage`) | `sync.blob` and `request_blob` (sync.h:402, 419) | an adapter |
| Secret requests and sign-in offers | none | both |
| Dashboards | `sprint` records, drawn by Starlark | a different model |
| Terminals | none | everything |
| UI bundle and policy | the `ui_layer` kind | a different format from v1's policy bundle |
| Driver down, error, sign-in hold | `session_status` (prompt_outbox.h:80-97) | turn into notices and Down |
| Actions: Send, Queue, Stop, TakeQueue, Create, Ensure, Close, View, account, secret, terminal, Load (src/sync/actions.h:28-95) | `session.submit_prompt`, `session.create` (prompt_outbox.h:31; engine.cpp:1943) | only send and create; slash commands go as prompt text |
| Link phase and time since heard | `WindowSync::ready()`; time since heard is not tracked | an adapter |

**Smallest adapter for the tracer: `V2LinkPort : nexus::LinkPort`**, in the window dylib, over a v2 `WindowSync`.
- `poll()` runs when `applied_seq` changed.
  - It builds a `sync::Sessions` and calls `setAIs` with the names from `roster` `primary:*`.
  - For each `session:<id>` it builds a `SessionView{id, info.aiName, first=0, ...}`. The entries come from `session_transcript`: Person becomes Person (closed); a sealed Ai becomes AI (closed); an unsealed Ai becomes AI (open); CommandNotice becomes Notice.
  - Activity comes from `session_cursor` and the queue from `session_prompt_queue`.
  - It sets `nextAction` to one past the highest action whose `cmd_seq` the server has acknowledged.
  - Phase is Connected when `ready()`, otherwise Connecting.
- `send(Action)`:
  - Send and Queue call `send_command(kCmdSessionSubmitPrompt, encode_submit_prompt_payload({sid, text}))`.
  - Ensure and View do nothing and return a number.
  - Any other kind is logged and counted.
- The transport (`L6SyncTransport`, engine.cpp:4136-4225) is in an anonymous namespace, so the tracer copies it.

## 5. The tracer

**Steps.**
1. **v2 launcher (the one v2 change).** Add `--window-dylib PATH` to `app/engine/macos_client_main.mm` (the argument parsing at 484-513 and `LocalApplicationPair::start` at 159-166). The window child then loads the tracer dylib, while the server child keeps `application.dylib` (82-95).
2. **The tracer dylib.** Make a new directory, for example `tracer/prax_window/` (thrown away later), with:
   - `entry.cpp`, exporting the three ABI symbols (`app/runtime/abi.h:29-62`). Its manifest copies `unified_engine_manifest`'s values (engine.cpp:4455 on), so `check_app_manifest` passes (`loader.cpp:194-220`).
   - `handler.cpp`, an `AppHandler` shaped like `L6WindowHandler` (engine.cpp:4326-4451) and run like `run_unified_l6_side`'s window branch (4595-4629).
   - `v2_link_port.cpp`, the adapter from section 4.
   - `input_map.cpp`, which turns `interface::Input` into a `PrAppEvent`. For text, Enter, Command-Enter, Backspace, arrows and pointer, use the key builders in `test_frames.cpp:475-510` as the pattern.
3. **Set-up.** Copy the `Window` constructor in `test_frames.cpp:300-360`:
   - fonts and `FontPrefetch`, shaper, layout tree, `createUi`, kit with theme, and a texture cache on `prGpuMemoryCreate`;
   - `Look`, `View` and `Model` with no AIs;
   - `host.model`, `host.view` and `host.ui`;
   - `host.connect(&v2link, "local")`, `view.application->watch(...)` and `windowApp.update(...)`.
4. **`on_frame_tick`.**
   - Set extent to the logical size from the tick, at the tick's scale.
   - Call `host.beginFrame(kit, fonts, now, display)`, then `prUiFrame` with `host.build` (test_frames.cpp:400-414).
   - Run the compositor play and the CPU render (offscreen.cpp:174-210) at pixel size.
   - Swizzle into a `make_surface_bridge()` slot. Commit, `submit_surface` and heartbeat (engine.cpp:4361-4392).
   - Time each phase.
5. **`on_input`.** Map the input, then call `host.event(e)`, or `prUiPushEvent(ui, kPrUiViewportMain, &e)` if FrameHost does not take it. **`on_channel`.** Call `transport.accept` and `win_sync.tick()`.
6. **Build target.** In the v1-legacy configure (`-DNEXUS_V1_LEGACY=ON`), which already has Prax (`CMakeLists.txt:232-234`), C++20 (168), macOS 26.0 (129), `nexus_frame` and `nexus_view` (882-920), add:
   - `add_library(nexus_prax_window_tracer SHARED ...)`, linking `nexus_frame`;
   - and compiling these v2 sources directly: `core/platform`, `core/gen` schema plus `core/interface/interface.cpp`, `app/runtime/runtime.cpp`, `app/store`, `app/sync`, and `app/application/surface_bridge_mac.mm`.
   - Fallback: if those C++17 sources fail under v1's C++20 or its warnings (UNVERIFIED), use an opt-in option in the v2 configure that includes `cmake/prax.cmake`. Keep it out of `nexus_app_engine`, which the parent links.
7. **Builds.** Build v2's `application` and `nexus_unified_client_app` (`docs/v2-desktop-acceptance.md:14-18`) and the tracer in a second build directory. Run:
   `Nexus --no-overlay --state-dir $V2_STATE --window-dylib <tracer.dylib>`
   `$V2_STATE` holds one enrolled AI (`docs/v2-desktop-acceptance.md:27`).

**Where it must run.** A Mac on macOS 26, because the Prax pin needs 26.0. It needs a logged-in GUI session (`apple.mm:144-147`), and the app should be started from Terminal inside that session.
- UNVERIFIED: whether an ssh session can register and look up the NXIO Mach service (`surface_bridge_mac.mm:85`; `apple.mm:133`).
- UNVERIFIED: whether dyld loads the 26.0-minimum dylib into the 13.0-target host. It is expected to work on macOS 26.

**Stated end.**
- **On screen:** core's window shows v1's tab strip with one AI tab and v1's composer. The person types a prompt and presses Command-Enter. v1's sending bubble shows at once, then the person's entry. Then the AI's reply grows in v1's transcript look: Markdown, system fonts, emoji. The locked composer table comes with v1's code (`docs/ui-configuration.md:232-245`).
- **Measured:**
  - per-frame milliseconds for each phase (poll, layout, CPU render, swizzle and commit) at the real window size and scale;
  - frames per second achieved;
  - frame count and milliseconds from the Enter key to the sending bubble on screen;
  - milliseconds from a server transcript change to the frame that shows it;
  - time to the first frame;
  - the child's memory (RSS) and the dylib's size;
  - every trip of the 5 s deadline.

**What to write down when it ends.**
- Those numbers, against 8.3 ms and 16.6 ms.
- Each View callback left unset and what visibly broke.
- Each v1 Action sent that had no v2 command.
- Each `PrAppEvent` field the mapping could not fill (IME composing, key codes, repeats).
- Build friction: C++ standard, warnings, symbol clashes in one dylib, deployment target.
- Every Prax call that wanted a `PrApp`.
- Whether glyphs, emoji and CJK drew correctly.

## 6. What the tracer will not tell us

- **Overlay and hotkey.** Core has the Carbon hotkey and a fixed panel (`apple.mm:196-240, 474-565`). v1's overlay rules need the NSWindow, which is core's: cover screen, hide on losing the keyboard, focus return, zoom and fade (`main.cpp:335-428`; `platform_mac.mm:272-481`). Either core takes those rules, or the interface gains window-control messages (show, hide, opacity, scale, cover) in a new minor version.
- **Sounds.** v1 plays through `ui_audio_prax`. Whether CoreAudio works from the windowless child is UNVERIFIED. v2's window has no sound output.
- **Terminals.** v1 runs shells in the window process (`src/terminals.cpp`). v2 holds PTYs in the server's core (`nexus-2.md:64, 80`). That needs a PTY channel and server-side terminals.
- **HDR and 120 Hz.** v1 asks for HDR (`main.cpp:2330`) and 120 Hz. v2 has BGRA8 slots, a 16 ms sleep (`macos_client_main.mm:451`), one frame in flight and no display link. The port needs RGBA16F IOSurfaces, an EDR layer in core, a tick driven by the display link, two frames in flight, and (a2).
- **A swap with the window up.** The presenter can switch owners, but the launcher runs one pair and never swaps (`macos_client_main.mm:157-319`). v1's window state (drafts, held text, scroll, selection, Mirror's `seen`) must become handover bytes. The first-frame cost of a new child (fonts, policy) is unmeasured.
- **Mobile.** There are no child processes there (`nexus-2.md:563-566`). There, option (b) is the shape: v1's `main_ios.cpp` and `main_android.cpp` with a `V2LinkPort`.
- **Also open.**
  - Clipboard, drag and drop, URL opening and notifications without a `PrApp` in the child (UNVERIFIED).
  - IME: core's text view or Prax's.
  - Accessibility: the NSView is core's.
  - The board (QuickJS; V2-PORT-PLAN, section 4).
  - Two Starlark worlds: v1's `policy/rules/client/window.star` and v2's `scripts/views`.
  - A core input check that also covers the parent, which links `nexus_app_engine` (`app/CMakeLists.txt:250-251`).
  - A plus for the port: the embedded path uses no `studio_app`, so it avoids the port plan's studio-host slice on the desktop.

## Files that matter most

- `app/engine/engine.cpp` (L6WindowHandler, L6SyncTransport, run_unified_l6_side, the manifest)
- `app/engine/macos_client_main.mm` (the `--window-dylib` flag, the frame loop)
- `tests/window/test_frames.cpp` (the headless FrameHost harness to copy)
- `src/offscreen.cpp` (the CPU render path)
- `src/link_port.h` (the interface the V2LinkPort implements)
