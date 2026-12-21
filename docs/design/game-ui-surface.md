# Engine -> Game Declarative UI Surface (`A11` / `A13` / `S1`–`S9`)

*Design specification for the elevated declarative UI boundary served from Nexus Engine (`app/ui_kit/` + `app/starlark/`) up to Game Layer Starlark (`scripts/*.star`), unlocking `< 100 ms` live customization of dashboards, tabs, Sprint, Fleet, and new apps without touching Core (`core/`) or dropping connections.*

---

## Why Move Beyond Flat Config Dicts or Per-Frame Imperative Callbacks

In Nexus v1, Starlark returned flat policy dicts (`tab_style`, `transcript_style`, `shortcuts`) while C++ (`src/view.cpp`) hard-coded every layout and interaction rule. That kept frame pacing at 240 Hz, but meant adding a new tab type, Sprint board view, Fleet inspector, or app (Mail, Calendar, Browser) still required editing C++ and shipping a full application swap.

Running imperative Starlark on every frame (240 Hz = 4.16 ms budget) would do the opposite harm: jitter, dropped frames, and tangled mutable widget state.

The **Engine -> Game Declarative UI Surface** gives Game modules full UI composition power while preserving Core's safety contract (`docs/design/nexus-2.md`) and 240 Hz native rendering across six architectural upgrades:

---

## Upgrade 1 — Pure Declarative Scene Functions & Fine-Grained Store Watch Subscriptions (`watches`)

Starlark **never** executes on a 240 Hz render tick. Instead, each Game surface declares:

```python
load("ui.star", "ui")

def my_surface(ctx):
    cards = store.get("sprint/cards/summary") or []
    return ui.surface(
        id = "sprint.board",
        title = "Sprint",
        watches = ["sprint/cards/", "fleet/machines/"],
        commands = [...],
        root = ui.column([...]),
    )
```

- **Event-driven re-evaluation only:** `view(ctx) -> Surface` runs strictly when:
  1. a key matching any prefix in `surface.watches` changes in `A2 Store` / `A10 Sync`,
  2. a discrete `ActionIntent` or `ui.command` commits state,
  3. the `.star` bundle is saved and hot-reloaded (`< 100 ms`), or
  4. the surface mounts or crosses a responsive `ctx.viewport` class change.
- **Zero-Starlark 240 Hz rendering:** Between evaluations, C++ (`A11` + `app/ui_kit/`) animates (`cursor_pip`, `knight_rider`, glows, transitions), handles scrolling, pointer hover/press, text caret/selection, and hit-testing with **0 Starlark steps per frame**.
- **Unwatched mutations cost 0 evals:** A write to `"bus/messages/123"` does **not** wake a surface watching `["sprint/cards/", "fleet/machines/"]`.

---

## Upgrade 2 — Rich Semantic Nexus Widget Vocabulary (`32` Composable Primitives)

All widgets map 1-for-1 to `nexus::ui_kit::WidgetKind` (`[[nodiscard]]`, exhaustive `-Wswitch-enum` / `/w44061 /w44062`) and `scripts/prelude/ui.star` builders, with zero ad-hoc raw pixel hacks required:

1. **Layout & Chrome (12):**
   - `column`, `row`, `stack`, `split` (resizable panes via keyed ratio), `grid`
   - `scroll` (virtualized `row_height` windowing for 10,000+ rows without building offscreen DOM nodes)
   - `card`, `section`, `collapsible`, `tabs`, `modal`, `toolbar`
2. **Content & Data (7):**
   - `text`, `badge` (semantic tones: `default`, `neutral`, `accent`, `good`, `warn`, `danger`)
   - `markdown` (code blocks, inline images, rich copy)
   - `code_diff` (unified / side-by-side diff view)
   - `kv_list`, `data_table` (sortable, filterable, virtualized), `empty_state`
3. **Nexus Signature Telemetry & Embedded Slots (7):**
   - `cursor_pip` (exact `R239` `CursorLook`: pulsing blue `Pulse` while running or waiting on queued prompts/self-wakes/`wakeRetry`/`nexus_own`/`nexus_ssh`/`/goal`, solid `Grey` only when stopped and waiting on nothing, steady `Red` when broken, hollow `Outline` when lost, `None` when out of credits)
   - `knight_rider` (multi-lamp sweeping progress bar synced to active agent count)
   - `meter`, `sparkline`, `log_stream` (ANSI tail with auto-follow)
   - `terminal_slot` (mounts a Core L5 held PTY directly inside any custom Game tab!)
   - `composer` (rich prompt editor + image attachment tray + queued outline)
4. **Interactive Controls with Serializable Action Intents (6):**
   - `button`, `toggle`, `segmented`, `select`, `text_input`, `search_input`
   - Zero closures cross FFI. Every interaction carries either `ui.action(command_id, args={}, confirm=None)` or `ui.set_local(state_key, value)`.

Responsive layout adapts cleanly via `ctx.viewport` helpers (`ui.viewport_class(ctx)` returning `"desktop" | "tablet" | "phone"`, `ui.is_desktop`, `ui.is_tablet`, `ui.is_phone`, `ui.responsive`).

---

## Upgrade 3 — Unified Command Registry (`ui.command`)

A single declaration in `surface.commands`:

```python
ui.command(
    id = "sprint.land_card",
    title = "Land Ready Card",
    handler = "land_card",
    shortcut = "Cmd+Return",
    palette = True,
    capability = "store_txn",
    confirm = {"title": "Land card?", "body": "Moves card to landed state."},
    trace_action = "card_landed",
)
```

wires all five surfaces from one truth:
1. Button / toolbar click bindings (`ui.action("sprint.land_card", ...)`),
2. Keyboard shortcut dispatch (`S3` keymap),
3. Command Palette fuzzy search (`palette = True`),
4. `S2` capability/policy enforcement + locked-chord protection, and
5. Automatic structured `TraceRecord` emission for audit and TLC trace checking.

---

## Upgrade 4 — Keyed Ephemeral State Reconciliation & Core `L6` Swap Handover

Hot-reloading a `.star` file or updating watched Store data must **never** wipe a person's unsent draft, scroll position, table sort, or split pane handle:

- Every stateful widget accepts a stable `key` (`"sprint.filter"`, `"sprint.table"`, `"composer.main"`).
- `UiReconciler::reconcile(next_arena, local_state)` preserves across re-evaluations:
  - `scroll_offset_y`, `split_ratio`, `draft_text` & caret/selection (`text_input`, `composer`), `sort_column` & `sort_descending`, `filter_text`, `selected_key`, `expanded` (`collapsible`), `active_tab_key` (`tabs`), `toggle_checked`, `focused_key`, and typed `local_values` from `ui.set_local(...)`.
- During live Engine swaps (`Core L6`), `UiReconciler::save_handover` / `restore_handover` serializes all keyed ephemeral UI state into an opaque, CRC-32C-verified binary blob (`NXUIH1`) carried across the swap alongside `A10 Sync` handover bytes.

---

## Upgrade 5 — Packed Binary `UiNodeArena` Across Rust <-> C++ FFI (`NXUI`)

Serializing a 1,000-node UI tree to JSON in Rust and re-parsing JSON in C++ adds unnecessary allocation and latency. Instead:

- `app/starlark/rust/src/ui_arena.rs` validates Starlark `Surface` values directly on the Rust heap and encodes a single contiguous little-endian **`NXUI` binary arena**:
  - `BinaryUiHeader` (magic `0x4955584E`, version `1`, root index, table counts)
  - Packed fixed-stride `BinaryUiNode` array (`WidgetKind`, `Tone`, bitflags, stable key hash, interned string indices for key/label/value, primary action index, parent/child span, prop span, compact floats `metric_a`/`metric_b`)
  - `ChildIndexPool` (`uint32_t[]`)
  - Typed `PropTable` (`Null | Bool | I64 | F64 | Str | Json`)
  - `WatchTable`, `CommandTable`, `ActionTable`
  - Deduplicated `StringTable` (contiguous UTF-8 buffer + `(offset, len)` span index)
- Rust streams the finished slice straight across `ffi.h` (`nexus_a13_bundle_eval_ui`) via a single sink callback into C++'s pre-reserved scratch buffer.
- `UiNodeArena::decode_from(...)` populates pre-reserved `std::vector`s cleanly, achieving **< 5 ms** end-to-end 1,000-node Starlark evaluation + arena decode + reconciliation and **0 steady-state C++ heap allocations** across repeated re-evaluations.
- Security invariant: `SecretRef` values (`A3` Vault opaque handles) are **unconditionally rejected** anywhere in UI trees, props, or action payloads so secrets never leak to screen text.

---

## Upgrade 6 — Per-Panel Fault Isolation, Locked Chrome Enforcement & `UiTestHarness`

1. **Locked Safety Rules (`LockedUiPolicy`):**
   - `validate_surface_policy` enforces non-overridable safety bounds across every panel:
     - **Locked chords:** a Game module cannot capture or rebind `rescue_chord` / `client_lock` chords.
     - **Locked tokens:** a Game module cannot override locked theme/indicator tokens (e.g., `cursor.down_red`, `rescue.*`, `overlay.min_contrast`) or pass out-of-range dimensions/invalid colors.
     - **Locked commands & internal watches:** a Game module cannot declare reserved internal commands (`core.*`, `rescue.*`) or watch forbidden store prefixes (`__internal/`, `system/`).
2. **Per-Panel Last-Good Fallback + `DiagnosticBanner`:**
   - Each mounted panel keeps its own `PanelRuntime` holding `last_good` `UiNodeArena`.
   - If a `.star` edit introduces a syntax error, failed `test_*`, runtime panic/error, step/heap/deadline cap overrun, or locked-policy violation, that panel keeps its **last-good `UiNodeArena` live**, preserves all keyed drafts/scrolls, and surfaces a structured `DiagnosticBanner` (`module:line:col`, error message, `ui.action("ai.fix_script_error", args=...)`) — **never** crashing sibling tabs or locked Core chrome.
3. **Headless `UiTestHarness`:**
   - Mounts any `.star` surface headlessly against an in-memory `CapabilityHost`, queries nodes by `key`/`kind`/`text`, dispatches `ActionIntent`s and `ui.command`s, mutates store keys to test `watches`, drives fault-injection reloads, checks locked policy refusals, verifies R239 cursor states, and emits TLC trace records (`GameUiSurfaceTrace.tla`) in `< 5 ms`.
