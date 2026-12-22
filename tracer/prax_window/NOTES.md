# The Prax window tracer: notes

Roadmap row 4.2. THROWAWAY: this folder proves that v1's Prax window can draw inside v2's application window process and
measures what that costs. The code is not the product; these notes are. The design it tests is
`docs/design/audit-2026-12-22/10-prax-window-tracer.md`.

(Written as the work went; the findings are collected at the end.)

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
