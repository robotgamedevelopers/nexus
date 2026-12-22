# 03 Window and Mac desktop: nexus v2 audit at e78f32ba9

Reviewer: window and Mac desktop. I only read code. I did not build, run tests or launch anything. Line numbers are at e78f32ba9. `src/` is the v1.0.73 legacy tree (SYNC-NOTES.md). I used it only as the v1 reference.

## 1. Summary

1. The desktop shows real server state. A prompt goes from the composer to the driver and back through real sync, with no mock. The mock "bridge" window exists, but it is linked only into cutover tests and never into Nexus.app.
2. The LOCKED composer contract is not built. Enter sends at once. The window has no held bubble and no nudge, and it plays no sound at all. Keyboard tab switching, Cmd-N, Cmd-T and Cmd-W on an AI tab do nothing. The overlay is a fixed 480x300 pt panel. All text is an 8x16 bitmap face.
3. Any child stall or fault puts the window into Rescue View, and Rescue View never recovers without a relaunch. Sleep while a frame is in flight can trip it. Signing in again has no path from the window. Of the live checks, Composer, Sign-in, and Tools/usage are likely to fail, and Sleep is at risk.

Count: 1 critical, 7 high, 9 medium, 5 low (22 findings).

## How a prompt travels (verified end to end)

- Key press: AppKit event, then `Presenter::pop_input`, then `window_.send` (app/engine/macos_client_main.mm:209-226).
- Window child: `L6WindowHandler::on_input` (app/engine/engine.cpp:4337) calls `route_input`. Enter calls `submit_active_draft` (engine.cpp:3960-3966, 1876-1900). That calls `win_sync_->send_command(kCmdSessionSubmitPrompt)` (engine.cpp:1873).
- Transport: the command goes out on `app.pair.sync.cmd` in 64 KB chunks (engine.cpp:4155-4173). The parent forwards it to the server child (macos_client_main.mm:264-268).
- Server child: `on_channel` accepts it and runs `ServerSync::tick`. The command handler checks the session (engine.cpp:2398-2405) and writes the prompt outbox. Then `tick_bus` runs `dispatch_window_prompts` (engine.cpp:2225-2284), which calls `drivers_->submit_prompt` (engine.cpp:2241).
- Reply: on the next `tick_bus`, driver polling calls `project_driver` (engine.cpp:2345). That calls `publish_session_projection`, which writes the transcript, status and queue records (app/sync/prompt_outbox.cpp:572-655). `ServerSync` exposes those kinds (engine.cpp:4242-4245) and pushes them on its next tick.
- Window: `render_surface_rgba` calls `tick_window_sync` and then `sync_from_engine` (engine.cpp:3689-3692). That decodes `kKindSessionTranscript` into the session's transcript (app/window/window_shell.cpp:961-1000).
- Tabs come from the server's `roster` records (`publish_roster_sessions`, engine.cpp:2135; `sync_roster_tabs`, engine.cpp:3578-3654).
- The Dashboard reads `sprint` records through `win_sync_` (engine.cpp:3506-3531).

Mock state, decided: not in Nexus.app.
- Nexus.app stages `application.dylib` built from `engine/engine_entry.cpp` (app/CMakeLists.txt:213, 265-268).
- The mock `BridgeWindowSession` has a fixed "S9 Sprint & A11 Bridge" card, an 82% "Fleet" meter and session 1001 (app/application/application_module.cpp:180-206, 335, 580). It is built only as `nexus_application_bridge` (app/application/CMakeLists.txt:98). Only app/cutover tests use it (app/cutover/CMakeLists.txt:114, 141).

## 2. Findings, by severity

### Critical

**C1. The LOCKED composer table is not implemented.**
- Code: engine.cpp:3960-3968; engine.cpp:1876-1900; the window has only two commands (app/sync/prompt_outbox.h:31, engine.cpp:1943).
- What happens:
  - Plain Enter with text sends at once, with no hold.
  - Cmd-Enter takes the same branch as Enter.
  - Empty Enter returns quietly (engine.cpp:1887).
  - Cmd-Shift-Enter on plain text falls through to `key_press` and does nothing.
  - No window command exists for take-queue, steer or interrupt. So the nudge, the full send and the force send cannot happen.
  - The rule lives in C++. `theme.star:145-146` documents the locked rule, and nothing reads it.
- This diverges from docs/ui-configuration.md:232-245 and docs/ui-spec/05-prompt-entry.md:453-470 (every row except Shift-Enter).
- Failure: the person types a second line, presses Enter, and the first line has already gone to a busy AI. An empty Enter on a busy AI with unread messages does nothing: no interrupt, no sound, no bar.
- Fix: add held-bubble state per session, plus `session.take_queue` and interrupt commands. Drive the key table from Starlark, as `ui_keys` describes.

### High

**H1. The window is silent, and the nudge flash is never triggered.**
- Code: app/window/terminal_audio.cpp:451-471; app/window/terminal_audio.h:204; app/window/transcript.cpp:2240-2255.
- What happens: `UiAudioEngine::play` builds PCM and hands it to `sink_`. No production code calls `set_sink`. `KnightRiderBar::on_nudge` and `on_optimistic_prompt_send` have no caller outside tests.
- Failure: there is no send, tab, close or nudge sound, and no scanner flash on any press.
- Fix: wire an AudioQueue or AVAudioEngine sink in the window child. Call `on_nudge` and `on_optimistic_prompt_send` from the key path.

**H2. Rescue View is terminal, and it has hair-trigger causes.**
- Code: macos_client_main.mm:424-429, 449, 228-231, 291-293, 142, 70.
- What happens: one failed `step` runs `pair.reset()`. The pair is never started again, so the window stays on "Local application pair failed" until relaunch. The causes include:
  - a window frame not returned within 5 s;
  - a server heartbeat not answered within 5 s;
  - any blocking write to a child taking more than 250 ms (`io_timeout_ms = 250`);
  - a malformed surface.
- Nothing handles sleep or wake. No `NSWorkspaceWillSleep` or `DidWake` observer exists in core/ or app/.
- Deadlines use `steady_clock`. I assume libc++ on macOS counts time asleep (CLOCK_MONOTONIC_RAW); this is UNVERIFIED.
- Failure: the Mac sleeps while a frame is in flight. On wake the parent checks the deadline before the child finishes and enters Rescue. During streaming a frame is in flight much of the time.
- Fix: restart the pair from Rescue, with backoff. Re-arm deadlines on wake. Use non-blocking or queued writes to the children.

**H3. Sign-in recovery has no window path.**
- Code: scripts/views/workspace.star:33-61 (no `/signin`); app/drivers/sessions.cpp:2015, 2054, 2841; app/drivers/restart.cpp:73-81.
- What happens:
  - The window has no sign-in card or affordance. `open_secret_prompt` has no caller in app/engine.
  - `/signin` is not a routed verb, so it is sent to the held AI as a prompt.
  - `resume_after_sign_in` and `clear_account_sign_in_hold` have no production caller.
  - The person's `/restart` lifts the hold, but `blank_slate` clears the queued prompt.
- Failure: after an approved sign-in, the pending prompt either stays held for good or is dropped by `/restart`. Either way, "exactly one execution" fails.
- Fix: route `/signin` (or a sign-in card's Enter) to `submit_user_command`. Call `clear_account_sign_in_hold` once the account's credentials validate.

**H4. All text is a fixed 8x16 bitmap face drawn in software.**
- Code: engine.cpp:410-447 (`draw_text_8x16`); app/window/transcript_glyph.h:30-40.
- What happens: the face covers Latin-1, arrows and a few math signs. The window uses no CoreText or real font, so `ui_fonts` settings do nothing.
- Failure: CJK, emoji and most non-Latin text in replies or names show as missing glyphs. Retina text is blocky.
- Fix: rasterize through CoreText (or the Prax text stack v1 uses) in the window child.

**H5. The default overlay is a fixed 480x300 pt panel without v1's overlay rules.**
- Code: core/window/apple.mm:196-240, 516-575; macos_client_main.mm:467-469, 480.
- What happens: in overlay mode (the default, and what the LaunchAgent runs) the window is borderless at NSStatusWindowLevel. It is placed at (120,120) with size 960x600 px at scale 2.0, which is 480x300 pt. It has no resize and no move. Missing behaviours:
  - hiding when the keyboard is yielded (no resign or deactivate handler);
  - Escape hiding the overlay;
  - the zoom and fade animation;
  - any way to quit (Cmd-Q hides, and the Accessory app has no Dock icon).
- This diverges from AGENTS.md:111-121.
- Failure: the person gets a small, unmovable panel that stays on top after they Cmd-Tab away. To quit they must kill the process.
- Fix: size the overlay to the screen frame, hide on `NSApplicationDidResignActive`, route Escape to a hide request, and add a quit path.

**H6. The keyboard path is mostly unwired, and keys are hard-coded in C++.**
- Code: app/window/widget_renderer.cpp:996-1006; engine.cpp:3968; app/window/composer_key_event.h:22-48; workspace.star:16-27, 343-354.
- What happens:
  - `route_key` returns `ShortcutNewSession`, `ShortcutNewTerminal` and `ShortcutQuickSwitcher`. `route_input` throws the result away, and `create_session_for_ai` has no caller.
  - Cmd-W on an AI tab calls `request_session_archive`, which returns at once because `set_session_archive_handlers` is never called.
  - There is no keyboard tab switching. Digits are not even in `KeyCode`, and Cmd-Left/Right move the caret.
  - Starlark's `dispatch_key` and `DEFAULT_WINDOW_COMMANDS` are used only for session stepping and Stop.
- Failure: switching tabs needs the mouse. Cmd-N, Cmd-T and Cmd-W do nothing on an AI tab.
- Fix: route every chord through `dispatch_key`, and give the engine handlers for its intents.

**H7. Tool rows and the usage replica never reach the window.**
- Code: app/drivers/sessions.h:119-125; engine.cpp:2286-2333; app/sync/session_cursor.cpp:1032 (no caller).
- What happens: `TranscriptItem` has only three kinds (UserPrompt, AiText and Notice), so the projection drops tool calls. `set_session_meter` is never called, so `meters_` in the window stays empty. Only `/usage` reports usage, as a server notice.
- Failure: the "Tools, trace and usage" check sees no tool rows and no per-tab usage display.
- Fix: add a tool kind to the driver transcript and projection. Publish the meter from the driver snapshot in `project_driver`.

### Medium

**M1. The server moves at 1 Hz, and a sent prompt shows grey.**
- Code: macos_client_main.mm:304; engine.cpp:4263-4276; app/sync/window_sync.cpp:172-210.
- What happens: the server child ticks drivers and pushes sync only on the 1 s heartbeat or when the window sends a frame. On a command, it runs sync before `tick_bus` (4273-4274), so the new projection waits for the next heartbeat. No optimistic press look exists (see H1).
- Failure: streaming text arrives in steps of about 1 s. After Enter, the draft clears, but for up to 1 s there is a grey "stopped" pip and no bubble. This breaks `PressedIsNeverGrey` (AGENTS.md:268).
- Fix: tick the server on its own timer, run `tick_bus` before the sync tick, and call `on_optimistic_prompt_send` on send.

**M2. The out-of-credits pip is not grey.**
- Code: app/sync/session_cursor.cpp:290-301; window_shell.cpp:1161-1164. v1 reference: src/sync/client.cpp:40-44.
- What happens: `with_credits` maps Idle to None, which draws no pip. The session menu draws Red when credits are out. v1 keeps grey (`GreyWhileOut`, models/OutOfCredits.tla:615).
- Failure: an AI at rest with no credits shows no pip in its tab and red in the menu, against the owner's 12-10 rule.
- Fix: return the state unchanged in `with_credits`, as v1 does, and drop the Red override.

**M3. Person-facing words and choices are in C++.**
- Code: window_shell.cpp:684-713, 2018-2052; engine.cpp:1885, 1893, 1937, 487-497; macos_client_main.mm:361.
- What happens: these strings and choices are written in C++:
  - the archive modal's title and its 440x56 geometry;
  - the session status banner text;
  - the send-failure lines;
  - the tone colours;
  - the Rescue text.
- AGENTS.md:320 requires modals as declarations in Starlark, and the C++ to give only the mechanism.
- Failure: a fork or the person cannot change these words or looks through config.
- Fix: move the strings into Starlark `ui_text` and `_modals` declarations, and pass them in.

**M4. Continuous full-frame software rendering.**
- Code: macos_client_main.mm:228-240; engine.cpp:4346-4389, 3665-3790.
- What happens: the parent asks for a new frame as soon as the last one returns, about 60 Hz, with no damage check and no visibility check. Each frame runs a Starlark evaluation, a layout, a full software raster and a per-pixel RGBA-to-BGRA copy.
- Failure: steady CPU and battery use while idle or hidden. A large frame also makes the 250 ms and 5 s Rescue triggers more likely (H2).
- Fix: render only on change or input, and stop ticking while the overlay is hidden.

**M5. The whole transcript is re-written and re-synced on every change.**
- Code: app/sync/prompt_outbox.cpp:584-640; window_shell.cpp:961-1000.
- What happens: each projection encodes every entry, stores it, syncs it and decodes it again. No transcript trim exists in app/drivers.
- Failure: a long session gets slower every second it streams. Past 64 MB, `store.put` refuses (app/store/store.h:25) and the tab stops updating.
- Fix: send transcript entries as append-only records by `entry_seq`, and keep only the growing tail in one record.

**M6. Live settings apply only two keys.**
- Code: engine.cpp:3757-3790; scripts/views/theme.star:170-176.
- What happens: the window reads only the canvas colour (`ui_palette`, `ui_colors`, `theme_mode`) and `tab_style.selected_opacity`. Every other allowed root key is accepted and stored but changes nothing, including `transcript_style`, `ui_fonts`, `ui_flags`, `tab_labels`, `overlay_opacity` and `ui_keys`.
- Failure: the person asks an AI for a visible change, gets "ok", and sees nothing.
- Fix: refuse keys the v2 window cannot apply yet, or wire them.

**M7. Signing and fresh install are not ready.**
- Code: app/CMakeLists.txt:270; core/cmake/macos_signing.cmake:9, 358-374; app/engine/Info.plist.in:12-13; macos/com.robotgamedevelopers.nexus-client.plist:7-8, 22.
- What happens:
  - Only the Mach-O is signed (`nexus_core_sign_program`). The bundle is not sealed, unlike core's own Nexus.app (core/CMakeLists.txt:310).
  - The code identifier is v1's `com.robotgamedevelopers.nexus`, while the bundle id is `com.mas-bandwidth.nexus.v2`.
  - The plist has no `LSUIElement`.
  - The LaunchAgent still names v1's bundle id and launches `~/Applications/Nexus.app` with no `--state-dir`.
- What this does to TCC prompts and grants is UNVERIFIED.
- Failure: TCC may attribute folder grants inconsistently or share them with v1. An installed v2 could take v1's path or launch slot.
- Fix: sign the bundle with `nexus_core_sign_bundle`, make the identifier and bundle id match, add `LSUIElement`, and ship a v2 LaunchAgent.

**M8. Quit is abrupt.**
- Code: macos_client_main.mm:168-180, 433; core/platform/posix.cpp:948-953, 1000-1006.
- What happens: there is no app menu, so Cmd-Q in the ordinary window is just a key for the child. On a close, the parent waits only 250 ms, then SIGKILLs each child's process group.
- Failure: the server child is killed while `close()` is still shutting down drivers and the store. Whether that loses a provider thread or orphans a CLI is UNVERIFIED.
- Fix: send an explicit shutdown, wait for the server's acknowledgement with a few seconds' budget, and add an app menu with Quit.

**M9. Command refusals are drawn in the person's window.**
- Code: engine.cpp:1885, 1893, 1937, 1847; workspace.star:38-61, 78-79.
- What happens: the window draws lines such as "Could not send prompt: …", "The server declined the prompt." and "/help is unavailable in this client". The last covers 17 verbs, including /help, /goal, /name, /new, /account, /close, /quit and /secrets.
- Settings refusals do pass: a bad layer draws nothing (engine.cpp:3757-3790), and the refusal goes back to the calling AI through the broker.
- Failure: the person meets dead verbs and refusal lines where v1 had working commands.
- Fix: build or remove the verbs, and keep failure text in Starlark (see M3).

### Low

**L1. The first window is tiny.** The window opens at 480x300 pt, and the scale is fixed at 2.0 (macos_client_main.mm:467-469). Fix: size it from the screen and its `backingScaleFactor`.

**L2. Local notices vanish.** Lines from `append_session_command_notice` (window_shell.cpp:2114-2119) are lost at the next server transcript update, because `adopt_synced_content` replaces `entries_` (app/window/transcript.cpp:1879). Fix: keep local notices in their own list, merged at render.

**L3. The stale-link outline is never drawn.** `sync_from_engine` always gets `heard_ms_ago=0` (engine.cpp:3692), so the outline only reacts to the link phase. Rescue hides this today. Fix: pass the real time since the last server frame.

**L4. Docs drift from the code.**
- The `nexus_ui` layer lives in the store `client.ui_layer` (engine.cpp:1640-1658), not in `~/.nexus/client/ui-layer.json` (docs/ui-configuration.md:70, 1.8).
- AGENTS.md:111 says `--windowed`, while the binary takes `--no-overlay` (macos_client_main.mm:506).
- Fix: update the docs.

**L5. Mock bridge code sits beside the real window.** The bridge code is never shipped in Nexus.app, but it reads like a window: hard-coded meter, session 1001, an embedded `ui.star` (application_module.cpp:114-206, 335). Fix: rename it as a cutover test fixture, or move it under tests/.

Checked and passing on code reading:
- Shift-Enter inserts a newline (window_shell.cpp:1761-1764).
- Drafts are kept per session id and saved off the frame thread (window_shell.h:284; app/engine/composer_checkpoint.h:101-203).
- Scroll is kept per session (transcript.h:381).
- Tabs follow the roster live (engine.cpp:3578-3654).
- No toolkit dialogs: no NSAlert or panels in core/ or app/.
- Cmd-backtick uses Carbon `RegisterEventHotKey`, which needs no TCC grant (apple.mm:498).
- Toggling the overlay only orders the window out and in, so the child's tab and draft survive.
- AGENTS.md:127-128 forbids a client lock, so the disabled lock is correct (engine.cpp:3382, `lock_enabled=false`).

## 3. Acceptance checks predicted from code (docs/v2-desktop-acceptance.md)

| Check | Prediction | Reason |
|---|---|---|
| Offline build and 5 ctest cases | unknown | Not built here. The startup test's own path (`--headless --once`, macos_client_main.mm:435-447) is consistent with the code. |
| Launch: usable window with both named tabs | likely pass | Tabs come from server roster records. Note the 480x300 pt first window (L1). |
| Overlay hotkey toggles, keeps tab and draft | likely pass | Carbon hotkey; orderOut and makeKeyAndOrderFront only. The overlay is still 480x300 pt and does not hide on yield (H5). |
| Stream and switch | likely pass | The real path works. Partial text arrives in about 1 s steps (M1). Prompts and replies are projected once per session. |
| Tools, trace and usage | likely fail | No tool rows in the projection, and no per-tab usage replica (H7). Disk bytes may pass. |
| Quit and reopen | unknown | Drafts, roster selection and command recovery persist. The 250 ms SIGKILL on quit (M8) and provider-thread resume are unverified. |
| Composer | likely fail | Enter sends at once. Empty Enter and Cmd-Enter do not follow the table (C1). The doc already notes "the same submit path". Per-tab drafts pass. |
| Stop and restart | unknown | The window sends `/stop` and `/restart` as prompts, and the server's slash route handles them (engine.cpp:1812-1848). Cmd-Escape uses the same path. Queue, timer and held-mail order are server work, not verified here. |
| Sign-in recovery | likely fail | No window path to resume. `/signin` goes to the AI as a prompt. `/restart` drops the pending prompt (H3). |
| Sleep and recovery | at risk, leaning fail | No sleep or wake handling. A 5 s frame or heartbeat deadline can expire across sleep. Rescue is terminal (H2). Wi-Fi loss is driver-side and unknown. |
| Live settings | unknown | Passes only for a canvas colour or tab opacity change. Other allowed keys are stored but invisible (M6). Refusals correctly draw nothing. |
| Travel link (#2135) | unknown | Outside this area. Not traced. |
