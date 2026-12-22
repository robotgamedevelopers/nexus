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
