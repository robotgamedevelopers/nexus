# Nexus Client UI Catalogue

> *"sounds, UI, behavior on the client. All starlark, driving a generic UI thing exported from C++, where each type of thing is identified, made configurable, unified."*
> *"distill all the UI we've made so far, make it so it's a little C++ UI library called from starlark, and make it cute and configurable."*
> — Glenn Fiedler, 2026-12-05

**Baseline:** `origin/main`, commit `a959ed95e8b7131eebaca5ba2f36063d4bd19898` (`v1.0.62` + `#1051` terminal undo close + `#1225` one selection dialog, no toolkit dialogs; Prax toolkit pinned at `77764d7c`).
**Scope:** Document-only catalogue of the live vanilla client today. Nothing here changes code; Part 4 is a **proposal for Glenn to settle before anyone builds**.

---

## 1. Inventory: Everything the Client Shows, Plays, or Does

### 1.1 Visual types

#### A. Window chrome & navigation

| Type | Declared today | Concrete instances | Notes |
|---|---|---|---|
| **Desktop window / overlay** | C++ `src/main.cpp:300-302`, `src/main.cpp:2276-2310`; config `policy/rules/config.json:119-123` | macOS/Linux/Windows overlay (`overlay_hotkey`, `overlay_opacity`) and `--windowed` normal window | Borderless transparent/blurred panel on macOS; backdrop flags read at launch |
| **Top tab strip & pills** | C++ `src/view.cpp:175`, `src/view.cpp:1905`; `src/window_app.h:103`; config `policy/rules/config.json:279-295` | Dashboard, AI, Terminal, Extension tab groups; active tab pill (`height` 52, `tab_height` 42) | Group order and titles come from `window.star` (`tab_titles`, `tab_groups`) |
| **Notch lanes (macOS)** | C++ `src/view.cpp:2246`; config `policy/rules/config.json:698` (`notch_aware`), `policy/rules/config.json:508-509` (`notch_margin`, `notch_min_lane_width`) | macOS camera-housing split header | Tabs scroll horizontally in left lane; clock in right lane |
| **Header clock** | Starlark `policy/rules/client/window.star:999`; C++ `src/view.cpp:2246`; config `policy/rules/config.json:730-758` | Desktop strip-right local date/time | Hidden on iOS/iPadOS/Android |
| **Phone tab list & back bar** | C++ `src/view.cpp:1012` (`phoneMenu`); `src/style.h:18-24` | Compact phone navigation list and top back bar | Touch-first; sized from `kBodySize`/`kLinePitch` |
| **Dashboard & terminal containers** | C++ `src/board.h`, `src/terminals.h`, `src/terminal_undo.h:22-32`, `src/remote_terminals.cpp:237` | Sprint dashboard web view; local/remote terminal panes (closed local shells kept for `Command-Shift-T` undo) | Fill area below header divider |

#### B. Conversation & transcript

| Type | Declared today | Concrete instances | Notes |
|---|---|---|---|
| **Conversation panel** | C++ `src/view.cpp:583-590`; `src/window_app.h:223`; config `policy/rules/config.json:296-423` | Rounded container behind an AI tab's transcript (`panel_fill`, `output_border`, `radius`) | Top corners currently flatten on overflow |
| **AI reply block** | C++ `src/view.cpp:4159`, `src/chat_markdown.cpp:13-28`, `src/chat_markdown.cpp:172` | Streaming & settled AI prose; Markdown headings, lists, blockquotes, code blocks, tables, `==chip==` highlighted cells, inline 1-symbol LaTeX math (`latexSymbols`), images | Width `reply_width` (66.67%); table-cell local images render as text |
| **Person bubble** | C++ `src/view.cpp:4159`; config `policy/rules/config.json:296-423` (`fill`, `person_ink`, `person_headings`, `person_bubble_max_percent`) | Right-aligned sent messages with line-width balancing and headings-as-prompt | Images stand above text bubble |
| **Notice bubble (+ Details)** | C++ `src/view.cpp:4829`, `src/notice_look.h`; config `policy/rules/config.json:92-99` (`driver_messages`) | Server/driver answers, errors with expandable Details button, session-limit notices | Filtered by `hidden_notice_fragments` and `hide_mode` |
| **Switch bubble** | C++ `src/view.cpp:590`; config `policy/rules/config.json:537-556` (`switch_fill`, `switch_outline`, `switch_ink`) | `"Switched to <email>"` account switch banner | Consecutive switches collapse to latest; always visible in hide mode |
| **Compaction / gather status bubble** | C++ `src/view.cpp:5661`; config `policy/rules/config.json:305-311` (`compaction.running`, `.done`, `.merging`, `.closed_all`) | `"Compacting…"`, `"Compacted"`, `"Merging"`, `"Closed all"` | Light-blue pill-shaped status bubble; always visible in hide mode |
| **Out-of-credits bubble** | C++ `src/credits_bubble.h`, `src/view.cpp:583`; config `policy/rules/config.json:537-556` (`credits_fill`, `credits_outline`, `credits_ink`) | Dark-red 3-line status card (`Out of credits`, email, `Resets at …`) | State-driven (not a transcript entry); hides while trying again |
| **Bus message bubble** | C++ `src/view.cpp:4133`, `src/bus_line.h`; config `policy/rules/config.json:296-423` (`bus_ink`) | `"message from <sender>"` + full body in light blue | Hidden in hide mode (AI prose in peer turns stays visible under `peer_talk: "show"`) |
| **Tool work group** | C++ `src/view.cpp:5322`; config `policy/rules/config.json:296-423` (`work_lines`, `tool_inks`, `tool_previews`, `tool_prompts`, `tool_chevron`) | Compact group of latest `work_lines` (3) tool invocations | Hidden in hide mode (`kinds: ["tool", "bus"]`) |
| **Data cards (`/usage`, `/info`, `/agents`, cost)** | C++ `src/view.cpp:80`, `src/view.cpp:4829`; server Starlark `policy/rules/server/conversation.star:56` (`_usage_lines`) | LOCKED `/usage` card (`Usage x% used`; Claude `Weekly`/`Fable`), `/info` two-column card, `/agents` Markdown table + highlighted total chip, harness cost card | `/usage` draws nothing when unknown |
| **Goal overlay** | C++ `src/view.cpp:6953`; config `policy/rules/config.json:296-423` (`goal_*`) | Top-right floating goal box over transcript | Outlined in caret orange |
| **Lone status lines** | C++ `src/view.cpp:6485` | Connecting pulse text, dashboard load failure line | Centred in tab body |

#### C. Prompt entry & foot

| Type | Declared today | Concrete instances | Notes |
|---|---|---|---|
| **Prompt text area** | C++ `src/view.cpp:1885`, `src/prompt_quotes.h:24-50`; `src/window_app.h:113`; config `policy/rules/config.json:124-143` | Bottom-pinned multiline composer with pulsing orange caret, selection highlight, inline rendered `> ` quotes | Grows upward to `prompt_max_lines` (8); caret/selection suppressed under open menus/popups (`src/view.cpp:7174`) |
| **Held (queued) bubble** | C++ `src/view.cpp:926`, `src/pending_dash.h:25-61`, `src/model.h:77` (`kHeldJoin`) | Orange perimeter-snapped marching dashed outline (64 steps) + breathing text; messages joined by `\n\n` | Per-session; persisted on disk |
| **Sending & sent-unread bubbles** | C++ `src/view.cpp:926`, `src/frame_host.cpp:1212` | Sent-look bubbles (no outline, no motion) stacked above held bubble | Optimistic on press; failed send rolls back blip |
| **Attachment tray & chips** | C++ `src/view.cpp:1774`, `src/attachments.h` | Loading/ready/failed file & image chips above prompt | Async read off frame thread; up to 32 MiB/file |
| **Phone voice control & touch key row** | C++ `src/view.cpp:1864`, `src/voice_window.h:20`, `src/touch_keys.h:18-25` | Phone mic button + dictation trouble line; iOS soft-keyboard command row | Mobile-only |

#### D. Knight Rider bar & state cursor

| Type | Declared today | Concrete instances | Notes |
|---|---|---|---|
| **Knight Rider scanner bar** | C++ `src/scanner_glow.h:247-273` (`scannerFit`), `src/view.cpp:5930`; config `policy/rules/config.json:479` (`scanner_share_percent`: `66.666667`), `transcript_style.scanner_*` | Row of glowing blue pips (1 per active agent), Gaussian sweep + exponential afterglow + nudge flash/dark | Capped at 2/3rds width matching AI text; person bubbles move above past 50% |
| **Scanner overflow `+N` pill** | C++ `src/view.cpp:5932`, `src/scanner_glow.h:252-273` | Little grey `+N` pill at the right end of the bar whenever agents exceed 2/3rds width | Drawn inside the 2/3rds budget |
| **Single-cell state cursor** | C++ `src/cursor.h`, `src/view.cpp:756` (`cursorFill`) | Idle (solid prompt grey), Down (steady red), Lost (hollow grey outline), Credits check (immediate blue working strip) | Pinned beside person bubbles at panel foot |

#### E. Overlays, cards, modals, menus & bars

| Type | Declared today | Concrete instances | Notes |
|---|---|---|---|
| **Generic rounded modal (`modalCard`)** | Starlark `policy/rules/client/window.star:339` (`_modals`); C++ `src/window_app.h:59` (`ModalSpec`), `src/view.cpp:8238` (`modalCard`), `src/view.cpp:7432` (`secretDialog`), `src/view.cpp:8438` (`serverDialog`) | `archive_session` (`"Archive {session}?"`), `clear_session` (`"Clear {session}?"`), `logout`, vault read/entry/secret ask (`vault`, `vault_entry`, `secret`), `server` | `#1225` retired `dialogCard`/`prKitDialog` completely (guarded by `tests/window/dialog_guard_scan.cmake`); all modals now draw via `modalCard` with `dialog_margin: 24` |
| **Selection dialog (`accountSelector` / `selectionCard`)** | Starlark `policy/rules/client/window.star:1191`; C++ `src/view.cpp:1587` (`accountSelector`), `src/view.cpp:8190` (`selectionCard`), `src/view.cpp:8001` (`accountDialog`), `src/view.cpp:1238` (`limitOffer`); config `policy/rules/config.json:102-118` (`message_card`, `visible_rows`: 10) | `/account` card, signed-out card, Model picker, Effort picker, Load Session (`Command-L`/`/load`), signed-in accounts list, vault names list, usage-limit offer | Scrolling, wrapping (`ui_flags.selector_wrap`), dark card + blue lit row; zero toolkit dialogs |
| **Help sheet (`helpSheet`)** | Starlark `policy/rules/client/window.star:479`, `policy/rules/client/window.star:751`; C++ `src/help_sheet.h:29-41`, `src/view.cpp:9574` | `/help` multi-column key/command overlay over dimmed window | Opened by `/help` only (no hotkey); no close box |
| **Lock & disconnected cards** | C++ `src/view.cpp:7655` (`lockScreen`), `src/window_lock.cpp:14-41`, `src/view.cpp:9182` (`disconnectedCard`) | Idle/biometric lock screen; server-disconnected card | Non-modal cards holding their tab |
| **Drop menus (`sessionDropMenu`, `accountDropMenu`)** | C++ `src/view.cpp:7850`, `src/view.cpp:7949`, `src/session_menu.h:63`, `src/account_menu.h:38`, `src/joined_shape.h:29`; config `policy/rules/config.json:3-19` | Desktop AI session dropdown; touch account/model/effort dropdown | Joined-shape contour under active tab |
| **Find bar** | C++ `src/view.cpp:4263`, `src/transcript_find.h:29-44`; config `policy/rules/config.json:27-28` | `Command-F` incremental search bar + match counter | AI tabs only |

---

### 1.2 Sound types

Nexus synthesizes every UI sound procedurally in C++—no audio asset files are shipped.

- **Synthesis engine:** `src/ui_audio_cue.h:25-67` (`Chirp`, `CueWords`, `kChirpMostNotes = 4`, `renderCue`), `src/ui_audio.cpp`, `src/ui_audio_pcm.cpp`, and platform outputs (`src/ui_audio_aaudio.cpp`, `src/ui_audio_linux.cpp`, `src/ui_audio_prax.cpp`).
- **Cue grammar:** Each cue is either a single `Chirp` (`from_hz`, `to_hz`, `duration_ms`, `gain`, optional `attack_ms`, `decay_ms`, `notes`, `synth`, `noise`), a compound `parts` array (e.g. `session_close`), or a string alias referencing another slot (e.g. `"tab": "select"`). Validated in `src/window_app.cpp:758-769`.
- **Mute / scope manager:** `src/ui_sounds.h:23-30`, `src/sound_choices.h` (persisted per-server/session in `quiet.txt` and `session-quiet.txt`, toggled by `/quiet` and `/loud`).

| Slot | Declared today | Default in `origin/main` | Played on |
|---|---|---|---|
| `sounds.startup` | `policy/rules/config.json:145-278` | 185→555 Hz, 850 ms, synth, gain 0.11 | App launch |
| `sounds.ready` | `policy/rules/config.json:145-278` | 285→1140 Hz, 320 ms, gain 0.12 | Server connected / ready |
| `sounds.open` | `policy/rules/config.json:145-278` | 310→820 Hz, 145 ms, gain 0.11 | Overlay shown |
| `sounds.close` | `policy/rules/config.json:145-278` | 680→245 Hz, 165 ms, gain 0.09 | Overlay hidden |
| `sounds.select` | `policy/rules/config.json:145-278` | 710→510 Hz, 42 ms, gain 0.07 | Generic selection ("bloop"): archive/clear modal accept, tab switch (`tab` alias) |
| `sounds.tab` | `policy/rules/config.json:145-278` | Alias `"select"` | Switching active tab (key, click, Command-number) |
| `sounds.step` | `policy/rules/config.json:145-278` | 1660→1440 Hz, 24 ms, gain 0.012 | Highlight moves in session menu or selection dialog (silent if selection unchanged) |
| `sounds.session_menu_open` | `policy/rules/config.json:145-278` | 1660→1440 Hz, 24 ms, gain 0.012 | Session menu opens |
| `sounds.dialog` | `policy/rules/config.json:145-278` | 465→620 Hz, 70 ms, gain 0.07 | Selection dialog opens |
| `sounds.modal_open` | `policy/rules/config.json:145-278` | 590 Hz, 50 ms, synth, gain 0.0207 | Rounded modal opens (`open_cue: True`) |
| `sounds.confirm` | `policy/rules/config.json:145-278` | 580→920 Hz, 80 ms, gain 0.09 | Picker/session-menu/modal accept (unless overridden by `accept_cue`) |
| `sounds.cancel` | `policy/rules/config.json:145-278` | 285 Hz, 30 ms, gain 0.05 | Modal/picker/help-sheet Escape |
| `sounds.session_new` | `policy/rules/config.json:145-278` | 500→650 Hz, 60 ms, gain 0.08 | Command-N / `/new` |
| `sounds.session_close` | `policy/rules/config.json:145-278` | 2-part compound (590 Hz 50 ms + 300→270 Hz 60 ms) | Closing terminal tab or clean/immediate `/close` |
| `sounds.hold` | `policy/rules/config.json:145-278` | `{"gain": 0}` (silent) | Enter holding a draft into the held bubble |
| `sounds.send` | `policy/rules/config.json:145-278` | 520→690 Hz, 65 ms, gain 0.045 | Releasing held bubble or normal send |
| `sounds.nudge` | `policy/rules/config.json:145-278` | 660→990 Hz, 220 ms, 2 notes, gain 0.053 | Real or cosmetic nudge / full send / force full send |
| `sounds.discard` | `policy/rules/config.json:145-278` | 750→250 Hz, 24 ms, gain 0.045 | Command-Delete clearing draft/held/attachments |
| `sounds.chick` | `policy/rules/config.json:145-278` | Noise burst, 8 ms, gain 0.09 | Available building-block cue |
| `sounds.copy` *(C++ only)* | `src/window_app.h:158` (`copyChirp`) | 1600→480 Hz, 32 ms, gain 0.04 | Copying prompt/transcript selection; **missing from `config.json`** |
| *Silent / implicit events* | Various (`src/view.cpp`) | Silent (`menu_close` unset) | Menu Escape, double-click/paste quote, `/stop`, `/help` open, prompt history step, no-op arrow press |

---

### 1.3 Behaviour types

| Behaviour | Declared today | Where executed | Notes |
|---|---|---|---|
| **Key routing & shortcut tables** | Starlark `policy/rules/client/window.star:635`, `policy/rules/client/window.star:999`; config `ui_keys`, `find_keys`, `model_effort_keys`, `tab_navigation` | C++ `src/frame_host.cpp:2875` (`FrameHost::event`), `src/view.cpp:10550` (`routeSessionMenu`) | Priority: lock screen → modal/picker → session menu → find bar → prompt/window shortcuts |
| **Prompting, holding, sending & nudging** | Starlark `policy/rules/client/window.star:1349` (`prompt_key`), `_slash_command` (`window.star:245-268`) | C++ `src/policy/host.h:53`, `src/policy/application.h:11-19` (`Delivery`, `MessagePlan`), `src/view.cpp:1465` | Slash commands run identically on Enter / Cmd-Enter / Cmd-Shift-Enter; Cmd-Enter wakes busy AI with queued/in-flight work |
| **Terminal undo close (`#1051`)** | Starlark `policy/rules/client/window.star:845` (`reopen_terminal`), `window.star:1345-1347` (`terminal_undo_close_seconds`: 600, `terminal_undo_close_kept`: 16); Rust `policy/native/src/ui_layer.rs:32` | C++ `src/terminal_undo.h:22-32`, `src/view.cpp:2623` | `Command-W` on a local terminal keeps its shell alive off-tab; `Command-Shift-T` reopens it; remote/server terminals close at once |
| **Focus & caret suppression** | C++ `src/view.cpp:7174` | C++ `src/view.cpp` | Suppresses prompt caret & selection whenever a tab menu, phone menu, or modal is open; restores on close |
| **Prompt history** | C++ `src/prompt_history.h:50-105`, `src/view.cpp:7413`; config `ui_flags.prompt_history*` | C++ `src/view.cpp` | Empty-prompt Up/Down recalls sent prompts + submitted slash commands per session, no wrap |
| **Paste, quote, link-plain & drop** | C++ `src/view.cpp:8669`, `src/view.cpp:9758`, `src/prompt_quotes.h:24-50`; config `ui_flags.paste_as_quote`, `ui_flags.paste_link_plain` | C++ `src/view.cpp`, `src/chat_selection.cpp:39-85` | Single link alone pastes plain; other text quotes as `> `; >= 4 KiB becomes `pasted.txt`; large images scaled by drivers |
| **Scrolling, glide & finger fling** | C++ `src/scroll_glide.h:52-60`, `src/finger_scroll.h:31-37`; config `policy/rules/config.json:718-729` (`ui_scroll`) | C++ `src/scroll_glide.cpp`, `src/finger_scroll.cpp` | Auto-follow at bottom; smooth wheel glide; touch fling |
| **Animations & timers** | C++ `src/scanner_glow.h`, `src/pending_dash.h:25-61`, `src/toggle_motion.h:28-50`; config `transcript_style.*`, `server_limits.child_stall_ms` | C++ `src/view.cpp`, `src/frame_host.cpp` | Per-session scanner clock, 64-step perimeter-snapped dash march, glyph birth, person flash, overlay show/hide, stall timeout |
| **Session & menu gesture lifecycle** | C++ `src/session_menu.h:63-69`, `src/frame_host.cpp:2485` (`switchSession`); Starlark `_SESSION_MENU_PASSES` (`window.star:877`) | C++ `src/frame_host.cpp`, `src/view.cpp:8700` (`closeShownSession`) | First-frame session switches; menu follows Cmd-Left/Right/1..0 while Cmd held; tab wrap on |
| **Live policy reload & validation** | Rust `policy/native/src/lib.rs:21-27`, `policy/native/src/ui_layer.rs:14-21`; C++ `src/window_app.cpp:749-756` (`readSurface`), `src/server/ui_call.cpp:45` | Background 250 ms poll + off-thread compile | Named-setting refusals; nothing drawn on screen on refusal; atomic next-frame swap |
| **Notifications, lock & overlay toggle** | C++ `src/desktop_notify.cpp:28`, `src/window_lock.cpp:14-41`, `src/overlay_toggle.h:25-36` | C++ platform backends | Notifications reset on new server run; lock timer; hotkey toggle |

---

## 2. Duplicates & Unified Forms

`#1225` (`a959ed95`) already completed a major consolidation by retiring `dialogCard` and `prKitDialog` and routing `secretDialog`, `accountDialog`, `serverDialog`, and `limitOffer` through `modalCard` and `selectionCard`/`accountSelector`. Across `src/view.cpp` (11,233 lines), six clusters still remain to unify into a single Starlark-driven C++ UI library.

### Duplicate Group A — Remaining Cards & Modals → Unified `CardModal`
- **Already consolidated in `#1225`:** `modalCard` (`src/view.cpp:8238`) now draws `archive_session`, `clear_session`, `logout`, `secretDialog` (`src/view.cpp:7432`), and `serverDialog` (`src/view.cpp:8438`), with `dialogCard`/`prKitDialog` eliminated (`tests/window/dialog_guard_scan.cmake`).
- **Still duplicated today:** `lockScreen` (`src/view.cpp:7655`) and `disconnectedCard` (`src/view.cpp:9182`) still hand-build bespoke centred cards, and `secretDialog`/`serverDialog` still wire their field/reveal state imperatively in C++ rather than purely via Starlark descriptors.
- **Unified form (`CardModal`):** One Starlark-declared centred rounded card supporting both dismissible modals (`modal`) and tab-blocking cards (`blocking`), with declarative slots (`lines`, `field`, `reveal_hold`, `list`) and audio hooks (`open_cue`, `accept_cue`, `cancel_cue`).
- **What disappears:** Bespoke card geometry in `lockScreen` and `disconnectedCard`, plus per-dialog C++ orchestration in `secretDialog` and `serverDialog`.

### Duplicate Group B — Selection Lists & Menus → Unified `ChoiceList`
- **Duplicates today:**
  1. `accountSelector` (`src/view.cpp:1587`) / `selectionCard` (`src/view.cpp:8190`) — `/account`, signed-out card, model/effort pickers, Load Session, signed-in accounts (`accountDialog`), vault names, and `limitOffer`.
  2. `sessionDropMenu` (`src/view.cpp:7850`), `accountDropMenu` (`src/view.cpp:7949`), and `phoneMenu` (`src/view.cpp:1012`).
- **Unified form (`ChoiceList`):** One list engine owning highlight index, wrap (`selector_wrap` / `session_menu_wrap_sessions`), scroll window (`visible_rows`), key routing (`Up`/`Down`/`Enter`/`Escape` + repeat + optional pass-through keys), and cues (`step`, `confirm`, `cancel`), rendered in one of three containers: `CardModal` (centred), `JoinedDrop` (anchored under active tab via `src/joined_shape.h:29`), or `FullPage` (phone list).
- **What disappears:** Separate keyboard, scroll, wrapping, and highlight code across drop menus, phone list, and modal selectors.

### Duplicate Group C — Transcript & Status Bubbles → Unified `Bubble`
- **Duplicates today:** `personBubble`, `noticeBubble`, `switchBubble` (`src/view.cpp:590`), `compactionBubble` (`src/view.cpp:5661`), `outOfCredits` (`src/view.cpp:583`), `busMessage` (`src/view.cpp:4133`), `usageCard` (`src/view.cpp:80`), `infoCard` (`src/view.cpp:4829`), and `goalOverlay` (`src/view.cpp:6953`) each hand-build rounded boxes with slightly different padding, outline, and text-role wiring.
- **Unified form (`Bubble`):** One rounded box primitive parameterized by alignment (`start` / `end` / `float`), max-width share, optional balance, fill, optional solid or marching-dashed outline (`pendingDashPattern`), optional header/badge/details slots, and body content (Markdown, table, plain lines, or images).
- **What disappears:** Per-feature bubble builders in `src/view.cpp`; new status bubbles become 5-line Starlark declarations.

### Duplicate Group D — Pills, Chips & Badges → Unified `Pill`
- **Duplicates today:** Selected tab pill (`src/view.cpp:1905`), scanner `+N` overflow pill (`src/view.cpp:5932`), help-sheet key pills (`src/view.cpp:9574`), Markdown `==chip==` highlighted table cells (`src/view.cpp:4159`), attachment tray chips (`src/view.cpp:1774`), and touch key-row pills (`src/touch_keys.h:18`).
- **Unified form (`Pill`):** One compact rounded capsule (`label`/`icon`, `fill`, `ink`, optional `outline`, `radius`, `padding_x/y`, optional `pulse` or `press` state).
- **What disappears:** Six separate rounded-pill paint paths with inconsistent radii and padding.

### Duplicate Group E — Rounded Surfaces & Focus Rings → Unified `RoundedSurface` / `JoinedSurface`
- **Duplicates today:** `joined_shape.h:29` (tab + menu), `modalCard` face, `promptBox`, `transcriptPanel` (whose top corners still flatten on overflow), plus square toolkit hover fills, focus rings, and text highlights.
- **Unified form (`RoundedSurface` / `JoinedSurface`):** One C++ shape painter enforcing rounded corners everywhere (no square edges, R020), including hover/press fills, focus rings, and overflow-clipped panels.
- **What disappears:** Square toolkit fallback fills and per-widget corner clamping.

### Duplicate Group F — Duplicate Defaults & Stray C++ Constants → Single Policy Token Table
- **Duplicates today:** C++ fallbacks in `src/window_app.h:103-310`, `src/style.h:18-100`, `src/scroll_glide.h:52-60`, `src/help_sheet.h:49-67`, and `src/scanner_glow.h` duplicate (and sometimes drift from) `policy/rules/config.json` and `window.star`; `sounds.copy` (`src/window_app.h:158`) has no `config.json` entry at all.
- **Unified form:** One schema-checked token table generated from `policy/rules/config.json` (extending the existing `nexus_ui_defaults.inc` pattern to `tab_style`, `prompt_style`, `message_card`, `transcript_style`, `sounds`, `help`, and `account_menu`).
- **What disappears:** Stale C++ fallback literals and undocumented C++-only cues.

---

## 3. Knobs per Type: Configurable vs Hard-Coded vs Engine-Owned Invariant

| Unified Type | Configurable today (`config.json` / Starlark) | Hard-coded in C++ today (should become a knob) | Engine-owned invariant (stays in C++) |
|---|---|---|---|
| **Chrome, `TabStrip` & Terminals** | `tab_style.*` (`height` 52, `tab_height` 42, `fill`, `ink`, `selected_*`, `reserve_width`), `ui_style.strip_border_height` (1), `tab_divider_height` (2), `notch_*`, `clock.*`, `overlay_opacity` (0.95), `overlay_hotkey`, `tab_labels`, `tab_groups`, `terminal_undo_close_kept` (16, Starlark `window.star:1347`), `terminal_undo_close_seconds` (600, `window.star:1345`) | `tab_style.gap` (8) & `leading` (22.4) not in `config.json` (`src/window_app.h:103`); terminal divider subtract `2` (`src/view.cpp:1905`); phone list pitch `kLinePitch` (`src/style.h:18-24`); `--windowed` default `1000×780` (`src/main.cpp:2276`) → promote to `tab_style.gap`, `tab_style.leading`, `ui_style.phone_row_height` | No attention dots on tabs; active tab pill never shifts neighbour widths when `reserve_width` is true; header never overlaps safe-area notch; overlay hides on blur; server/remote terminals close immediately (never held in local undo stack) |
| **`Bubble` & Transcript** | `transcript_style.*` (`fill`, `ink`, `person_ink`, `notice_ink`, `bus_ink`, `panel_fill`, `radius`, `reply_width` 66.67, `person_headings`, `hide_mode.*`, `compaction.*`, `tool_*`, `goal_*`, `hidden_notice_fragments`), `ui_style.bubble_padding_*`, `person_bubble_max_percent` (50), `entry_gap` (44.8), `table_corner_radius` (8) | 6 KiB AI entry chunk split (`src/view.cpp:4159`); orphan-word break threshold (0.5 line, 1 px spare); 3-space `/usage` label gap; `kSessionLabelChars` (48); `credits_outline_width` shared across 3 bubble kinds → promote `transcript_style.label_max_chars`, per-kind outline widths | Virtualized layout (visible + 1 screen); safe Markdown URL schemes & escaped raw HTML; whitespace-only AI replies dropped; `/usage` LOCKED format (R240); Out-of-credits state-driven (never stacks) |
| **`PromptField` & Queued Bubble** | `prompt_style.*` (`fill`, `width` 98, `radius`, `padding_*`, `caret_*`), `transcript_style.pending_outline_width` (3), `pending_dash_seconds` (2), `pending_text_pulse` (0.10), `ui_style.pending_dash_length` (3), `pending_dash_gap` (2), `hold_on_enter` (true), `ui_flags.paste_as_quote` (true), `paste_link_plain` (true), `prompt_history*` | `kHeldJoin` (`"\n\n"`, `src/model.h:77`); 4096 B paste-to-attachment threshold & `pasted.txt` name (`src/view.cpp:8669`); 32 KiB prompt cap (`src/view.h`); 64 dash-march steps (`src/pending_dash.h:60`) → promote `prompt_style.paste_attachment_bytes`, `prompt_style.held_join` | Instant same-frame key response; non-blocking clipboard/attachment I/O; drafts & held bubbles never lost on quit/crash/disconnect; perimeter-snapped dash cycle (`pendingDashPattern`) so seam never pinches; caret/selection suppressed under open menus/modals |
| **`ScannerBar` + `+N` `Pill`** | `ui_style.scanner_share_percent` (`66.666667`), `scanner_dim_gain` (0.09), `scanner_spread` (0.55), `cursor_gap` (14), `cursor_busy_bright_*`, `cursor_down_*`, `transcript_style.scanner_*` (`seconds`, `decay_seconds`, `nudge_seconds`, `nudge_dark_seconds`, `pulse_floor`), `server_limits.child_stall_ms` (900000) | Glow room factor `1.5` (`src/view.cpp:5930`); `+N` pill fill/ink/padding (`src/view.cpp:5932`); breath quantization 32 levels (`src/view.cpp:756`) → promote `ui_style.scanner_glow_margin_factor`, `ui_style.scanner_overflow_fill/ink` | Pips come and go whole with zero judder; per-session wall-clock sweep never resets on tab/session switch; `+N` pill stays inside `scanner_share_percent`; person bubbles move above past `100 - person_bubble_max_percent`; idle = prompt grey, broken = red, trying from out-of-credits = blue |
| **`CardModal` & `ChoiceList`** | `modals.*`, `message_card.*` (`fill`, `ink`, `email_ink`, `radius`, `text_size`, `visible_rows` 10, `selector_width_em` 16, `side_extension` 20, `selected_*`), `ui_style.dialog_margin` (`24`, `policy/rules/config.json:491`), `account_menu.*`, `ui_flags.selector_wrap` (true), `session_menu_*`, `ui_text.load_title` / `load_empty` | `min(row_height, 44)` floor in drop menus (`src/view.cpp:7850`); card height cap formula (`window - 2*strip`, `src/view.cpp:1587`); 10 px tap slop (`src/frame_host.cpp:2875`) → promote `account_menu.min_row_height`, `message_card.max_height_fraction` | Modal traps all input until dismissed; Escape always dismisses modals with `sounds.cancel`; no toolkit dialogs (`tests/window/dialog_guard_scan.cmake`, R229); list scrolls to keep lit row visible; Load waits for `archived_end` before wrapping |
| **`HelpSheet`** | `help.*` (Starlark defaults in `policy/rules/client/window.star:479`, `window.star:751`: `layout.*`, `colors.*`, `groups`, `unlisted`, `dim`, `banner`) | 1 px section rule, 0.8× version size, 1.2× key-wrap ratio, 0.55 key-column cap, 4 shrink tries × 0.995 (`src/view.cpp:9574`, `src/help_sheet.h:29-41`) → promote `help.layout.max_key_column_fraction`, `help.layout.rule_width` | Generated live from active bindings; no hotkey opens it (`/help` only); Escape closes with `sounds.cancel`; platform-native key labels (Mac symbols vs PC words) |
| **`AudioCue`** | 19 `sounds.*` slots in `policy/rules/config.json:145-278` (each supports `from_hz`, `to_hz`, `duration_ms`, `gain`, `attack_ms`, `decay_ms`, `notes`, `synth`, `noise`, `parts`, or slot alias) | `sounds.copy` (`src/window_app.h:158`, 1600→480 Hz 32 ms) missing from `config.json`; `kChirpMostNotes = 4` (`src/ui_audio_cue.h:34`) → add `sounds.copy` and `sounds.menu_close` (default silent) to `config.json` | Frequency/duration/gain bounds (`40..8000 Hz`, `5..1500 ms`, `0..1` gain); one sound per physical press, never on key repeat; gain 0 opens no audio device |
| **Motion, Scroll & Behaviour** | `ui_scroll.*` (`policy/rules/config.json:718-729`), `transcript_style.glyph_*`, `person_flash_seconds`, `idle_animations`, `battery_animation_idle_seconds`, `window_keys`, `ui_keys.*`, `tab_navigation_wrap` (true), `session_menu_passes` | `kFlingMinSpeed = 50` (`src/finger_scroll.h:35`), `kSlopPixels = 10` (`src/finger_scroll.h:31`), `ToggleTiming` constants (`src/toggle_motion.h:28`), 250 ms policy poll (`policy/native/src/lib.rs:441`) → promote `ui_scroll.fling_min_speed`, `ui_style.toggle_seconds` | Reduce Motion & battery-idle animation stop; 250 ms off-thread policy compile + atomic swap; named-setting refusal with zero on-screen noise; locked keys enforced by Rust layer (`policy/native/src/ui_layer.rs:21-33`) |

---

## 4. Proposed Bottom-Up Layer Order & Tracer Bullet

> **Proposal for Glenn to settle before anyone builds.** Nothing below is scheduled or started; it is the proposed architecture for turning the catalogue above into a small, cute, configurable C++ UI library driven from Starlark.

### 4.1 Bottom-up layer stack

```
Layer 5: Vanilla Nexus Screens & Personal Layers  (window.star, config.json, ui-layer.json via nexus_ui)
Layer 4: Starlark Declarative UI & Behaviour Bridge  (tree/descriptor export, validated live reload, event dispatch)
Layer 3: Audio & Motion Engine  (Chirp/Cue synth, UiSounds, ScannerSweep, PendingDash, ToggleMotion, ScrollGlide)
Layer 2: Stateful Interactive Primitives  (PromptField, ChoiceList, CardModal, TabStrip, ScrollViewport)
Layer 1: Stateless Display Primitives  (Pill, Bubble, ScannerBar, MarkdownBlock, TableBlock)
Layer 0: Tokens, Geometry & Paint Primitives  (OKLCH/sRGB palette, k scale, RoundedSurface, JoinedSurface, TextRole)
```

| Layer | Generic C++ export | Engine invariants guaranteed | Moves to Starlark | Verification |
|---|---|---|---|---|
| **0. Tokens & Geometry** | `ThemeTokens`, `TextRole`, `RoundedSurface`, `JoinedSurface`, `PendingDashPattern` | No square corners (R020); clamped radii; perimeter-snapped dashes; single default table generated from `config.json` | All colour/size/radius/font tokens and OKLCH palette definitions | Unit geometry tests + offscreen pixel/corner-radius assertions |
| **1. Stateless Display** | `Pill`, `Bubble`, `ScannerBar`, `MarkdownBlock`, `TableBlock` | Safe Markdown/HTML escaping; `scannerFit` 2/3rds budget + whole-pip stability; balanced bubble widths | Every bubble kind (`switch`, `compaction`, `out_of_credits`, `usage`, `info`, `bus`, `goal`), pill styles, tool preview templates | Pure unit tests + headless layout snapshot tests |
| **2. Stateful Interactive** | `PromptField`, `ChoiceList`, `CardModal`, `TabStrip`, `ScrollViewport` | Same-frame input reaction; zero lost drafts; focus/caret suppression under menus/modals; Escape always dismisses modals; no toolkit dialogs (`dialog_guard_scan.cmake`, R229) | Modal & blocking-card declarations (`archive_session`, `clear_session`, `logout`, `vault`, `server`, `lock`, `disconnected`), list items & actions (`account`, `model`, `effort`, `load`, `session_menu`), tab groups | Model-bound state-machine walks (`SessionMenu.tla`, `PromptHistory.tla`) + input/popup tests |
| **3. Audio & Motion** | `AudioEngine::play(Cue)`, `UiSounds`, `SweepClock`, `PulseClock`, `ScrollGlide`, `FingerScroll` | Bounded synth params; gain-0 silence; one cue per physical press (no repeat); Reduce Motion / battery-idle cutoff | All sound slot definitions (including `sounds.copy`, `sounds.menu_close`), event→cue mapping, sweep/pulse/glide timings | Deterministic PCM render tests + cue-routing tests |
| **4. Starlark UI Bridge** | `UiDescriptor` schema, `readSurface` validator, event/action dispatcher | Off-thread compile; atomic next-frame swap; named-setting refusal with zero on-screen noise (R220); locked-key enforcement | All view composition, shortcut maps, slash-command routing, help-sheet generation | Policy unit tests + live-reload refusal tests (`live_policy_unit`) |
| **5. Nexus Screens & Customization** | Thin host shell connecting `FrameHost` / `Mirror` state to Starlark | Server state authority; per-session isolation; immediate optimistic press look | Vanilla `policy/rules/client/*.star` + `config.json`; user overrides in `ui-layer.json` via `nexus_ui` | End-to-end window functional tests + `nexus_ui` round-trip tests |

### 4.2 Proposed Tracer Bullet: Knight Rider `ScannerBar` + `+N` Overflow `Pill`

**Why this tracer bullet first:**
1. **High signal, zero input-focus risk:** The Knight Rider bar is Nexus's signature visual element, exercises **Layers 0, 1, 3, 4, and 5** end-to-end (tokens, `Pill`, `ScannerBar`, sweep/nudge motion + `sounds.nudge`, Starlark declaration, and live `nexus_ui` customization), and has no complex focus/IME interaction to regress on day 1.
2. **Concrete end-to-end slice:**
   - **Layer 0 & 1 (C++):** Export generic `ui.pill(...)` and `ui.scanner_bar(...)` primitives backed by `src/scanner_glow.h:247-273` (`scannerFit`), taking all colors, share cap (`scanner_share_percent`), overflow pill style, and glow margin from the descriptor instead of hard-coded C++ constants (`src/view.cpp:5930-5932`).
   - **Layer 3 (C++):** Bind `ScannerSweep` + `ScannerNudge` clocks and `sounds.nudge` cleanly through the descriptor's motion/cue fields.
   - **Layer 4 & 5 (Starlark):** Declare the AI tab's status-row descriptor in `policy/rules/client/window.star` (mapping `busy`/`working`/`credits_check` → `scanner_bar`, `idle` → solid grey cell, `down` → red cell, `lost` → hollow ring, `out_of_credits` → none).
   - **Live-reload proof:** Call `nexus_ui set` on `ui_style.scanner_share_percent` and `ui_style.scanner_overflow_fill`, verify the live window updates within 250 ms with zero restart, and verify an out-of-range value is refused by name with zero on-screen noise.
3. **Immediate follow-on (Layer 2 tracer bullet):** With `#1225` having already retired `dialogCard`/`prKitDialog`, the natural Layer 2 tracer bullet is promoting the already-unified `modalCard` (`src/view.cpp:8238`) + `accountSelector` (`src/view.cpp:1587`) into Starlark-exported `CardModal` + `ChoiceList` primitives and moving `lockScreen`/`disconnectedCard`/`sessionDropMenu` onto them, proving interactive focus, scrolling/wrapping, field entry, hold-to-reveal, and Escape dismissal from Starlark.
