# Appendix: sources

All repository file:line citations are indexed to `origin/main` (`v1.0.62-2-ga959ed95`, commit `a959ed95`, 2026-12-10). Evidence for each section of the body, keyed by section number. Paths are relative to the repository unless they name prax (the toolkit, pinned at `77764d7c`).

## 00 Principles

## Sources for 00-principles.md

nexus paths are `origin/main` (`a959ed95`). Prax paths are the pinned Prax tree (`77764d7c`).

### 0.1 Purpose
- policy/rules/config.json, policy/rules/client.star, policy/rules/client/window.star, policy/rules/client/accounts.star (the shipped policy)

### 0.2.1 Input reacts in the same frame and never waits
- prax lib/studio/app/src/studio_window.cpp:479 (up to 4 rounds a frame), :561-565 (FrameHost::event first)
- prax lib/ui/src/ui.cpp:2360-2362, :2943-2972 (a routed key sets `transitioned`; settle round); lib/ui/include/pr/ui.h:125-131
- src/frame_host.cpp:2875-2996 (`FrameHost::event`: modal Escape, session menu, holds)
- src/view.cpp:6148-6408 (`promptKey`); :6186 (`policy::messagePlan`); :6197 (`sounds.nudge`); :6359 (`sounds.hold`); :6371 (`sounds.send`)
- src/frame_host.cpp:1212-1231 (`FrameHost::cursorShown`, pressed look); :707-719 (sending gives way silently)
- src/frame_host.cpp:101 (`keepComposers`, writer thread)
- src/window_app.cpp:1542-1548; policy/rules/client/window.star:1166 (`draft_commands_only`); docs/policy.md:259-263
- src/frame_host.cpp:2250-2302; src/sync/tab_sessions.cpp:24 (Command-N waits for the server's state)
- @main: `Mirror::awaitNewShown`, `FrameHost::sendAfterCreate` (#996)

### 0.2.2 Nothing the person made is lost
- src/tab_order.h:343-380 (`ComposerKeeper`, `loadKeptDrafts`); src/frame_host.cpp:101
- src/sync/mirror.h:252 (`Mirror::drafts_`); src/sync/mirror.cpp:132-139 (`swapDraft`), :514 (held stays on session switch)
- AGENTS.md:20 (design principle 6, one chance); AGENTS.md:270 (Enter under Disconnected)

### 0.2.3 Quiet by default
- src/sync/hub.cpp:2694 (goal not set), :4231, :4321 (could not sign in), :5713 (server started again)
- src/sync/hub.cpp:3059 (`Responder::settingChanged`, `/model` to the log)
- src/server/supervisor.cpp:703-708 (broken session shows Busy while recovery is owed)
- src/frame_host.cpp:2933-2943 (the next key clears `View::problem`)
- AGENTS.md@main:141 (`noAttentionDotOnTabs`)

### 0.2.4 Grey means stopped
- src/cursor.cpp:8-9 (`cursorLook`: Idle alone is the grey cell)
- src/view.cpp:807 (`scannerLamp` off = `prompt_style.fill`); :947-964 (Lost outline); src/cursor.h:35 (`kLostOutlinePoints`)
- src/view.cpp:767-770 (cursor colours: working, lost, down breathing); :7911-7912 (session menu light: tab ink, cursor colours)

### 0.2.5 Every modal is one rounded thing, centred on the whole window
- src/view.cpp:9090 (`centreOverWholeWindow`); :1488-1534 (`modalOutline`); :551-556 (`message_card.radius`)
- src/view.h:412-414 (`kPopupKinds`); :1217-1218 (`kModalKinds`); view.h@main:1077-1078 (`modal`)
- src/view.cpp:10940, :10944-10975 (`dismissModal`, `sounds.cancel`); src/frame_host.cpp:2953-2970
- src/view.cpp:8238 (`modalCard`, generic rounded modal); :8321 (`selectionCard`, one selection dialog); tests/window/dialog_guard_scan.cmake (no toolkit dialogs)
- prax lib/studio/kit/src/kit_menu.cpp:850-855, :879-882 (focus to the header close button; Enter closes)
- @main: window.star `_modals`, `_MODAL_DEFAULTS`, `modalCard`, `selectionCard`, `roundPopups` (#996, #1225)

### 0.2.6 No square edges
- src/view.cpp:565-569 (`transcript_style.radius`), :609-615 (`prompt_style.radius`), :790, :833, :6579 (`caret_radius`), :2157 (`tab_style.selected_radius`), :1665 (`message_card.selected_radius`), :7732 (`account_menu.radius`), :3713 (`code_radius`), :3726 (quote bar), :1746 (`attachmentCorner`)
- src/view.cpp:7817-7842 (`placeRow`, no corner); :7873-7883, :7964-7977 (menus); :7873-7876 (menu separate from tab)
- src/view.cpp:541, :5445-5449 (panel corners squared on overflow); :4046-4060 (table cells); :1995-2005 (`accountDropdown`)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (`kPrKitRadius` unused); lib/studio/kit/src/kit.cpp:326-334
- prax lib/layout/src/layout_paint.cpp:2478-2484 (highlights square); src/view.cpp:4241-4243, :6921-6924

### 0.2.7 Launch shows nothing until the hotkey
- models/Overlay.tla:55 (`Init`, hidden); src/main.cpp:2282 (fonts load while nothing shows)
- AGENTS.md:114-115, :125-129
- policy/rules/config.json:119-122 (`overlay_hotkey`)

### 0.2.8 No focus steal
- src/main.cpp:1050 (`protectOverlayFocus`); policy/rules/config.json:691 (`ui_flags.protect_overlay_focus`)
- AGENTS.md:117

### 0.2.9 Sounds only on real events
- src/view.cpp:6197, :6359, :6371 (`view.chirp` on the key's path)
- src/frame_host.cpp:2960-2961 (Escape repeats play nothing)
- src/session_menu.h:182-183 (clamp); src/view.cpp:10687-10692 (step cue every step; cancel on Escape)

### 0.2.10 A held key that creates never repeats
- policy/rules/client/window.star:1339-1341 (`repeating_keys`); src/view.cpp:7590
- tests/window/test_input.cpp:1099-1102

### 0.2.11 Never ship half a feature
- policy/rules/client/window.star:837-866 (`_WINDOW_KEYS`), :848 (Command-N)
- src/view.cpp:10701-10717 (session menu opens by click only)
- AGENTS.md:142, :144 (Command-T, Command-W)

### 0.2.12 Everything keyboard navigable, first
- src/style.h:91-100; src/window_app.cpp:27-54 (Command / Alt chords)
- policy/rules/client/window.star:453-463 (`_ui_keys`, mac mode copy/paste); src/edit_keys.h:64-94 (mac mode rewrites, Control dropped, copy selection)
- prax lib/text_edit/src/text_edit_command.cpp:205-224 (Control+letter as Command on macOS)
- prax terminal.cpp:1054-1100, :1537-1560 (terminal clipboard, scrollback, prompt keys)
- policy/rules/client/window.star:1271-1277, window.star@main:568-570 (Control-Up/Down)
- policy/rules/client/window.star:1232-1236 (model/effort repeat steps); src/view.cpp:11017-11022 (help key while open)
- policy/rules/client/window.star:827 (`output_selection_keys`); AGENTS.md:139, :321
- src/chat_selection.cpp:254-287 (drag select, link click); src/view.cpp:2105-2125 (Details); :4079 (table cell quote); :9810-9815 (iOS Change server); :1865-1878, :1134-1138 (microphones)
- src/view.cpp, src/account_picker.h (no list filter)

### 0.2.13 Escape backs out one context
- src/frame_host.cpp:2953-2961 (`dismissModal`); AGENTS.md:118, :152, :405

### 0.2.14 Short fixed text, nothing around the prompt
- policy/rules/config.json (`ui_text`, `words`, `driver_messages`; `close_session.ask`)
- AGENTS.md:156, :507, :534

### 0.2.15 The form factor decides, never the operating system
- src/device_facts.h:16 (`DeviceFacts`, `systemShowsClock`); src/view.h:529 (`View::idiom`)

### 0.2.16 The server decides; the window is a portal
- AGENTS.md:84-85, :135, :265 (`View::serverCursor`)

### 0.3 The AI vs human colour scheme
- policy/rules/config.json:105, :107-108 (`message_card.email_ink`, `.fill`); window.star:1134 (fallback)
- policy/rules/config.json:303, :362-383 (`command_ink`, `tool_inks`); :323 (`message_inks`); :518-523 (`cursor_working_*`, `cursor_idle_*`)
- src/view.cpp:808 (`scanner_ink` falls back to `tab_style.selected_fill`); :934 (held outline); :1505 (modal outline lamp); :960 (Lost stroke)
- src/cursor.h:15 (stale "steady dark blue")
- commit cbae2329 (app icon)

### 0.4 Why Starlark for the UI
- docs/ui-configuration.md:7-35, :45-78; docs/policy.md:4, :14-16, :259-263, :540
- AGENTS.md:30-33, :37, :240

### 0.5.1 Everything is data; code holds only the default
- cmake/ui_defaults.cmake (generated fallbacks); docs/roadmap.sexp:866, :1173 (`look-settings-sweep`)

### 0.5.2 A change is live at once, by asking an AI
- policy/native/src/lib.rs:440-476, :599-628, :635-646 (reader thread, compile, `refresh`)
- src/view.cpp:8642; src/window_app.cpp:1553 (`host.refresh()` in the build)
- docs/ui-configuration.md:37-39 (launch-only settings), :80-84 (`nexus_ui` MCP tool to build)

### 0.5.3 The person's layer sits over the shipped defaults
- policy/native/src/ui_layer.rs:5-6; AGENTS.md:14-15; AGENTS.md@main:51-55 (#998)

### 0.5.4 What is locked, and what is only a default
- policy/native/src/ui_layer.rs:40-57 (`LOCKED`); AGENTS.md:207, :245; commit 4753809c

### 0.5.5 All UI is declared in Starlark over standard C++ builders
- policy/rules/client/window.star:191 (`_COMMANDS`), :638-748 (help rows)

### Later additions (indexed to a959ed95)
- 0.2.17, 4.2 (output state per session, R216/R224, #1029): src/view.h:944-955 (`SessionOutput`, `sessionOutputs`, `outputSession`); src/view.cpp:2424-2469 (`Builder::followSession`), :5460 (called per frame)
- 0.2.17, 5.5 (held and sending bubbles per session, #1029): src/sync/mirror.cpp:141-173 (`swapHeld`, `heldOf`, `restoreHeld`); src/sync/mirror.h:188, :231, :253; src/view.h:603-618 (`OutgoingBubble::session`, `showsOutgoing`); src/view.cpp:5463, :5759; src/frame_host.cpp:622, :639, :1070 (a send that did not go back into its session's held bubble)

## 01 Customizing

## 01 Sources (a959ed95)

### 1.0 Introduction
- docs/ui-configuration.md:4-5 (no settings screen; ask your AI)
- policy/native/src/ui_layer.rs:5-6 (customize by talking to AIs, live)

### 1.1 The layers
- policy/native/src/lib.rs:68 (SHIPPED_CONFIG, packaged rules), build.rs (embedded modules)
- policy/native/src/ui_layer.rs:14-16 (LAYER_FILE, HISTORY_FILE, LAYER_VERSION), :105-111 (layer format)
- policy/native/src/ui_layer.rs:114-128 (merge)
- policy/native/src/lib.rs:516-542 (compile_inputs: bundle, nova-friends.json into config.nova_ais, layer merge)
- src/main.cpp:1891 (bundle path); src/main_ios.cpp:520; src/main_android.cpp:745
- src/client_home.h:1-4 (client home)
- docs/policy.md:47-48, :57-69 (bundle stays across builds)
- docs/roadmap.sexp:1172 (layer in git: to build)

### 1.2 Which path
- AGENTS.md:44-49 (owner's requests are vanilla changes, by pull request)
- docs/policy.md "Customizing nexus in your fork"
- src/window_app.cpp:71-176 (window commands)
- src/server/ui_call.cpp:74-78 (`who` required)

### 1.3 The tools
- docs/ui-configuration.md:53-57, :84-86; docs/roadmap.sexp:1171-1172 (t-nexus-ui-tool, :todo)
- src/server/ui_call.cpp:45-105 (`nexus_ui` MCP tool handler; `nexus ui` CLI removed in R222); docs/builds.md:29-37
- policy/native/src/ui_layer.rs:58-72 (key form, 8 parts), :134-153 (unset), :182-194, :217-266 (plan), :251-260 (history entry), :270-298 (show)
- policy/native/src/lib.rs:818-861 (set/unset/undo flow)
- src/ui_layer.cpp:23-31 (validator check); src/window_app.cpp:1719-1746 (windowPolicyProblem, three cases :1724-1728)
- policy/native/Cargo.toml:18 (sorted JSON keys)
- policy/native/src/main.rs:10-67, :69-150 (nexus-policy verbs and checks); policy/native/src/lib.rs:21, :291-359
- docs/policy.md:20-21 (nexus-policy built beside the window)
- docs/policy.md:399-403; src/policy/host.cpp wallFloor (walled AI cannot write ~/.nexus)

### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-35 (CLIENT_KEYS), :394-415 (unit test keeps it whole), :64-70 (server key refusal)
- origin/main:policy/native/src/ui_layer.rs:25,29 @main (modals, session_menu_passes)
- policy/rules/client/window.star:891 (window_keys default), :837-866 (_WINDOW_KEYS)
- docs/policy.md:31-36 (server policy)

### 1.5 What is refused
- policy/native/src/ui_layer.rs:60-63, :64-70, :204-210, :231, :238
- src/ui_layer.cpp:27-29; policy/native/src/lib.rs:844-846 (wrapper)
- src/window_app.cpp:27-54 (chords), :71-176 (commands), :478-492 (transcript_style), :749-822 (sounds), :850-887, :887-903 (ui_palette), :1034-1054 (cross-checks), :1061-1081, :1090-1113 (prompt_style), :1195-1246, :1211 (caret_motion), :1215 (generic reason)
- cmake/ui_defaults.cmake; nexus_ui_defaults.inc (generated key list)
- policy/rules/client/window.star:879-895 (unknown window_keys action dropped)
- policy/native/src/lib.rs:536-539 (layer merged with no check)

### 1.6 Going live, and refusals
- policy/native/src/lib.rs:599-628 (reader, 250 ms at :601), :440-476 (no recompile), :635-646 (refresh); src/window_app.cpp:1553; src/view.cpp:8642
- src/main.cpp:2306-2326; docs/ui-configuration.md:39-42 (read at launch)
- src/window_app.cpp:1626-1646 (refusal log line), :1667-1706 (packaged fallback); src/window_app.h:413-416
- policy/native/src/lib.rs:593, :620-624 (compile log lines); src/main.cpp:1892-1896 (bundle differs)
- src/platform.h:27-31 (Windows log)
- @main: policy/rules/config.json:653 (ui_text.policy_refused); policy/native/src/main.rs:116-142 (verdict wait); PR #998 28b59f37

### 1.7 Undo and history
- policy/native/src/ui_layer.rs:182-194, :237-246
- docs/policy.md:44-45, :53-54 (bundle rollback)

### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:37-55 (LOCKED), :75-89, :227-229, :357-360
- AGENTS.md:105-107, :207-242, :257

### 1.9 Worked examples
- policy/rules/config.json:138 (prompt_style.fill); policy/rules/client/window.star:26-42, :1142; src/window_app.cpp:1092
- src/view.cpp:807, :961, :1844, :7530-7542 (prompt fill reuse)
- policy/rules/client/window.star:635, :837-887, :891, :1310; src/window_app.cpp:31, :139-142 (replace_draft)
- src/view.cpp:8140-8146 (sounds.tab); policy/rules/config.json:145, :271-276; window.star:99, :1122, :1364-1365
- src/ui_audio.cpp:34; src/ui_audio_cue.h:5; src/window_app.cpp:793 (gain range)

### 1.10 Fixed values
- see 01-fixed.tsv

### Later additions (indexed to a959ed95)
#### 1.1 The layers
- src/server/server.cpp:832-846 (nexus_ui place: $HOME/.nexus/client and the host name)
- docs/ui-configuration.md:84-86 (relay to another machine: still to build)
#### 1.2 Which path
- policy/native/src/ui_layer.rs:18-35 (CLIENT_KEYS: server keys not here), :64-70 (refusal text)
- AGENTS.md:42-49 (vanilla changes by pull request; nexus-policy apply previews)
#### 1.3 The tools
- drivers/rpc/nexus_rpc/tools.json:1135-1326 (nexus_ui description and schema: action enum, key 256, value 16384, who 256)
- drivers/claude/src/house.ts:18-24 (limits), :391-407 (uiFields: unknown field, unknown action), :511-516 (receipt or error as the tool answer), :533-553 (offered when the server names "ui")
- drivers/claude/src/driver.ts:1022-1035 (no ui offered; not live)
- drivers/rpc/nexus_rpc/house_tool.py:328-344 (same shape checks); drivers/rpc/nexus_rpc/driver.py:1951 (features "ui")
- src/server/drivers.cpp:2695-2745 (house line action "ui"; the server names the AI)
- src/server/ui_call.h:1-8, :29-34; src/server/ui_call.cpp:45-103 (server refusals, request, receipt "The window on <machine> (<dir>): ", refusal "nexus_ui refused on ...")
- src/nexus_main.cpp:24-27; src/launch_mode.h:41-47 (only a program with the window answers; no command)
- policy/native/src/lib.rs:809-858 (ui_call: show, history, set/unset/undo, validate, write layer then history), :863-885 (answer JSON or {"ok":false,"why"})
- src/ui_layer.cpp:23-38 (window validator check; "the policy did not compile")
- policy/native/src/ui_layer.rs:204-214 (who required, "the shipped default"), :217-266 (plan, entry, text), :268-298 (show)
- policy/native/Cargo.toml:18 (serde_json without preserve_order: sorted keys)
- AGENTS.md:63-76 (the way in; recovery by undo or deleting the layer file)
#### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-35 (CLIENT_KEYS incl. modals :25, session_menu_passes :29)
- policy/rules/client/window.star, client.star, client/accounts.star: config.get defaults for the 26 whole-map keys (modals, session_menu_passes added)
#### 1.6 Going live, and refusals
- src/window_app.cpp:1619-1647 (verdict, refusal, log line; nothing drawn on screen per R220); src/window_app.cpp:749-756 (`readSurface` named setting reasons)
- policy/native/src/main.rs:117-140 (nexus-policy apply verdict texts)
#### 1.7 Undo and history
- policy/native/src/ui_layer.rs:181-194 (in_effect stack), :237-246 (undo; locked check :241-243)
#### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:40-55 (LOCKED, 14 keys and rule texts), :75-89 (locked and parent refusal texts), :227-229, :241-243
- AGENTS.md:105 (owner's decisions heading), :207 ("Prompts and sending (LOCKED ...)")
#### 1.9 Worked examples
- policy/rules/config.json: prompt_style.fill "#272728"; sounds.tab "select"; sounds.select {from_hz 710, to_hz 510, duration_ms 42, gain 0.07}
- policy/rules/client/window.star:837-865 (_WINDOW_KEYS, 20 entries), :880-887 (window_keys actions), :1269-1270 (archived_sessions)
- src/window_app.cpp:778-787 (a cue named by string; an object replaces it), :402-409 (missing fields keep defaults); src/ui_audio_cue.h:25-26 (Chirp defaults 440 Hz, 50 ms, gain 0)
- src/view.cpp:8146 (tab switch plays sounds.tab)
- src/window_app.cpp:1211, :1215 (caret_motion reason; the generic reason)
#### 1.10 Fixed values
- drivers/claude/src/house.ts:22-24 (field limits)
- src/server/server.cpp:835-837 (place)

## 02 Words

## Sources for 02-words.md (a959ed95)

### 2.1 How words reach the window
- policy/rules/client/window.star:1126 (ui_text passed through); src/window_app.cpp:906 (window reads it)
- src/ui_settings.h:30 (struct UiText, compiled fallback); cmake/ui_defaults.cmake (generated from config.json)
- src/ui_settings.h:70 (uiFormat, one pass); window.star:1138 and src/window_app.cpp:1203 (account_auto_label)
- src/frame_host.cpp:2933-2943 (problem line cleared by the next key)

### 2.2 Sign-in
- src/view.cpp:8019 (sign_in_title); :1708, :1718 (sign_in_action, sign_in_hint)
- src/frame_host.cpp:437-466 (why a page did not open, in order); :882-883 (code ask card)
- src/frame_host.cpp:260, :264-268, :296, :309, :488-491, :528, :573, :700-701, :1260-1296, :1444-1495, :1623
- src/signin_gate.cpp:43, :97, :112, :187, :195, :206, :234
- src/frame_host.cpp:1719 (account switch / sign-in)

### 2.3 Lock
- src/client_lock.cpp:60 (title), :69-73 (detail), :78-85 (line by reason)
- src/lock_mac.mm:49, :58, :67; src/lock_win.cpp:56, :64, :73, :85, :94; src/lock_linux.cpp:14, :18; src/lock_ios.mm:38-40, :51, :60

### 2.4 Accounts
- src/view.cpp:7946-7996, :8019, :8057-8057 (dialog rows, title, lines); :10385-10398 (problem lines); :8921, :8926 (/select)
- accounts.star:37 (signed-out card's first row); src/account_menu.h:34, :67, :105; src/account_picker.h:49
- src/frame_host.cpp:1898-1912 (caption); src/view.cpp:2169 (caption only with centered_account_menu false)
- src/view.cpp:8388 (`modalCard` logout modal); :6233, :6240, :10407 (connect_sign_out, enable_sign_out)
- src/frame_host.cpp:1655-1672, :2031-2056
- origin/main window.star `_modals` (logout title from sign_out_title; archive_session); origin/main config.json (log out words)
- window.star:1089-1111 (limit panel)

### 2.5 Model and effort
- src/view.cpp:10439-10444 (touch menu rows); window.star:1221-1225 (picker words)

### 2.6 Sessions
- src/sync/tab_sessions.cpp:20-26, :39-43, :47; src/sync/hub.h:247; src/frame_host.cpp:2308
- window.star:1402-1404 (/close), :286-287 (_CLOSE_SESSION copy)
- origin/main config.json session_unnamed, session_new_prompt; origin/main src/frame_host.cpp:1295-1296, :1921; src/view.cpp:9264
- origin/main window.star:86 (/name row); conversation.star:94 (/name on main)

### 2.7 Prompt and sending
- src/view.cpp:6188, :6262, :6355, :10032, :10047, :10074; src/view.h:1242
- src/frame_host.cpp:645-651, :1071, :1957, :2006, :2097; src/sync/client.cpp:79

### 2.8 Attachments
- src/view.cpp:1849, :1855; src/main.cpp:529, :535, :598-703, :710
- src/frame_host.cpp:2068, :2128, :2174, :2182, :2193, :2559, :2566, :2570, :2606, :3169-3170

### 2.9 Transcript notices and answers
- src/view.cpp:2119-2124 (Details), :4135 (bus_label), :5687-5698 (credits bubble); src/window_app.h:336-337 (compaction defaults), :298 (tool preview map empty)
- src/model.h:27 ("Switched to "); src/sync/mirror.cpp:28, :564
- policy/rules/server/conversation.star:288-290 (driver_messages)
- src/view.cpp:3192-3231, :4933; src/reply_images.h:56; src/reply_images.cpp:46-60; src/frame_host.cpp:3273; src/chat_markdown.cpp:188
- src/view.cpp:75-111, :4778, :4815 (usage card)
- src/view.cpp:7319-7323 (prompt refocused each frame); prax lib/studio/kit/src/kit_button.cpp:225

### 2.10 Server lines
- src/sync/hub.cpp:677, :1766, :2567, :2684, :2694, :2762, :2792, :3305, :4231, :4321, :5713
- src/server/drivers.cpp:546, :1284, :1341; src/server/server.cpp:2769; src/server/supervisor.cpp:974, :980, :988, :1451
- AGENTS.md@main:279 (R095 rule text and its kept list)

### 2.11 Find bar
- src/view.cpp:4294-4307

### 2.12 Secrets and vault
- src/frame_host.cpp:826-872 (vault lines by state); src/view.cpp:6163, :6167, :7455, :7473, :7476-7479, :7512, :10905-10906

### 2.13 Server and connection
- src/view.cpp:6480, :9190, :8452-8464, :9813; src/frame_host.cpp:202-206, :803
- src/sync/client.cpp:21-27; src/sync/formats.cpp:40, :48
- src/main_ios.cpp:188; src/main_android.cpp:509; src/server_choice.cpp:35-90

### 2.14 Service tabs
- src/view.cpp:9025, :9776; window.star:1076; src/frame_host.cpp:2004-2018

### 2.15 Dashboard
- window.star:955; src/view.cpp:2584-2591; src/board.cpp:537, :1024-1029

### 2.16 Terminals
- src/view.cpp:2552-2555; src/remote_terminals.cpp:126-127, :227, :248, :285, :294; src/sync/terminal_state.h:76; src/terminals.cpp:242; src/terminal_launch.cpp:156-189

### 2.17 Phone and voice
- window.star:986-988; src/view.cpp:1046, :1126, :1133
- src/voice/voice_turn.cpp:97-164; src/voice/voice_host.cpp:13, :66; src/voice/speech_apple.mm:73-349; cmake/ios_info.plist.in:92-98

### 2.18 Notifications
- src/frame_host.cpp:2439-2451; src/desktop_notify.cpp:405, :411; src/platform_win.cpp:282, :300; src/platform_mac.mm:609; src/platform_ios.mm:144

### 2.19 Launch errors and window names
- src/main.cpp:1120-1123, :2040, :2305; src/platform_win.cpp:129-131; src/platform_linux.cpp:52; src/platform_mac.mm:257; src/platform_ios.mm:22; src/main_ios.cpp:760; src/main_android.cpp:850; src/hotkey_portal.cpp:26

### 2.20 Window commands and problem lines
- src/view.cpp:6253, :6341, :10888; src/ui_sounds.cpp:32
- window.star:118, :147, :151-173, :1363, :1410; origin/main window.star _REMOVED_COMMANDS, :168

### 2.21 Help sheet
- window.star:65-105 (_COMMAND_HELP), :112, :123, :468, :479-497, :542-548, :609-731, :744, :796-817
- origin/main window.star:86 and the /account row; key rows session_step, session_archive, prompt_history

### 2.22 Clock and tab names
- config.json clock; window.star:10-11, :19, :955; src/ui_settings.h:62 (UiClockNames)

### Later additions (indexed to a959ed95)
- 2.6 archive question words "Archive {session}?": policy/rules/client/window.star:354; the name filled from the session menu's label, else session_unnamed: src/view.cpp:9053; ui_text.session_unnamed policy/rules/config.json:577.
- 2.6 Load words: "Archived sessions" src/view.cpp:8424; row "archived {weekday} {day} {month}, {hour12}:{minute} {ampm}" and " · " src/view.cpp:8425; "Loading archived sessions…", "No archived sessions." src/view.cpp:8424-8425; "Loading more…" src/view.cpp:8424; "The server sent no archived sessions." src/frame_host.cpp:3247; "This window has no server to ask for archived sessions." src/frame_host.cpp:1757; "The primary conversation is one session: it has no archived sessions." src/view.cpp:905.
- 2.7 refused settings (R220; draws nothing on screen, named setting reason in log/tool): src/window_app.cpp:749-756, :1619-1647.
- 2.9 /agents words and table: policy/rules/server/conversation.star:78-84 (_AGENTS_WORDS), :85 (_EFFORT_ORDER), :87-97 (_short_model), :105-159 (_agents_table), :171-172 (answer as one notice); chip colour policy/rules/config.json:515-517 (cursor_busy_bright_*), table_highlight_ink in ui_colors.
- 2.20 /load problem line: policy/rules/client/window.star:157.
- 2.21 help rows: /load "Load session" window.star:79; /agents "Show agents" window.star:96; groups window.star:495, :497; key row session_load "Load session" window.star:674.

## 03 Chrome

## 03 Sources (a959ed95)

### 3.1 How a value reaches the window
- window.star:1122-1149 (describe copies groups); window.star:5-24 (`_clock`); window.star:954-955, :1168-1169 (`_titles`, `tab_titles`)
- src/window_app.cpp:914-996 (unknown keys refused), :969 (`hide_on_blur` allowed), :1008 (0 to 4096), :1037-1058 (narrower ranges)
- cmake/ui_defaults.cmake; src/ui_settings.h:15-56 (generated fallbacks)
- src/window_app.h:103-110 (`TabStyle`); src/style.h:85 (`kOverlayOpacity`); `UiClockNames`
- src/main.cpp:2303-2327 (read once at launch)

### 3.2 The whole window, per platform
- src/view.cpp:2247, :2255-2257 (header height); :336-341 (panel top margin, flush top); :2081-2083 (`boardExtent`)
- window.star:901-905 (`_BUILTINS` group order)
- src/view.cpp:2331-2333, :2358 (no tabs: filler and divider); :2296-2297 (flex); :2314-2324 (notch lane scroll)
- src/accounts/registry.cpp:354-362 (`accounts::isName`); src/window_app.cpp:1137-1143 (512-byte title)
- src/view.cpp:2393-2398 (untitled terminal); :1190-1228 (phone title cut)
- src/view.cpp:1038-1228 (phone list and back bar); :1061, :1078, :1185 (Ghost Lg rows, chevron); window.star:977 (focus_prompt false)
- prax lib/ui/src/ui.cpp:1255-1267 (Tab traversal, Enter/Space activate); prax lib/studio/kit/src/kit_choice.cpp:88-103, :121-131 (overflow)

### 3.3 The overlay window
- src/main.cpp:2304-2313 (title, role, transparent, hidden, HDR intent); :301-303 (backdrop); :2326-2327 (accessory); :1770-1779 (`--print-window-config`)
- src/view.cpp:527 (canvas alpha); :9851 (`bg0`); :531-532 (`opaque_history_backdrop`); :547-548 (strip fill)
- src/main.cpp:1088-1097, :412 (`coverScreen`); :398-402 (Wayland); :412-414 (work-area fallback)
- src/platform_mac.mm:498-516 (macOS frame); src/platform.h:67-84 (`prepareOverlayPanel`); src/platform_win.cpp:191; src/platform_linux.cpp:64
- src/main.cpp:420-423, :1349-1366 (show in one step, v1.0.19)
- AGENTS.md:110 (a959ed95) (R002); config.json `overlay_opacity` (R001)

### 3.4 The normal window (`--windowed`)
- src/main.cpp:1627 (`--windowed`); :2307-2311 (role, opaque, centred); :1939 (`view.hide` overlay only); :2326 (accessory overlay only); :2291 (screenshot literal)
- src/window_app.cpp:1053 (window_width/height at least 100)
- src/main.cpp:2304-2322 (no `minExtent`); prax lib/studio/app/include/pr/studio_window.h:126-128; prax app_appkit_window.mm:93-96; app_win32_window.cpp:1071-1080; app_x11_window.cpp:79-82; app_wayland_window.cpp:54-57
- src/scanner_glow.h:247-273 (`scannerFit`, at least one lamp, 2/3rds cap and `+N` overflow pill)

### 3.5 The phone and tablet window
- src/main_ios.cpp:761-763, src/main_android.cpp:851-853 (extent, role, backdrop); src/platform.h:46-50 (scene fills)
- src/main_ios.cpp:428 (safe area); :670 (UIKit idiom); src/idiom.h:1-5, :17, :19-22; src/main_android.cpp:646
- src/device_facts.h:26-31 (`systemShowsClock`); window.star:971-976 (`_phone`)
- src/view.cpp:11081-11089 (tablet edge on prompt); :2173-2174 (first tab margin); src/window_app.cpp:1054 (at most 200); AGENTS.md:350 (R016)
- src/main_ios.cpp:433-435, src/main_android.cpp:648 (`fullWidthMessages`); src/view.cpp:9944-9950 (R073)
- src/main_ios.cpp:390 (new terminal button iOS only)

### 3.6 Canvas, theme and palette
- src/view.cpp:9840-9931 (`windowTheme`); :9845 (Dark); src/terminals.cpp:223 (terminal Dark)
- src/view.cpp:9851-9866 (slot wiring); :9868-9902 (`ui_palette` applied); src/window_app.cpp:886-904 (allowed slots)
- prax lib/studio/kit/src/kit_theme.cpp:25-55 (unset slots; body 11.10)
- src/view.cpp:536-539 (output border); :577-597 (credits and switch bubbles)

### 3.7 The tab strip
- src/view.cpp:2232-2377 (`strips`); :2241 (`show_tabs`); window.star:1139-1140 (fallbacks)
- src/window_app.cpp:847-863 (tab_style ranges); :851 (divider read); :860-862 (tab_height, gap, leading); src/window_app.h:104-107
- src/view.cpp:470-473, :547-548 (strip row); :2285-2299 (groups); :2295 (group caption); :2128-2229 (`strip`)
- src/view.cpp:2190-2197 (tab roles, inks); :2170 (tab height); :2054-2070, :2178-2187 (reserve width); :2173-2174 (margins)
- src/view.cpp:2300-2305 (the "+"); :464-468, :544-545, :2358-2375 (divider and top rule); :8132 (terminal room)
- prax lib/studio/kit/src/kit_choice.cpp:105-120 (tab padding, border); kit.cpp:62-65 (hover/press square); kit.cpp:326-334, ui.cpp:1214-1218 (focus ring)

#### 3.7.2 Tab states
- src/view.cpp:2146-2164 (pill); :1328-1349, :2151-2157 (breath); :8874, src/frame_host.cpp:2932-2933 (key selection); src/view.cpp:2379-2393 (`keepFocusOnTheActiveTab`); :2130-2140, :8116-8123 (drag); :2086-2087, :2204-2228 (press)
- src/view.cpp:8140-8149 (`sounds.tab`); :8135-8138 (dashboard home)

#### 3.7.3 Keys of the tab strip
- src/view.cpp:2097-2101 (dashboard number home); src/style.h:97-100 (Command is Alt on a PC); src/view.cpp:10701-10725 (session menu by click)

#### 3.7.4 Notch lanes
- src/platform_mac.mm:420-443 (`displayNotch`); src/main.cpp:984; src/view.cpp:8478-8484 (`ui.notch`); :2247-2283, :2325-2330 (lanes); :2258-2262 (below the notch); :2314-2324 (scroll into view)

#### 3.7.5 Tab labels
- src/view.cpp:8497-8506 (kind, label sent); window.star:954-955 (`_titles`), :1168-1169; src/view.cpp:2176-2177; :2393-2398; src/model.h:109-118
- AGENTS.md@main:358 (R142)

### 3.8 The clock
- src/main.cpp:1066 (tick); :1168-1171, :979; src/window_clock.h:11-24
- src/view.cpp:8485-8495 (`ui.clock`); window.star:5-24 (`_clock`); src/window_app.cpp:1061-1088 (names and `clock_text` limits)
- src/view.cpp:2331-2355 (look); :2334 (Meta); AGENTS.md:348 (R014)

### 3.9 Corners
- src/view.cpp:2157 (pill radius); :540-541 (panel radius, square when flush); :470-473, :547-548 (strip row); :464-468, :2357-2375 (divider)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (unused radius); kit.cpp:50-65 (square looks); src/platform_mac.mm:515

### 3.10 Text scale
- src/ui_settings.h:17-20; src/main.cpp:1942; src/main_ios.cpp:521; src/tab_order.h:155; src/window_app.cpp:1042-1058; src/view.cpp:10020

### 3.11 Faces and text roles
- src/main.cpp:2281 (default family); src/view.cpp:9846-9847, :10019 (ui_fonts)
- src/view.cpp:9904-9930 (roles); :174-176 (reused slots); :3787-3788, :4087-4088 (code strong); :6969, :7227 (bold_weight); :9926 (Strong weight); :893-896 (tones)
- prax kit_theme.cpp:91-119, :201-202; font_coretext.cpp:81-84, :107-117; font_directwrite.cpp:129-132; font_fontconfig.cpp:33-36; font_android.cpp:92-95
- Role per element: src/view.cpp:2190, :2295, :2334, :2006, :1638, :1651, :1706, :1850, :1853, :1066, :1108, :1166, :2556, :2597, :6481, :4888, :5214, :5256, :5341, :5693, :4303, :7167, :7512, :7692, :7924, :8057, :9187, :9808; src/chat_markdown.cpp:66

### 3.12 Type metrics and other ui_style keys
- config.json ui_style; src/window_app.cpp:1041 (at least 1); src/view.cpp:6479-6493 (connecting line); :1038-1228 (phone geometry uses `kLinePitch`)
- src/view.cpp:339, :453 (footer_padding); :391-394 (action_width); :536-539 (output border); :9964, src/window_app.cpp:1037 (dashboard retry)
- src/style.h:18-45 (built-in constants); src/terminals.cpp:426, src/remote_terminals.cpp:57 (terminal base cell); src/style.h:90-109 (Command key)

### 3.13 Glyphs and icons
- src/chat_markdown.cpp:63, :99, :115-123, :168, :173-189; src/view.cpp:4867-4873 (bar stand-in); :4959, :5135 (quote marks)
- src/account_menu.h:178-198 (`ellipsize`); src/view.cpp:5388 (tool cut); :7061-7096 (goal cut); :1226 (phone title); :1115-1122 (voice tail); :4297 (find "+"); :2302 (new terminal); :7479 (secret mask)
- Icons: src/view.cpp:1127, :1135, :1184, :1812, :1870, :2007, :2036, :5330, :8057; prax kit_icon.cpp:31-53, kit_button.cpp:19, :236

## 04 Transcript

## Part 04 sources (a959ed95)

### 4.1 Entries, items and values
- Entry kinds, items: src/view.cpp:2642-2780 (itemsOf)
- `_transcript_style`: policy/rules/client/window.star:44-58
- readTranscriptStyle: src/window_app.cpp:471; refusal of a malformed object :741-744; `person_ink` fallback :739-740
- TranscriptStyle defaults: src/window_app.h:223-349
- quote hooks: policy/rules/client/window.star:1000-1003; src/view.cpp:3583-3609; width range :3605-3606
- Server lines written today: src/sync/hub.cpp:2694, :4231, :4321, :5713 (removed on main by PR #1005 c5f51233, a61c0a16)
- R095 AGENTS.md@main:279; S9 settlements

### 4.2 The column
- Panel: src/view.cpp:333-347, 525-541; flush top :340-342, :541, :5439-5450
- Padding: src/view.cpp:367-371, 276-283; panel off :349-358
- Entry gap, flex end: src/view.cpp:646-652; alignment :672-680; person right margin :377-381
- Order: src/view.cpp:5434-6086; bar out of flow :5961-5984
- Following: src/view.cpp:5466-5470, 2274-2287; virtualisation :5477-5486; pieces src/view.h:259
- Tones: src/view.cpp:893-896; selection opacity :4753; highlights prax lib/layout/src/layout_paint.cpp:2478-2484

### 4.3 Bubble kinds
- Bubble and caption geometry: src/view.cpp:433-449, 563-576

### 4.3.1 The AI's reply
- No decoration, width: src/view.cpp:360-366
- Measure: src/view.cpp:3249-3271; character estimate src/window_app.h:351-355
- seatReply: src/view.cpp:4568-4594
- Orphans: src/reply_orphan.h:82-123 (share :118, spare :122); src/view.cpp:4423, 4757-4779
- Arriving: src/view.cpp:5626-5644; link hold src/chat_markdown.cpp:445-459 (bound :447)
- Joined: src/view.cpp:2686-2698, 5345-5348, 5014-5021; hide-mode continuation :385-389, 2497-2500, 5356-5368
- Empty block: src/view.cpp:4861-4864; long word :5478-5480
- R040 AGENTS.md@main:263; R073 AGENTS.md@main:503; edge rule commit 55d9f86a

### 4.3.2 The person's message
- src/view.cpp:433-441, 5040-5043, 3279-3289; message_inks :4709-4715; sent outline :570-575; pictures :5305-5314
- message_inks stray key: policy/rules/config.json:323 (emptied on main by PR #1005 7bb1eccb)

### 4.3.3 Notice
- src/view.cpp:442-449, 563-576, 4463-4465
- Details: src/view.cpp:2105-2127 (button :2106, :2118-2125, open state :2115)
- Focus returns to the prompt: src/view.cpp:7319-7323; prax lib/studio/kit/src/kit_button.cpp:225
- Email notice: src/view.cpp:5165-5175

### 4.3.4 Problem line
- src/view.cpp:5666-5669, 5937-5944; ends src/frame_host.cpp:2934-2943
- policy_refused: PR #998 (7b8bae13); archive line: PR #944

### 4.3.5 Sign-in caption
- src/view.cpp:5670-5676; ends src/frame_host.cpp:2941; progress captions removed by PR #1005 (7bb1eccb)

### 4.3.6 Cut line
- src/view.cpp:5679-5682, 9012-9048 (separator :10037, cutLine :10046); limit src/view.h:1242; scroll src/view.cpp:5461-5474

### 4.3.7 Account-switch bubble
- src/view.cpp:588-597, 4989-4992; switchLine src/model.h:53-58; always shown src/view.cpp:4127; run src/view.cpp:2730-2748

### 4.3.8 Compaction bubble
- src/view.cpp:598-607, 4980-4988, 5379-5387; validation src/window_app.cpp:592-617; run src/view.cpp:2740-2748
- hideModeKeeps src/view.h:312-314; defaults src/window_app.h:332-345

### 4.3.9 Out-of-credits bubble
- src/view.cpp:5683-5698, 577-587; src/credits_bubble.h:1-26, 45-52

### 4.3.10 Message from another AI
- src/view.cpp:433-441, 4941-4958 (label role :5214), 4798-4801

### 4.3.11 Tool lines and the work group
- Group: src/view.cpp:2707-2714; geometry :480-491, 563-576, 703-708
- work_lines clamp :5091-5094; cut :5074-5085, 5112-5121 (slack :5078, no ellipsis :5119)
- Labels :5096-5108, 156-167; colour :5124-5127; links :5133-5162; chevron :487-489, 5058-5071
- Double-click quotes the group :5052-5055

### 4.3.12 Goal overlay
- src/view.cpp:6982-7090 (place :7001-7007, fill :7025-7041, outline :7023-7037, radius :7038, text :7048-7062, cut :7065-7090, ellipsis :7086)

### 4.4 Markdown
- Parse: src/chat_markdown.cpp:198-208, 122-124; one label src/view.cpp:4767-4770, 4575-4580
- Block gaps: src/view.cpp:717-721, 4641-4654; src/chat_markdown.cpp:360-380
- Headings :48-49; emphasis src/view.cpp:5076-5080; thematic break src/chat_markdown.cpp:99
- Inline code: src/view.cpp:3684-3717, 4799
- Code blocks: src/view.cpp:5089-5150; hanging indent :892
- Quotes: src/view.cpp:3619-3628, 3503-3561, 4695-4704, 4803-4808, 4868
- Lists: src/chat_markdown.cpp:113-125; src/view.cpp:4977-4991, 4893-4895
- Tables: src/view.cpp:3785-3816, 3741-3865 (rules :3991-3993, 3835-3845; header :4058, 3858-3860; cell quote :4077-4080); mobile :4846-4860; alignment src/chat_markdown.cpp:136-140
- Links: src/chat_markdown.cpp:162-171, 234-239; open src/chat_selection.cpp:259, 282-288
- Reply images: src/chat_markdown.cpp:172-189; src/view.cpp:3183-3214, 3014-3027, 1624-1628, 3290-3300, 4665-4672; src/reply_images.h:56
- Sent pictures: src/view.cpp:3545-3582, 1622, 9750-9754; src/view.h:648

### 4.5 Data cards
- Recognition: src/view.cpp:66-76, 4451-4462, 4529-4574; usage box :4861-4864
- Cost report: src/view.cpp:78-122 (words :80, :89, :104-106, :111, :115)
- Grid: src/view.cpp:4772-4824 (footers :4778-4779, title :4815)
- /info: src/chat_markdown.cpp:382-411; src/view.cpp:4596-4687
- /agents: R093 (relayed 2026-12-05); no code in v1.0.19 or origin/main
- /name: R143, R144; origin/main policy/rules/server/conversation.star:206; none in v1.0.19

### 4.6 Visibility and hide mode
- Always out: src/view.cpp:4127-4129; src/window_app.h:262-267; limits src/window_app.cpp:507-515
- Hide mode: src/view.cpp:2485-2515; file src/tab_order.cpp:616-663 (header :193, default :645)
- Kinds: src/window_app.h:274-288; src/view.h:312-314
- Peer talk: src/view.cpp:2672-2685, 5360-5364; src/peer_talk.h:1-30; question src/sync/attention.h:50-52

### 4.7 Find: what matches
- Opens on AI tabs: src/view.cpp:4327-4338
- Units: src/view.cpp:4143-4171 (peer ignored :4143-4146, tool raw :4156-4159)
- Matching: src/transcript_find.cpp:9, 25-46, 139-167; limits src/transcript_find.h:40-41
- Frames: src/view.cpp:4310-4323; src/view.h:304
- Showing: src/view.cpp:4216-4256, 5296-5324 (fraction :5591)
- Rule: AGENTS.md:167; docs/policy.md:787

### 4.8 Whole-window lone lines
- src/view.cpp:9152-9175, 981-984, 2371-2416, 5183-5189; second line :9162
- Quiet-link status: src/sync/client.h:29-34; removed by PR #1005 (7bb1eccb)

### 4.9 Platforms
- src/view.cpp:9943-9952; src/main_ios.cpp:435; src/main_android.cpp:648; src/chat_selection.h:75

### 4.10 Keys
- policy/rules/client/window.star:275, 798-799, 1014-1020, 1051-1055; policy/rules/config.json:26-29
- Selection steps AI blocks only: src/view.cpp:8785, 7835-7837
- Double-click quote: src/chat_selection.cpp:260-282
- Top/bottom keys on main: window.star@main:568-570 (PR #941)

### 4.11 Values
- policy/rules/config.json:30, 230-352 (transcript_style), 353-  (ui_style)
- C++ defaults: src/window_app.h:223-349 (reply_width :306, markdown :346, conversation_panel :347, link/read_path/code ink :229, sent_outline_ink :259, goal_fill :253)
- reply_measure: policy/rules/client/window.star:56
- Retired keys: src/window_app.cpp:494-501, 537-539

### Later additions (indexed to a959ed95)
- 4.3.2, 5.4 person headings (R226, #1032): src/chat_markdown.cpp:213 (`chatAsPrompt`); src/window_app.cpp:536-542 (parse, refusal of a bad value), :1387; src/window_app.h:301; src/view.cpp:4838; policy/rules/config.json:347 (`person_headings` "as_prompt"); docs/policy.md:829
- 4.3.3 Details open state per session: src/view.h:951 (`details` in `SessionOutput`); src/view.cpp:2424-2469
- 4.3.9 Grok out of credits (R225, #1037): drivers/rpc/nexus_rpc/driver.py:1127 (`ask_reset`), :1145-1162 (`grok_refused`), :1575; drivers/rpc/nexus_rpc/backends.py:628-649 (`grok_quota`: `creditUsagePercent`, `on_demand_enabled`)
- 4.4.6 table corners and highlighted cell (R223, #1033): src/view.cpp:4062-4068 (corner cells), :4093-4109 (chip); src/chat_markdown.h:20-32 (`ChatCell::highlight`); policy/rules/config.json:480-482 (`table_corner_radius` 8, `table_highlight_radius` 6, `table_highlight_padding` 6), :555 (`table_highlight_ink`), :515-517 (`cursor_busy_bright_*`); docs/ui-configuration.md:307-308, :378
- 4.5.4 /agents (R223, #1033): policy/rules/server/conversation.star:78-172 (`_AGENTS_WORDS`, `_EFFORT_ORDER`, `_short_model`, `_agents_table`, the command); drivers/rpc/nexus_rpc/backends.py:759, :791 (Codex model and effort), :1052-1073 (Grok `subagent_spawned`); drivers/claude/src/driver.ts (Agent call `model`); AGENTS.md:264 (per-harness table); docs/driver-protocol.md (`child-agents` `models`, `efforts`)

## 05 Prompt entry

### 5.1 What it feels like
- Cue on the press, sending shown at once: src/frame_host.cpp:2138-2156; pressed look src/frame_host.cpp:1212-1231
- Enter follows the end: src/view.cpp:6150, :5468-5476
- Large paste off the frame thread: src/frame_host.cpp:3165-3171
- Once per press: src/view.cpp:1283-1289
- A cut send or failed upload returns to the held bubble: src/frame_host.cpp:612-624, :632-641
- Held bubble motion: src/view.cpp:6086

### 5.2 Layout and balance
- Footer padding (`Part::Footer`): src/view.cpp:451-454
- Panel and prompt widths: src/view.cpp:336-344, :455-463; tray :1797
- Panel padding (`Part::Conversation`): src/view.cpp:367-370; `leftEdgeInset` :276-278; `caretInset` :280-283
- Person entry right inset (`Part::Entry`): src/view.cpp:376-381
- Caret drawn moved down by caret_offset_y: src/view.cpp:6568-6569
- Pinned state row: src/view.cpp:5904-5984 (above :5904, :5958; below :5905, :5978)
- Person bubble width budget uses the room below: src/view.cpp:3296
- Bubble order at the foot: src/view.cpp:6086; column gap `Part::Column` :646-652
- Transcript flex-grow: src/view.cpp:635-641
- Desktop widths: src/view.cpp:9939-9953; tablet `promptWidthFor` src/view.cpp:11085-11089; src/main_ios.cpp:435; src/main_android.cpp:648
- Phone focus: policy/rules/client/window.star:977; microphone `promptMic` src/view.cpp:1865-1880; no key bound window.star:957-980
- No minimum window size: src/main.cpp:2304-2322
- Prompt height default: src/style.h:18, :31; src/window_app.h:118; read src/window_app.cpp:1097; caret_height, caret_offset_y policy/rules/config.json:131, :134

### 5.3 The prompt box
- Decoration (`Part::Prompt`): src/view.cpp:609-616; flex :685-690; padding :459-460
- Frameless text area: src/view.cpp:1885-1897
- `oneLineArea`, `promptPadY`: src/view.cpp:253-261
- Wrapping: src/view.cpp:5478-5480; `promptRows` :6111-6123; `quoteAreaHeight` :6093-6104
- `kPromptBytes`: src/view.h:1242; server limit src/frame_host.cpp:32; cut src/view.cpp:10065-10068, src/frame_host.cpp:3178-3199
- Combined limit: src/view.cpp:6353-6357
- Focus: src/view.cpp:7319-7323; `focus_prompt` window.star:977
- Values: policy/rules/config.json:125-142, :462; src/style.h:31-35; text_peak use src/view.cpp:7282, :7376

### 5.4 Typing
- No undo: prax lib/ui/src/ui_text_edit.cpp:369-374 (see 11-sources 11.1)
- Faces: src/view.cpp:6615-6618, :7164-7171; restyle round `promptRestyleRound` :6758-6763
- Styled span cap `kPromptStyledSpans`: src/view.cpp:6647-6666; Markdown off `promptMarkdown` :6859-6905; code highlight past the cap :6896-6898
- Hidden markers `hiddenLook`: src/view.cpp:3667-3678; just-typed exception `view.promptSettled` :6682-6691
- Caret `promptCaret`: src/view.cpp:6500-6592 (shown :6510-6516; hidden marker edge :6529-6547; thin caret :6556-6567); `segmentSize` src/window_app.h:124-127; left edge :346-349; caret_height cap src/window_app.cpp:1103
- Caret light `promptLamp`: src/view.cpp:6466-6473; `PipPulse::opposite` src/scanner_glow.h:232-235; `scannerClock` src/view.cpp:6445-6450; animation off src/view.cpp:1321-1326
- Prompt pulse `promptPulseGain`: src/view.cpp:6420-6435; users :7191, :6497; `_prompt_style` window.star:26-42
- Selection: src/view.cpp:7187-7194; `prompt_style.selection` users :3188, :4600, :9866; `snapPromptOffset` :7358-7369; `prompt_selection_shortcuts` window.star:1030-1032
- Quotes: `quoteIntoPrompt` src/view.cpp:10159; `promptQuoteBars` :6786; copy as Markdown :7141-7156
- Paste: `readClipboard` src/main.cpp:740-746; src/frame_host.cpp:3165-3199; `pastePreviewBytes` src/frame_host.h:289
- Attachments sent: src/frame_host.cpp:2107-2120; remove newest src/view.cpp:7117-7123
- Draft keeping: caret to end src/view.cpp:7398-7410; `Mirror::swapDraft` src/sync/mirror.cpp:132-139; held stays `Mirror::restart` :89-129, :514; `ComposerKeeper` src/tab_order.h:343-380; writer src/frame_host.cpp:101; `kKeptJoin` src/tab_order.h:235, src/tab_order.cpp:1007-1012

### 5.5 The bubbles above the prompt
- Shape `Part::PendingBubble`, `Part::PersonBubble`: src/view.cpp:433-439, :563-575
- Held outline `paintBubbleOutline`: src/view.cpp:898-942; march :935, :6086; breath :6086
- Held join `Model::hold_draft`: src/model.cpp:135-142; restore `Model::restore_held` :150-154
- Pending values: src/window_app.h:237-238; policy/rules/config.json:346, :475-476
- Sending: src/frame_host.cpp:723-727, :2156-2159; no sending bubble for commands :2140-2150
- Sent and unread mirror: src/sync/mirror.cpp:611-633; drawn src/view.cpp:6086
- Silent echo `blipped_`: src/frame_host.cpp:707-719
- Person flash: src/view.cpp:6378, :6406-6408
- Refusals `sendRefused`: src/frame_host.cpp:1190-1207; caption src/view.cpp:5664-5666; cleared at next key src/frame_host.cpp:2934-2943; sentences built at :2103, :2248

### 5.6 Balancing a person's bubble
- `balanceSentBubble`: src/view.cpp:3499-3508, called :5312, :6086, :6086, :6086
- `balancedSentMaxWidth`, `measureBalancedWidth`: src/view.cpp:3312-3497; `personRoom` :3293-3298
- Constants: long run :3208; narrowest :3247; stride :3249; tries :3250; allowance :3262; weight :3263; step :3269; spare :3274; cache :3116

### 5.7 Keys in the prompt
- Policy `prompt_key`: policy/rules/client/window.star:1349-1466 (window commands :1358-1418; cosmetic and real nudge :1432-1439; hold rules :1441-1462; hold_on_enter off :1463-1466)
- C++ `promptKey`: src/view.cpp:6148-6408 (nudge :6190-6199, :6263-6273; hold :6358-6361; release :6362-6383; full send :6385-6386; commands :6387-6404; working state :6177-6180; held counts attachments :6185)
- Keys routed: src/view.cpp:7124-7128, :7390-7396; IME :7390, :8112-8122
- `clear_composer`: window.star:1310-1312; src/view.cpp:8840-8854
- Command-Escape: window.star:865; src/view.cpp:9030-9032; src/frame_host.cpp:2215-2223
- Tab completion: window.star:1243-1260
- Escape: src/frame_host.cpp:2958-2970; src/view.cpp:10944-10975, :8108-8123
- Session menu keys: src/frame_host.cpp:2946-2949; src/view.cpp:10596-10692
- Disconnected: src/frame_host.cpp:2985-2988
- Same frame: prax lib/ui/src/ui.cpp:2943-2972, :2360-2362; lib/studio/app/src/studio_window.cpp:479
- No Starlark on typing: src/window_app.cpp:1542-1548
- hold_on_enter help rows: window.star:628-634, :791-798
- Prompt history (main): origin/main window.star:773-775; config.json@main:661-662, :898-899; `routePromptHistory` src/view.cpp@main
- Values: policy/rules/config.json:101, :673-680

### 5.8 Queue and steering
- Queue action with hold_on_enter: src/view.cpp:6374; src/frame_host.cpp:2109-2116
- Server queue: src/sync/hub.cpp:2622-2623, :2701-2702; src/server/drivers.cpp:1345; idle start src/sync/hub.h:301-303
- Steer: src/server/drivers.cpp:1289-1293; take_queue policy/rules/server.star:53-61
- `take_queue.join`: policy/rules/config.json:89

### 5.9 Sounds
- `sounds.hold` src/view.cpp:6359; `sounds.send` :6371-6372, :6388-6394; `sounds.nudge` :6196-6197; `sounds.discard` :8848-8849; copy cue :7150
- No cue: src/view.cpp:6388-6394; src/frame_host.cpp:707-719

### Later additions (indexed to a959ed95)
- 5.4 drafts kept (memory only for sessions not shown): src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360
- 5.4 paste as quote (R218, #1039): src/frame_host.cpp:3166-3177 (large paste first, then `pasteAsQuote`); src/frame_host.h:289 (`pastePreviewBytes` 4096); src/view.cpp:10200-10209 (`pasteAsQuote`: AI tab, flag, leading `>`, blank), :10159-10186 (`quoteIntoPrompt`, cut to room), :9757-9758 (text drop); src/main.cpp:875-879 (`dropText`); policy/rules/config.json:710 (`paste_as_quote` true); docs/ui-configuration.md (ui_flags)

## 06 Knight rider bar

### 6.1 What it feels like
- src/scanner_glow.h:33-36, :141-145, :173-174, :232-234 (ease, phantom flashes, nudge, caret)
- src/cursor.h:34 (Lost outline)

### 6.2 Where the bar stands
- src/view.cpp:276-278 (`leftEdgeInset`)
- src/view.cpp:280-283 (`caretInset`), :5904-5960 (`above`, the row's top), :5905, :5978 (`below`, the pinned row's bottom)
- src/view.cpp:6568-6569 (caret moved down by `caret_offset_y`)
- src/window_app.h:124-127 (`segmentSize`); src/view.cpp:492-496 (cell size)
- src/view.cpp:497-503 (red cell by `cursor_gap`)
- src/view.cpp:5962-5984 (pinned row beside the person's bubbles), :5964 (glow room), :5971-5980 (left edge out by the glow room)
- src/style.h:18, :31; src/window_app.h:118; src/window_app.cpp:1097 (`prompt_style.height` 81.2)
- config.json:131, :134 (`caret_height`, `caret_offset_y`); config.json:441 (`cursor_gap`)

### 6.3 The states
- src/sync/client.cpp:40-69 (`cursorFrom`, `withCredits`); src/sync/client.cpp:32-34 (`linkLost`); src/sync/client.h:30 (`kQuietMs`)
- src/frame_host.cpp:1212-1231 (`cursorShown`, the pressed look); :2250-2303 (Command-N)
- src/cursor.cpp:5-15 (`cursorLook`); src/cursor.h:35 (`kLostOutlinePoints`)
- src/server/supervisor.cpp:696-708 (`Supervisor::activity`), :731-744 (`shownActivity`); src/server/supervisor.h:576 (`activeAgents`)
- src/view.cpp:5866 (count at least 1); :808 (`scanner_ink` fallback); :813 (activity 0 is the prompt fill)
- src/view.cpp:6080-6085 (red cell and glow); :949-965 (`paintLostOutline`), :6017-6038; :5851-5859 (Lost resets the row)
- src/view.cpp:756-782 (`cursorFill`; credits check now shows blue working strip per R236)
- src/window_app.h:308 (`scannerInk`)
- config.json:487-488, :524-526 (cursor glow, Down colour)
- models/PressedLook.tla (`PressedIsNeverGrey`, `PendingIsActive` on main); models/Supervisor.tla (`BrokenNeverBusy` on main)

### 6.4 The sweep
- src/scanner_glow.h:247-273 (`scannerFit` lamp count and `+N` overflow pill), src/view.cpp:6078
- src/scanner_glow.h:50-52 (`motionStep`), :66-99 (`spanFromNextCycle`, `ScannerSweep::span`), :102-106 (`head`), :109-135 (`lights`, afterglow), :112-115 (Gaussian), :119, :121 (step, horizon)
- src/scanner_glow.h:146-170 (`ScannerCount`); src/view.cpp:5998-6002 (spans per cycle)
- src/scanner_glow.h:228-235 (`PipPulse::light`, `opposite`); src/view.cpp:6045-6047
- src/view.h:910-965 (`View::scanners`); src/view.cpp:5778-5805 (tabs not shown followed)
- src/window_app.cpp:412-428 (`readCurve`), :503-504 (motion names), :692-708 (`transcript_style` ranges)
- src/window_app.h:312-314 (C++ defaults); window.star:44-57 (`_transcript_style`, curve and motion)
- config.json:356, :478-483 (`scanner_count_hold`, `scanner_spread`, `scanner_decay_seconds`)
- docs/policy.md:1434-1435 (a curve with a hold)
- prax-resolutions 06 item 4 (caption tone, for the v1.0.19 difference)

### 6.5 The lamp: glow and bloom
- src/view.cpp:806-820 (`scannerLamp`), :810-811 (curves), :812-817 (linear light)
- src/view.cpp:850-860 (`lampGlow`), :856 (rim)
- src/view.cpp:1354-1360 (`glowShadows`), :1355 (quantum), :1357-1358 (halo, bloom)
- src/view.cpp:5985, :6054 (HDR peak), :6067 (stacking level)
- config.json:477, :484-486 (dim gain, glow radius and strength, core)
- prax app_appkit_display.mm:78-79, app_uikit.mm:95-101, app_win32_display.cpp:200-210, app_display.cpp:26, app_android.cpp:221 (headroom per platform)
- prax layout_paint.cpp:1058, draw_lower.cpp:1570-1601 (shadow sigma, reach, corners)

### 6.6 Transitions
- src/view.cpp:5778-6086 (the scanner block), :5860 (no touch under red), :5863-5869, :5878-5897 (start, spread, fold, snap), :5990-5994 (frozen sweep and nudge origin), :6009 (activity fade)
- src/scanner_glow.h:170-244 (`ScannerNudge::origin`)
- src/view.h:968-973 (`nudgeScanner` clears the spans)
- src/view.cpp:6445-6450 (`scannerClock`, the caret's clock)

### 6.7 The nudge
- window.star:1432-1458 (`prompt_key` plans)
- src/view.cpp:6175-6180 (`serverCursor`, working for the keys), :6191-6199 (sound and `nudgeScanner` on the press)
- src/scanner_glow.h:181-207 (`ScannerNudge`), :189-191 (fade curve), :211-216 (`nudgedLights`)
- src/view.cpp:5990-5994, :6049 (nudge applied), :6454-6458 (`scannerNudge` from the settings)
- src/view.cpp:1283-1289 (`uiKey`, repeats dropped)
- config.json:353-355 (nudge values)

### 6.8 Feedback without poking
- src/view.cpp:6191-6199, :6369-6371, :6390-6397 (sounds on the press)
- src/frame_host.cpp:2234-2248 (`takeQueue`, `blipped_`, `takes_`)
- src/sync/hub.cpp:557-569 (`Hub::takeQueueAction`)
- src/view.cpp:6175-6177 (`serverCursor`); :7124-7128 (repeats dropped)
- src/frame_host.cpp:1212-1231 (pressed look)

### 6.9 Reduced motion
- src/view.cpp:1321-1326 (`idleAnimation`), :5996, :6008 (still head), :6454-6458 (no flash under reduced motion), :6466-6469 (caret held lit)

### 6.10 Many agents, narrow windows, platforms
- src/scanner_glow.h:252-273 (`scannerFit` room and pitch)
- config.json:142, :432, :450 (`prompt_style.width`, `bubble_padding_x`, `tablet_edge`)

### 6.11 Session lights
- src/view.cpp:7863-7914 (`sessionDropMenu`), :7864-7865 (size, column), :7911-7912 (colour at the top breath), :767, :769 (working, lost colours)
- src/frame_host.cpp:1703-1718 (`sessionList`, the shown row takes the tab's cursor)
- src/cursor.h:39 (`kBreathLevels`)
- config.json:512-529 (cursor colours)
- window.star:1123, :1135; cmake/ui_defaults.cmake; src/ui_settings.h:14-16; src/window_app.cpp:1049-1052 (how the values reach the window)

### 6.12 Keys
- src/view.cpp:7124-7128 (repeats); window.star:1432-1458

### Later additions (indexed to a959ed95)
- 6.2, 6.4 bar per session (R216, #1029): src/view.h:914-942 (`kSessionScanner`, `scanners`, `tabSession`, `sessionScanners`, `scannerKey`, `scannerOf`); src/view.cpp:5788-5853 (following every live session, Command-N's page strip taken on, archived dropped); AGENTS.md:266
- 6.4 full-width row, no caption (#1026): src/scanner_glow.h:252 (`scannerFit`); src/view.cpp:5906-5944

## 07 Cards, menus and bars

## 07 Sources (a959ed95)

Paths: view.cpp = src/view.cpp; frame_host.cpp = src/frame_host.cpp; window.star = policy/rules/client/window.star;
accounts.star = policy/rules/client/accounts.star; config.json = policy/rules/config.json.

### 7.1 Where a card stands
- centreOverWholeWindow view.cpp:9090; popupLayer view.cpp:9124-9136; popupShown view.cpp:9140
- modalLayer / modalCard / selectionCard view.cpp:8190, :8238, :8321; ui_flags.mobile_top_dialogs read at src/main_ios.cpp:436, src/main_android.cpp:649
- kPopupKinds src/view.h:412-414; kModalKinds src/view.h:1217-1218; "modal" kind view.h@main:1077-1078
- policy modal modalCard src/view.cpp@main; _modals window.star@main:235-278

### 7.2 Look, dim and outline
- card look view.cpp:417-425, :550-554; Display role view.cpp:9917 (also :1638, :1706, :7692, :9187)
- dim view.cpp:9124-9136; dimDialogBackdrop view.cpp:1553-1564; help.dim view.cpp:9582-9590
- modalOutline view.cpp:1494-1534 (colour source :1499-1507)
- Prax dialog square: prax kit_theme.h:262-263; kit_menu.cpp:494-510, :867-885 (11.4, 11.5)

### 7.3 Escape, and what a card lets through
- FrameHost::route frame_host.cpp:2931; lock frame_host.cpp:2696-2711, :2946; session menu :2952; dismissModal
  frame_host.cpp:2957-2967, view.cpp:10944-10975 (cue :10948); openModal order view.cpp:10931-10941
- Disconnected pass-through frame_host.cpp:2790-2812, :2795; nothing open view.cpp:8116-8120
- selector input view.cpp:7582-7585, frame_host.cpp:3036-3069; ask/vault frame_host.cpp:3033-3035, view.cpp:7570-7573;
  Prax dialogs frame_host.cpp:3014-3015
- Prax press outside: prax kit_menu.cpp:177-183, :826-831; ui.cpp:1550-1551

### 7.4 Shared values
- readMessageCard src/window_app.cpp:446; C++ struct src/window_app.h:206-221; window.star:1134; accounts.star:8-18
- config.json message_card, ui_style, transcript_style blocks

### 7.5 Disconnected card
- disconnectedCard view.cpp:9179-9187; disconnectedHolds src/view.h:1190
- linkLost src/sync/client.cpp:32-34; kQuietMs src/sync/client.h:30; status line client.h:28-33
- kDisconnectedGraceMs src/sync/disconnected.h:23 (DisconnectNotice :5-23; disconnected.cpp:6-20); heardOnce
  frame_host.cpp:2339; Enter under the card frame_host.cpp:2985-2988

### 7.6 Lock card
- lockScreen view.cpp:7659, keys :7700-7702; lockScreenTakes frame_host.cpp:2696-2711 (:2705-2707)
- iOS triggers src/main_ios.cpp:22-26; --locked src/main.cpp:21, :248; words src/client_lock.h:98-111; kLockInput
  client_lock.h:99-103
- lock_idle_minutes window.star:1009; kLockIdleMinutesDefault src/window_app.h:138

### 7.7 Ask card
- askCard view.cpp:7496; secretDialog view.cpp:7432; selectors go view.cpp:1687-1694; selectorModalCard view.cpp:1571
- askLine view.cpp:10904-10907; askPill view.cpp:7531-7552; paste gives view.cpp:7514-7526; askValue view.cpp:10909-10918
- give cue modalCue view.cpp@main (#996)

### 7.8 Vault pages
- secretDialog view.cpp:7432-7480 (title :7455; keys :7467-7468; mask/reveal :7476-7480); /secrets not in help
  window.star:112

### 7.9 Server dialog
- serverDialog view.cpp:8438-8464 (square :8452); AskedServer src/main_ios.cpp:156, src/main_android.cpp:477;
  change_server view.cpp:9813; field cut kFieldChrome @main (#979)

### 7.10 Policy modals
- window.star@main:235-278 (_MODAL_DEFAULTS, _modals), :1103-1109 (Command-W), :1018; config.json@main ui_flags
  archive_clean_session_without_asking; sounds.modal_open, session_close config.json@main:156-185
- /logout modal `modalCard` src/view.cpp:8388; /logout window.star:1407-1409,
  view.cpp:6226-6230

### 7.11 Account picker
- accountSelector view.cpp:1587-1681 (height cap :1593-1603; rows :1613-1681; roles :1651; focus :1673-1679);
  Part::SelectorCard view.cpp:417-430; SelectorBackground :409-416
- accounts.star:25-45 (signed-out), :64-67 (keys, reveal); window.star:1119-1120, :1287-1289
- picks frame_host.cpp:1840-1850 (sign_in_on_select), view.cpp:1432, :1440-1469; arrows frame_host.cpp:2991-3012
- /account <name> view.cpp:8904-8934; /select rename window.star@main:79-106, :1107-1111, :1144-1148
- accountPanel view.cpp:1687-1721 (not vanilla)

### 7.12 Accounts dialog
- accountDialog view.cpp:8001-8057 (rows :8057-8057; cut :8057-8057; switch cue :8057); accountMenuRows
  src/account_menu.h:61; kCardChrome @main (#976)

### 7.13 Limit offer
- limitPanel view.cpp:1236-1277; window.star:1083-1113

### 7.14 Help sheet
- helpSheet view.cpp:9574-9675 (layer :9582-9590; card :9595-9614; rule :9449; close gap :9649; version size :9675);
  fit view.cpp:9288-9297; helpInput view.cpp:10998-11065 (keys :11014-11031)
- _help_sheet window.star:467-555, :751, :789-816; rows :125-155, :609-749; _pc_keys :439
- help_sheet.cpp:120 (read), :275 (helpType), :298-305, :312, :346, :375-381, :437; fallbacks help_sheet.h:49-67

### 7.15 The drop menus' shared look
- layoutAccountMenu src/account_menu.h:160-178 (gap :164); kMinRowHeight account_menu.h:139; AccountMenuStyle
  :116-128; placeFixed view.cpp:7718; placeRow view.cpp:7817-7842; text inset view.cpp:7870-7872; role view.cpp:175,
  :7301-7302; ellipsize account_menu.h:180

### 7.16 Session menu
- sessionDropMenu view.cpp:7850-7914 (light :7864-7865, :7911-7912; closes :7856-7860); routeSessionMenu
  view.cpp:10453-10699 (keys :10593-10699); opening view.cpp:10701-10731; pointer :10750; frame_host.cpp:2946-2952
- sessionRows src/sync/tab_sessions.h:57-79 (kSessionLabelChars :78)
- @main: window.star@main:720-760, :1181; view.cpp@main:9679, :9845, :9881 (cues)

### 7.17 Load
- R152 only; PR #986 unmerged

### 7.18 Account menu (touch)
- accountDropMenu view.cpp:7949-7989; routeAccountMenu view.cpp:10775-10850 (double tap :10791; open cue :10815; switch
  :9508); addKeyRows view.cpp:10431; kTouchMenuKeys src/touch_keys.h:25-33; phone anchor view.cpp:1175
- accountDropdown view.cpp:1994-2023 (not vanilla)

### 7.19 Model and effort pickers
- window.star:1184-1236; selectorAction view.cpp:1390-1469

### 7.20 Phone list and back bar
- phoneMenu view.cpp:1012-1094 (gap :1038, padding :1039, rows :1063, :1080, none :1045-1047); phoneBack
  view.cpp:1144-1192 (room :1145-1146); _phone window.star:966-980; FingerScroll frame_host.cpp:2830; kLinePitch
  src/style.h:25; tab cue view.cpp:8146

### 7.21 Find bar
- findBar view.cpp:4263-4337 (gap :4267, padding :4268, field :4277, refreshFind :4315); window.star:1317-1325;
  kMaxMatches src/transcript_find.h:41; wrap transcript_find.cpp:157-167; closes view.cpp:8623-8624

### 7.22 Terminal key row
- src/remote_terminals.cpp:223-247; RemoteTerminals src/main_ios.cpp:386

### 7.23 Attachment tray
- attachmentStrip view.cpp:1773-1846 (corners :1790, glyph :1841-1846); remove view.cpp:7121

### 7.24 Voice
- menuTalk view.cpp:1099-1140 (padding :1104, kTail :1117); promptMic view.cpp:1865-1878; VoiceWindow
  src/main_ios.cpp:675; docs/voice.md

### Later additions (indexed to a959ed95)
- 7.1 popup and modal kinds incl. "archived": src/view.h:412-414, :1217-1218.
- 7.10 modal defaults and declarations: policy/rules/client/window.star:313-360; no buttons (refused): src/window_app.cpp:270-272; card drawn with title and lines only: src/view.cpp:8412-8416; Enter answers (plain Enter, press only): src/frame_host.cpp:2972-2983; Escape and press outside back out: src/view.cpp:10943-10960; cues: src/view.cpp:10350-10376 (modalCue, answerModal); archive's close-cue path: src/frame_host.cpp:1733-1749.
- 7.11, 7.19 choices are the session's own (R224): AGENTS.md "Sessions" (v1.0.23), #1035; FrameHost::setAccount, Hub::set (tests/sync/sync_test.cpp settings_are_the_sessions_own).
- 7.16 opening step and wrap: src/session_menu.h:196-218 (command), :292-298 (wrap), :222-250 (tabStep lights the shown row); ui_flags.session_menu_wrap_sessions true policy/rules/config.json:704; window.star:847-859.
- 7.17 Load: one path for Command-L and /load src/view.cpp:899-919 (`openArchivedSessions`), :6210-6217 (`/load` delivery), :9039-9041 (Command-L); standard selection dialog `accountSelector` src/view.cpp:1587; `choice_kind == "load"` window.star:1191-1245; pages src/frame_host.cpp:3238-3262 (`stepArchived`), :1750-1759 (`askArchived`); load src/frame_host.cpp:1760-1784 (`loadSession`); Escape plays cancel src/view.cpp:10943-10960.

## 08 Indicators, motion, scroll

## 08 Sources (a959ed95)

### 8.1 Rules every animation shares
- idleAnimation: src/view.cpp:1321-1326
- saving power (low power, battery): src/main.cpp:805, :1175
- idle_animations, battery_animation_idle_seconds: policy/rules/config.json:408-409; fallbacks src/window_app.h:246-247; range src/window_app.cpp:667
- glyph birth and person flash read only Reduce Motion: src/view.cpp:3135, :3162, :5270, :6407
- HDR gain clamp and rounding: src/view.cpp:3141, :5277, :6433
- Reduce Motion per platform: prax c99549fe app_win32_window.cpp:141-143 (Windows), app_shared_linux.cpp:248 (Linux), app_android.cpp:223-224 (Android)
- Dashboard key scrolls ignore Reduce Motion: prax html_view.cpp:1428-1431, :1645; nexus glide reads none: src/scroll_glide.cpp (no Reduce Motion reference)

### 8.2 The connecting pulse
- phase Connecting: src/frame_host.cpp:799; starts Connecting src/frame_host.cpp:2000
- placement by panels: window.star:936-952; Status panel src/view.cpp:9803-9806; Dashboard line src/view.cpp:2587-2589
- connectingMessage: src/view.cpp:6479-6495; gain promptPulseGain(true, 1) src/view.cpp:6420-6434, used at :6497
- caret_* keys drive promptPulseGain only (selection fill :6700, Connecting :6024); caret light PipPulse::opposite src/view.cpp:6466-6469 (settlements S2)

### 8.3 Glyph birth
- lightNewText, glyphLight: src/view.cpp:3131-3175; off at peak 1 src/view.cpp:3162-3163
- runs per packet: src/view.cpp:3165-3168; birth spacing and stagger cap :3170-3171; gain :3137-3141; expire :3177-3181
- quoted text not lit: src/view.cpp:5085
- keys: policy/rules/config.json:314-316, :501; ranges src/window_app.cpp:686-688

### 8.4 The person flash
- flash record and gain: src/view.cpp:5268-5279; press sites src/view.cpp:6375-6379, :6405-6408
- keys: policy/rules/config.json:349-350; ranges src/window_app.cpp:690-691

### 8.5 The overlay's show and hide
- carryOut: src/main.cpp:342-433; trace src/main.cpp:1349-1375
- veil and unpaced frame: src/main.cpp:414-424; reveal and open cue src/main.cpp:1355-1369
- opacity in one step: src/main.cpp:422, :1359; ordered out at once src/main.cpp:377; hide path src/main.cpp:356-391
- hotkey during a veiled show hides: src/main.cpp:1242
- AppKit animation off: src/platform_mac.mm:449
- key check 0.5 s: src/main.cpp:294 (kKeyCheckSeconds)
- target (origin/main, #996 21ec30c5): src/toggle_motion.h (kLead :93), src/toggle_motion.cpp:27-30 (ease), src/platform_mac.mm scaleOverlay, policy/rules/config.json:588-590, range src/window_app.cpp:1175-1176; AGENTS.md@main:94 (R006)

### 8.6 macOS transition activity
- prioritizeOverlayTransition: src/platform_mac.mm:259-271 (floor :266, reason and options :262-263); called src/main.cpp:355

### 8.7 How scrolling feels
- touch drag scrolls: AGENTS.md "Phones and tablets" (R015)
- toolkit wheel/trackpad: 11-sources 11.7

### 8.8 The transcript
- no scrollbars, overflow: src/view.cpp:246-248, :330-347
- follow end: src/view.cpp:5469-5470; anchoring src/view.cpp:344-347
- prompt key to end: src/view.cpp:6148-6150, :5468-5476; cutFollow src/view.cpp:10078
- keepScroll, leaveTranscript: src/view.cpp:2401-2480
- hide mode anchor: src/view.cpp:2482-2502, :5511-5541
- keys: window.star:1271-1277; ScrollTranscript src/view.cpp:8825-8839
- scroll_page_fraction: policy/rules/config.json:492

### 8.9 Reveal
- output selection: src/view.cpp:5543-5563, :5644-5648
- find: src/view.cpp:5565-5596 (third :5592), :4256-4258
- picker row: src/view.cpp:2046; selected tab src/view.cpp:2314-2320

### 8.10 The help sheet
- helpInput: src/view.cpp:10997-11037 (keys :11025-11031, page step :11006, notch :11035)
- scrollHelp: src/view.cpp:10980-10994; opens at top src/view.cpp:10894

### 8.11 The Dashboard glide
- GlideScroller: src/scroll_glide.h, src/scroll_glide.cpp (hold :177-195, hide :226-241, pan :249-306, rest :310-340)
- values per frame: src/view.cpp:9962; src/board.cpp:370-377, :581
- scrollEvent: src/board.cpp:1192-1235 (interrupt :1227-1232)
- keyDirection: src/board.cpp:1143-1154; Command-Up/Down as Home/End src/board.cpp:1176-1188
- ui_scroll: policy/rules/config.json:719-728; window.star:1130; src/window_app.cpp:910 (decay range :1036); UiScroll{} src/ui_settings.h:54-59 via cmake/ui_defaults.cmake; constants src/scroll_glide.h:52-66

### 8.12 The phone's list of AIs
- FingerScroll: src/finger_scroll.h (constants :29-35), src/finger_scroll.cpp (compiled ui_scroll :53-54, :194; stop :185)
- wiring: src/frame_host.cpp:2830-2872; drawn src/view.cpp:1012-1042; list window.star:971-997

### 8.13 A finger on Android (TouchPan)
- src/touch_pan.h, src/touch_pan.cpp:13, :101, :134, :153; used src/main_android.cpp:692-697; touchPans src/view.h:1102

### 8.14 Tap slop
- watchTap: src/frame_host.cpp:2741-2772; kTapSlop src/frame_host.cpp:2731
- PromptTap::kSlop: src/soft_keyboard.h:48

## 09 Sound

## 09 Sources (a959ed95)

Paths: view.cpp = src/view.cpp; view.h = src/view.h; frame_host.cpp = src/frame_host.cpp; main.cpp = src/main.cpp;
window_app.* = src/window_app.*; window.star = policy/rules/client/window.star; config.json = policy/rules/config.json.

### 9.0 What nexus sounds like
- slot values config.json:145-278; copy default window_app.h:158
- cue on the press: AGENTS.md@main:180-181 (LOCKED rules 3-5); cut fade and duck src/ui_audio.cpp:125-145
- cancel character AGENTS.md@main:99; close cue AGENTS.md@main:97

### 9.1 How a cue's value reaches the window
- `"sounds": config.get("sounds", {})` window.star:1122
- readSurface window_app.cpp:749-822 (reset :757, slots :815-822); invalid answer window_app.cpp:1215
- field defaults src/ui_audio_cue.h:25-32; policy read before the window runs main.cpp:1898
- @main: readSurface slots and parts window_app.cpp@main:710-765; copyChirp window_app.h@main:138

### 9.2 The cue format
- Chirp defaults src/ui_audio_cue.h:26-28; kChirpMostNotes :34; ranges window_app.cpp:793-805
- gain 0 opens nothing src/ui_audio.cpp:34; packing src/ui_audio_cue.cpp:9-20; length :52
- @main: shape fields and ranges window_app.cpp@main:715-729; parts window_app.cpp@main:733-757;
  kChirpMostParts src/ui_audio_cue.h@main:35; packShape src/ui_audio_cue.cpp@main:24-30; docs/policy.md@main:1391

### 9.3 The synth
- strike src/ui_audio_cue.cpp:102; notes :104-111; partials :114; swell :116-117
- @main: shaped envelope, sweep, noise, end fade src/ui_audio_cue.cpp@main:68-96

### 9.4 The slots
- slots window_app.cpp:815-822; values config.json:145-278 (cancel :146-160, close :161-202, confirm :203-208,
  dialog :153-158, discard :159-164, hold :165-167, nudge :168-175, open :176-181, ready :182-187, send :188-193,
  startup :194-200, step :201-206, tab :207-212); copy window_app.h:158
- @main: config.json@main:134-260 (cancel :135, chick :143, modal_open :156, session_menu_open :165,
  session_close :171, session_new :239, step :254); window_app.h@main:138-144
- rulings R178, R180-R184; tests/window/test_ui_audio_cue.cpp@main cancelLetsGo (cancel length halved, comment :297-298)

### 9.5 The event-to-cue map
- overlay: launch main.cpp:1118-1129; show main.cpp:1367; hide main.cpp:367; windowed main.cpp:1079-1080;
  @main reversed hide main.cpp@main:411, shown-only close :367
- prompt: nudge view.cpp:6191-6200; hold :6358-6360; send :6362-6371, :6385-6399; echo frame_host.cpp:705-721,
  count :1794, take :1914-1915; window commands view.cpp:6344-6347
- tabs: tab cue view.cpp:8139-8148 (@main :8139-8154 skips a gone tab); discard view.cpp:8840-8850;
  ready frame_host.cpp:693-696; Command-W view.cpp:8978-9021; Command-N view.cpp:9034-9038
- @main: chirpClosed view.h@main:504, view.cpp@main:8190, frame_host.cpp@main:1640, :1652; chirpNewSession
  view.h@main:507, frame_host.cpp@main:2097; openModalCard/open_cue view.cpp@main:9516-9521; _modals
  window.star@main:246-278
- copy: frame_host.cpp:3018-3026, :3101-3106; view.cpp:7143-7148, :8809-8822, :967-970
- modals: dismissModal view.cpp:10944-10948; frame_host.cpp:2956-2967; view.cpp:1393-1395, :11020-11021, :11057-11058;
  picker confirm view.cpp:1431-1432; popover confirm frame_host.cpp:1841-1842; account dialog view.cpp:8057-8057;
  dialog cue view.cpp:8164-8168; step view.cpp:1656-1661, :2041-2044; logout modal view.cpp:8388
- @main: modalCue view.cpp@main:9524-9540; accept sites view.cpp@main:6977, :7033, :7469, :7799; AGENTS.md@main:258
- menus: session menu open view.cpp:10702-10729; step :10640-10688, :10746-10750; pick :10572-10585; Escape :10689-10692;
  touch account menu :9441-9474, :9490-9492, :9494-9510; ends src/session_menu.h:174-184
- @main: stepCue view.cpp@main:9645-9647; keyboard open :9681; click open :9883; pick :9750; Escape menu_close :9847;
  touch menu_open :9970; AGENTS.md@main:352-358
- rulings R022, R047, R053, R054, R175, R177, R179-R187

### 9.6 Playing a cue
- View::chirp view.h:545-547; App::play main.cpp:188; UiSounds::play src/ui_sounds.cpp:11, :42-46; clients
  main.cpp:886-887, src/main_ios.cpp:674, src/main_android.cpp:777
- UiAudio::play src/ui_audio.cpp:33-46; newest wins src/ui_audio_session.cpp:5-7; cut fade src/ui_audio.cpp:132;
  duck :121; mono :148-149; stays open :93; worker wait :90; stall src/ui_audio_session.cpp:35-65,
  src/ui_audio_session.h:28-29; refusal log src/ui_audio.cpp:50-65; playback only src/ui_audio_output.h:1-10
- requested format src/ui_audio.cpp:78; returned format :81-83

### 9.7 Platforms
- macOS src/ui_audio_queue.cpp:10-11, src/ui_audio_output.h:3-7; iOS src/platform_ios.mm:31-36, src/main_ios.cpp:673
- Windows src/ui_audio_prax.cpp:1-25; prax audio_windows.cpp:25, :47, :121-133, :156 (11.15)
- Linux src/ui_audio_pcm.h:48-52, src/ui_audio_pcm.cpp:136, :166, src/ui_audio_linux.cpp:26-32
- Android src/ui_audio_aaudio.cpp:47-56, src/ui_audio_aaudio.h:9-13
- output log lines src/ui_audio_queue.cpp:64, src/ui_audio_prax.cpp:25, src/ui_audio_linux.cpp:13,
  src/ui_audio_android.cpp:72; launch on Linux main.cpp:1104-1129

### 9.8 Mute and quiet
- @main NEXUS_SILENT src/ui_audio_output.h@main:36-43, src/ui_audio.cpp@main:27, main.cpp@main:2094
- lock view.h:544-547; hand-over main.cpp:885-887
- /quiet window.star:1364-1365, help row :487; clears draft view.cpp:6344-6347; scope frame_host.cpp:1680-1687,
  src/sound_choices.h:5-10; refusal src/ui_sounds.cpp:32; files src/ui_sounds.cpp:15-25; set before each cue :44;
  quiet closes src/ui_audio_session.cpp:9-12; no home src/ui_sounds.h:28-30

### 9.9 System notification sounds
- notification_sound frame_host.cpp:2452; when active src/notice_look.h:18-21
- macOS src/platform_mac.mm:611; iOS src/platform_ios.mm:146; Linux src/desktop_notify.cpp:414-415;
  Windows src/notice_tray.h:27-30; Android sets no host.notify (src/main_android.cpp)

### Later additions (indexed to a959ed95)
- 9.4 values: policy/rules/config.json sounds (cancel :137-144, modal_open :158-166, session_menu_open :167-172, session_close :173-, select :262-267, tab :268, session_new :241-); menu_open/menu_close slots src/window_app.cpp:818.
- 9.5 archive and clear Enter play select alone: window.star:354-358 (`accept_cue` "select"); src/view.cpp:10350-10376; src/frame_host.cpp:1745-1747. Load uses the selection dialog's cues (`accountSelector` src/view.cpp:1587; cancel on Escape src/view.cpp:10948).

## 10 Keys and behaviour

## 10 Sources (a959ed95)

Paths: window.star = policy/rules/client/window.star; conversation.star = policy/rules/server/conversation.star;
client.star = policy/rules/client.star; config.json = policy/rules/config.json; C++ under src/.

### 10.1 How keys are read
- chord parser window_app.cpp:27-54 (modifier words :27-40); Command/Option by position style.h:91-92, :100-101
- Option by position @main #941 (5ff8dba6) style::kOption
- once per press View::uiKey view.cpp:1283-1289; captureShortcuts view.cpp:7591-7592; repeating_keys window.star:1341
- mac mode edit_keys.h:64-84, editKeyTaken frame_host.cpp:2880-2911, captures first :2893-2901; _ui_keys window.star:452-464
- ui_flags.mac_mode config.json:701; ui_keys.copy/cut config.json:678-679
- refused answers window_app.cpp:950-976; hide_on_blur :967-969; defaults generated cmake/ui_defaults.cmake
- AGENTS.md@main:342-343 (R162, R164); :180 (R175); window.star:1336-1338 (R165, R166)

### 10.2 Keys on every tab
- window event bindings window.star:1010-1029; window_keys window.star:837-866; hide_mode_keys :275; help_keys :404
- tab_navigation :804-807; tab_reorder :808-809; reload_dashboard_keys :212, :810-812; help fallbacks :493, :501
- captured ahead view.cpp:8082-8097; move_tab model.cpp:315-321
- Command-Up/Down, Command-Option-Up/Down window.star@main:737-738, :568-570 (#941, #996); Command-L #986 (open)
- Alt-Shift-= arriving as "=" window.star:435-436; iOS "+" view.cpp:2300-2304, main_ios.cpp:390
- AGENTS.md@main:117, :122, :127, :136, :371

### 10.3 An AI tab: sessions, pickers, accounts
- AI bindings window.star:1030-1042, :1097-1120, :1177-1290; model_effort_keys config.json:22, window.star:270
- account_shortcuts window.star:1037; account_picker_shortcuts config.json:20; account_switch_keys config.json:21
- Tab completion window.star:1243-1260; Enter on /model, /effort :1184-1186; picker drops bindings :1191-1242
- limit_choice_keys window.star:1101-1111; signed-out Escape :1114-1115
- new_session view.cpp:9034-9038, frame_host.cpp:2250-2302, sync/tab_sessions.cpp:19
- close_tab view.cpp:8978-9019; AI group not closable window.star:901-905
- archive_session @main window.star:1402-1404, :430; _SESSION_MENU_PASSES @main :966 (#944, #1003, #996)
- AGENTS.md@main:98, :129, :350-362 (R130, R145-R151); R152 live 2026-12-05

### 10.4 The transcript and find
- transcript_scroll_keys window.star:1271-1277 (help copy :683-685); output_selection_keys config.json:26, window.star:827,
  :1052-1054; copy_message_keys config.json:29, window.star:829
- transcript copy frame_host.cpp:3019-3027, edit_keys.h:90-94; typing drops selection frame_host.cpp:3028
- pointer frame_host.cpp:3099-3130 (drag :3099-3109, double-click :3113-3123, click :3124-3130, link :3108-3109)
- find bindings window.star:1317-1325
- AGENTS.md@main:371 (R167); window.star:737-738

### 10.5 The tab strip by pointer
- click and home view.cpp:8135-8138; tab cue :8140-8146; drag model.cpp:315-321; session menu click view.cpp:10701-10731;
  touch never shows it view.cpp:10453; tablet drag prax kit_choice.cpp:67, :820-823 (11.6)

### 10.6 Terminal tabs
- capture view.cpp:8082-8097; Escape to the shell view.cpp:8108-8111; Command-Escape taken :8106-8107
- terminal keys prax terminal.cpp:1054-1100, :1480-1560; AGENTS.md:129, :155

### 10.7 The sprint tab
- board keys board.cpp:1143-1188 (scroll :1149-1152, Command-Up/Down :1176-1188); page gets unbound keys
  frame_host.cpp:3136-3144; keyboard path prax html_view.cpp:1407-1425; board forward board.cpp:1197-1236

### 10.8 The overlay: keys the system sees
- overlay_hotkey config.json:119-122, window.star:626, :1007; Command-Q platform_mac.mm:287-294; Alt-F4 main.cpp:1298-1304
- Command-Escape forward main.cpp:789-799, key_forward_mac.mm:10-27; Command-H release main.cpp:801-802,
  key_forward_mac.mm:32-48; app menu prax app_appkit.mm:55-68, app_appkit_menu.mm:208-238
- app switcher main.cpp:768-776, :999-1004; help Command-Q macOS only window.star:729-730

### 10.9 Phones and tablets
- touch rows touch_keys.h:24-29, view.cpp:10431-10448; phone rows window.star:985-989; _phone window.star:971-998
- hardware keyboard frame_host.cpp:2743; tap ends editing frame_host.cpp:2741-2786; no Escape hide main.cpp:1938-1939
- first frame main_ios.cpp:435-437, :665, :671; main_android.cpp:647-650, :770; mobile_tap_ends_editing config.json:695
- help close box view.cpp:11039-11061; key row remote_terminals.cpp:243-249

### 10.10 Keys still to build
- link frame_host.cpp:3108-3109; transcript control :3073-3094; Details view.cpp:2114-2122; selection start
  frame_host.cpp:3099-3130; vault reveal view.cpp:7476-7480; change server view.cpp:9813; 00 §0.2.12 list

### 10.11 Who gets a key first
- FrameHost::route frame_host.cpp:2931-3166: notices :2937-2943; lock :2946, :2696-2711, view.cpp:7700-7702; session
  menu :2541, view.cpp:10593-10698; modal Escape :2748-2760, dismissModal view.cpp:10944-10979, openModal :10931-10942;
  help :2560; Disconnected :2384-2417; picker rows :2567-2586; copy :2590-2598; picker :2611-2627
- bindings view.cpp:7567-7609, _bind window.star:897-898; overlay Escape view.cpp:8108-8123
- ui_keys config.json:681-684; dismiss fallback frame_host.cpp:2918
- session menu silent Escape @main (R187); settlements S10

### 10.12 The prompt's focus
- view.cpp:7321-7323; _phone focus_prompt window.star:977; prax ui.cpp:1255-1261

### 10.13 What passes over a modal
- no bindings view.cpp:7572-7574; over selector view.cpp:7582-7585; pointer frame_host.cpp:3036-3063;
  session menu outside session_menu.h:7-14; AGENTS.md:331

### 10.14 The overlay hides by itself
- OverlayRules::observe overlay.cpp:21-32; keyCheck :34-40; Linux switch :46-62, main.cpp:996-997; app switcher
  main.cpp:999-1004; macOS activation platform_mac.mm:187-195; Windows main.cpp:1006-1012; launcher main.cpp:777-786
- hand-off overlay.cpp:68-70, main.cpp:369-383; hide_when_apps_open config.json:91, window.star:1145

### 10.15 Slash commands
- _COMMANDS window.star:191-230; _NEXUS_COMMANDS :232; prompt_commands :1161, :1166; _UNLISTED_COMMANDS :112;
  _REMOVED_COMMANDS :99; _command_problem :141-149
- server commands conversation.star:50-164 (/usage :55-86, /goal :87-93, /compact and /clear :94-97, /info :104-130,
  /model :131-164); _PURCHASE_COMMANDS :42
- /help view.cpp:6201-6217; /account, /select window.star:1285-1289, view.cpp:8904-8944; /logout window.star:1407-1410,
  view.cpp:6226-6236; /secrets view.cpp:6154-6169; /stop window.star:1371-1372; /close :1403-1404;
  /restart :1094-1097, view.cpp:6244-6255; /quit window.star:1377-1378; /quiet :1364-1365; /clear signed out
  window.star:1405-1406, view.cpp:6218-6225; /goal cue view.cpp:6390-6399
- /account and removed @main window.star:125, :176 (#973); /name @main conversation.star:159 (#942)
- R093, R144, R153-R155, R157 (appendix-rulings)

### 10.16 How a typed line is tested
- prompt_key window.star:1349-1466; promptKey view.cpp:6148-6408 (/secrets :6154-6169, /logout :6237-6242,
  /restart :5821-5832, limit :5771-5775)

### 10.17 Window actions
- View::shortcut view.cpp:8751-9056: select_tab :8871-8879, select :2090-2103; move_tab :8881-8887; zoom :8959-8963,
  client.star:4-7; stop src/view.cpp:9030-9032, frame_host.cpp:2211-2222, view.cpp:6256-6265; close_tab :8978-9019;
  open_terminal :7816-7822; hide_mode :7972-7973; help :7975-7978; reload :7979-7984; scroll :7867-7881;
  selection :7826-7840, :7807-7813; copy_message :7851-7866
- double-click frame_host.cpp:3113-3123, quoteIntoPrompt view.cpp:10159-10186; copy selectedReplyParts view.cpp:10105
- close cue @main #996 (R180)

### 10.18 Limits
- frame_host.h:265-268; reply_images.h:56; view.h:648; tab_order.h:187; terminals.cpp:213; remote_terminals.cpp:196;
  native_tabs.cpp:13; terminal_launch.h:53; voice/voice_turn.h:64-65; board.cpp:48; main.cpp:291, :298;
  sync/attention.h:45

### 10.19 Notifications
- sync/attention.h:1-12; viewing main.cpp:2115, frame_host.cpp:2408-2412; stepAttention frame_host.cpp:2407-2456
  (name :2072-2078); click main.cpp:1205-1211; noticeLook notice_look.h:18-21
- config.json:48, :90, :530, :700-703; window.star:1144
- macOS platform_mac.mm:531-626; Linux desktop_notify.cpp:402-423; Windows platform_win.cpp:215-390
- per-session click @main #968 (39209da3)

### 10.20 Launch, the hotkey, hiding and quitting
- launch main.cpp:1079-1142, restart show :1131-1139; overlay event window.star:1006-1007; overlayBinding
  window_app.cpp:1399-1418; re-check main.cpp:1103, :1301-1309; Wayland toggle main.cpp:1105-1117, :1244-1250
- OverlayRules::hotkey overlay.cpp:13-15; portal hotkey_portal.cpp:26, :28, :293
- failure main.cpp:1118-1141, platform_win.cpp:126, platform_linux.cpp:51, platform_mac.mm:257
- hide main.cpp:355-388; quit main.cpp:1885-1886, view.cpp:6338-6343; --windowed main.cpp:191, :1989-1993
- flags config.json:691-699; uses main.cpp:1050, :355, :757, :760, view.cpp:9963, main.cpp:1346

### Later additions (indexed to a959ed95)
- 10.2 Command-L archived_sessions: policy/rules/client/window.star:861-864, bound on an AI tab :1267-1270.
- 10.3 Command-Up/Down opening step and wrap: src/session_menu.h:196-218; load and create one at a time, pending page: src/frame_host.cpp:1760-1784; AGENTS.md "Sessions" (Command-L bullet).
- 10.11 Escape order (help, modal, archived, secret, server, ...): src/view.cpp:10931-10941; key routing order: src/frame_host.cpp:2947-2984.
- 10.15 /load: window.star:221 (_COMMANDS), :1373-1376 (prompt_key); src/policy/host.cpp (Delivery::Load); src/view.cpp:6210-6217. /agents: window.star:197; policy/rules/server/conversation.star:105-172. Per-session /model, /effort, /account: AGENTS.md "Sessions" (v1.0.23), #1035.
- 10.16 order: window.star:1359-1403.

## 11 Toolkit

## Sources for 11-toolkit.md

Prax paths are relative to the pinned Prax tree (`77764d7c`).
nexus paths are `origin/main` (`a959ed95`).

11 (intro): CMakeLists.txt:112-153 (FetchContent prax, c99549fe); lib/studio/kit/src/kit.cpp:460-471 (control heights in kit px); src/view.cpp:9837 (nexus's own scale k).

11.1: lib/text_edit/src/text_edit_command.cpp:196-225 (one key map); :117-130 (Backspace by code point, emoji whole); :132-159 (word after/before); :14-47 (word = UAX 29 segment starting with letter/number/connector; Han/Hiragana runs); :208-211 (Control/Super Home/End; word delete); :215-221 (A/C/X/V with Super or Control); lib/text_edit/src/text_edit_motion.cpp:390-393, :406-407, :484-489; lib/ui/src/ui_text_edit.cpp:311-312 (Up/Down multiline only); :343-351 (password delete; Enter in area); :356-375 (copy/cut/paste; Z/Shift-Z fall to default: no-op); :480-483 (Enter inserts line feed); lib/studio/kit/src/kit_input.cpp:1021-1040 (field history Up/Down); lib/ui/src/ui.cpp:1180-1200, :1262-1265 (unclaimed Page keys scroll); lib/app/backends/appkit/src/app_appkit_window.mm:999-1002, :1053-1056 (Command chords skip interpretKeyEvents; doCommandBySelector no-op: no Emacs keys); lib/app/backends/appkit/src/app_appkit_input.mm:215-226 (Option=Alt, Command=Super); lib/app/backends/win32/src/app_win32_input.cpp:240-253 (Alt=Alt, Win=Super); src/edit_keys.h:17-18, :65-86 (mac mode rewrites); src/frame_host.cpp:2880-2916; src/view.cpp:7126-7128 (submit/queue/force_send captured ahead of the area); src/view.cpp:8799-8807, policy/rules/client/window.star:832 (find bar Enter/Escape).

11.2: lib/ui/src/ui_text_edit.cpp:377-425 (clicks 1/2/3/4, drag by unit, shift-click); lib/text_edit/src/text_edit_command.cpp:164-180 (double click = segment); lib/ui/src/ui_text_edit.cpp:609-617, :673-676 (no auto-scroll timer); lib/ui/src/ui.cpp:1554-1556 (multi-click on same node); lib/app/backends/appkit/src/app_appkit_window.mm:816; lib/app/backends/uikit/src/uikit_view.mm:496; lib/app/backends/win32/src/app_win32_input.cpp:126-129; lib/app/backends/shared/src/app_shared_linux.h:48-49; lib/app/backends/android/src/android_input.h:54-56 (click thresholds); lib/ui/src/ui_text_edit.cpp:430-445, :636-670 (composition as ordinary text, commit, focus loss); lib/ui/src/ui.cpp:1219-1223 (composing keys go to focus only); lib/studio/kit/src/kit_input.cpp:1081 (placeholder hidden); lib/app/backends/appkit/src/app_appkit_window.mm:1038-1045, :1125; src/view.cpp:8112-8125 (nexus checks composing); lib/ui/src/ui_text_edit.cpp:233-244 (paste normalisation), :356-367, :651-655; lib/ui/src/ui.cpp:2901-2909 (async paste); src/view.cpp:7129-7146 (nexus captures paste, quote copy/cut).

11.3: lib/ui/src/ui.cpp:1213-1270 (routeKey: capture, claim, Tab, Enter/Space, scroll; focus visible on non-modifier key); :1544 (pointer press hides focus ring); :1115-1148 (focusStep pre-order, focus scope); :1591-1592 (pointer activation on release inside); lib/ui/src/ui_text_edit.cpp:449-498 (keys the edit claims); lib/studio/kit/src/kit_button.cpp:225; kit_choice.cpp:782, :836; kit_menu.cpp:577; kit_input.cpp (focusable controls); lib/studio/kit/src/kit.cpp:317, :326-334 (ring: 1 px accent outline, offset 1); lib/studio/kit/src/kit_input.cpp:160-165, :407, :458-462 (field border accent when focused); src/view.cpp:7591, :8083-8096 (window shortcuts captured on outermost node); src/view.cpp:7319-7323 (prompt refocused every frame); policy/rules/client/window.star:977 (phone focus_prompt false), :1261 (Tab bound only for completions); src/view.cpp:1061, :1078, :1185 (phone rows, back chevron: Ghost buttons).

11.4: lib/studio/kit/src/kit.cpp:17-19, :47-65, :303-318, :389-397, :445-453 (looks, disabled, hand cursor, fades); lib/studio/kit/src/kit_button.cpp:19-33, :55-84, :228, :236 (sizes, padding, border, label role, nowrap, icon sizes); lib/studio/kit/include/pr/kit_theme.h:255-263 (heights; kPrKitRadius 3 unused); lib/studio/kit/src/kit_icon.cpp:31-53, :88-89; lib/studio/icons/include/pr/studio_icon.h:98-99 (24 grid, stroke 2); src/view.cpp:1061, :1078, :1137, :1185, :1872, :1996, :2106, :2302; src/remote_terminals.cpp:237, :248 (variants nexus uses).

11.5: lib/studio/kit/src/kit_menu.cpp:36-46 (scrim 0.55, inset 120, width 420); :823-859 (prKitModal: Escape, outside press, focus move on open); :867-885 (prKitDialog header, close button first, body); :177-183 (dismissed: press outside portal and trigger); :291-321, :537-556, :540-545 (popover); :331-343, :380-418, :558-612 (menu, item look, arrows only with Closer); :494-510 (card style); lib/ui/src/ui.cpp:2048-2064, :2134-2160 (overlay and cover over whole root; placement); :3320-3326, :1550-1551 (pressed outside by layout ancestry); :665-667 (parentOf is layout parent); src/view.cpp:7945-8034 (account and sign-out dialogs, trigger = Part::Window), :1499-1510 (dimDialogBackdrop), :8190-8325 (modalLayer, modalCard, selectionCard: ui.dialog_width, dialog_inset, dialog_margin 24), :7241-7249 (focus yielded to dialogs), :1960-1991 (account popover, leavesFocus), :1588-1624 (/select rows: Ghost buttons, lit row focused), :8006-8016 (nexus ellipsizes rows); src/frame_host.cpp:2990-3011 (slot picker arrows are nexus's; no window binding while an account dialog is up).

11.6: lib/studio/kit/src/kit_choice.cpp:67, :88-147, :683-765, :802-823, :834-853 (strip, tab, looks, overflow visible, shrink 0, drag threshold 4, drop caret, Left/Right); lib/studio/kit/src/kit.cpp:62-65 (tab looks); lib/ui/src/ui.cpp:1250-1254 (Escape cancels drag), :3291 (no pan while drag armed); src/view.cpp:2128-2229 (nexus restyles tabs, sets widths), :1944-1979 (mirrorMove), :2176-2177 (nexus cuts titles), :470-473 (no overflow on StripRow).

11.7: lib/app/include/pr/app_input.h:239 (line = 40); lib/app/src/app_event.cpp:54-59; lib/app/backends/appkit/src/app_appkit_window.mm:776-791; lib/app/backends/win32/src/app_win32_input.cpp:583-600; lib/app/backends/x11/src/app_x11_input.cpp:270-300, :455-461; lib/app/backends/wayland/src/app_wayland_input.cpp:229-278; lib/app/backends/android/src/android_input.cpp:315-324; lib/ui/src/ui.cpp:1081-1084 (smooth only for lines, not with reduced motion), :1166-1170, :1180-1210; lib/layout/src/layout_scroller.cpp:126-128, :170-174, :201-218, :243-247, :264, :303, :318; lib/layout/src/layout_scroller.h:38 (1500 ms); lib/app/backends/uikit/src/uikit_view.mm:338-352, :587-631 (panner, bounces NO, default deceleration); lib/layout/include/pr/layout_tree.h:116-117; lib/layout/src/layout_scrollbar.cpp:42-66; layout_scrollbar.h:16-18; layout_scrollbars.h:44-52; layout_scene.cpp:100-136; layout_style.cpp:1352-1361; lib/app/backends/appkit/src/app_appkit_window.mm:1292-1298; lib/app/backends/uikit/src/app_uikit.mm:625-626; lib/app/backends/win32/src/app_win32_window.cpp:145-151; src/scroll_glide.h:1-66; src/board.cpp:1197-1236.

11.8: lib/html/src/html_view.cpp:1167, :1174-1199 (scrollByKey), :1400-1431 (Tab, Enter, Space, smooth), :1461, :1602, :1645; lib/html/src/html_focus.cpp:48-79 (focusable elements); lib/html/src/html_style.h:80 (:focus-visible outline auto); lib/css/src/css_style.cpp:50-53 (medium = 3); lib/css/src/css_presentation.cpp:2922-2933; lib/layout/src/layout_paint.cpp:1619-1650 (outline follows radius); src/board.cpp:1197-1236 (keys passed to the page).

11.9: lib/layout/src/layout_paint.cpp:2478-2532 (highlight: square rect per fragment, glyph ink); lib/layout/include/pr/layout_tree.h:262-270; lib/layout/src/layout_paint.cpp:1047-1061 (sigma = blur/2, inset, order); lib/draw/src/draw_lower.cpp:1570-1611 (4 sigma, spread and radii); lib/path/src/path.cpp:526-542, lib/path/include/pr/path.h:65 (corner rect clockwise from top-left arc end); lib/path/src/path_stroke.cpp:623, lib/path/include/pr/path_stroke.h:53 (dash phase); src/view.cpp:898-942, :935, :6086 (nexus decreases the offset); lib/studio/kit/include/pr/kit_theme.h:262-263 (radius 3 never applied); lib/studio/kit/src/kit_panel.cpp:13-91; lib/studio/kit/src/kit_input.cpp:263-283 (area and field boxes), :407, :458-462, :546 (placeholder text4), :1072 (caret text1); lib/layout/include/pr/layout_tree.h:283 (caret 1 px); lib/text_edit/src/text_edit.cpp:1074-1082 (blink 0.5/0.5); lib/ui/src/ui_text_edit.cpp:703-715 (no blink with reduced motion); lib/studio/kit/src/kit_theme.cpp:28 (textSelection); src/view.cpp:1881-1897 (frameless), :253-261 (oneLineArea), :4271-4282 (find field Md), :7512 (secret field Lg), :7184-7194 (prompt selection).

11.10: lib/studio/kit/src/kit_theme.cpp:25-55 (Studio Dark palette), :91-119 (type scale, tones, wrap), :201-202 (SystemUi, Monospace generics); lib/studio/kit/src/kit.cpp:115-121, :398-443 (tone to slot; wrap auto resolves to role's; overflow-wrap anywhere); lib/studio/kit/src/kit_menu.cpp:40 (scrim not a slot); lib/studio/kit/src/kit.cpp:133-139 (scrollbar slots); lib/font/backends/coretext/src/font_coretext.cpp:81-84, :107-117; lib/font/backends/directwrite/src/font_directwrite.cpp:129-132; lib/font/backends/fontconfig/src/font_fontconfig.cpp:33-36; lib/font/backends/android/src/font_android.cpp:92-95; src/view.cpp:9840-9933 (windowTheme: slots nexus sets, overrides last, every role set), :174-176 (role reuse), :886-888 (textStyle wrap Auto), :896 (kStatusTone AxisZ), :6078 (+N caption), :1651 (selected Strong vs Caption); src/window_app.cpp:887-903 (ui_palette slots and #RRGGBB[AA]); policy/rules/client/window.star:1125; policy/rules/config.json:714-717 (ui_fonts empty; no ui_palette shipped).

11.11: lib/app/src/app_display.cpp:26 (default 1); lib/app/backends/appkit/src/app_appkit_display.mm:78-79; lib/app/backends/uikit/src/app_uikit.mm:95-101; lib/app/backends/win32/src/app_win32_display.cpp:200-210, app_win32.h:97; lib/app/backends/android/src/app_android.cpp:221-224; lib/app/backends/appkit/src/app_appkit_window.mm:1290; lib/app/backends/uikit/src/app_uikit.mm:623; lib/app/backends/win32/src/app_win32_window.cpp:141-143; lib/app/backends/shared/src/app_shared_linux.cpp:248, x11/src/app_x11_window.cpp:187, wayland/src/app_wayland_window.cpp:79; src/view.cpp:5985 (prUiDisplay headroom).

11.12: lib/app/include/pr/app_input.h:203-211 (four modifier flags, no Meta flag), :18-41 (PrAppKey_Meta key); lib/app/backends/win32/src/app_win32_input.cpp:89-90, :240-253; lib/app/backends/shared/src/app_shared_xkb.cpp:189-195 (AltGr = Alt key; Super = Meta key), :395-412; lib/app/backends/appkit/src/app_appkit_input.mm:24-28; lib/app/backends/appkit/src/app_appkit.mm:55-68 (main menu installed); lib/app/backends/appkit/src/app_appkit_menu.mm:91-121, :208-238 (application menu items and key equivalents); src/key_forward_mac.mm:31-49, src/main.cpp:801-802 (nexus removes Command-H); lib/app/backends/appkit/src/app_appkit.mm:480-488 (quit request); lib/app/backends/appkit/src/app_appkit_input.mm:323-345 (RegisterEventHotKey); lib/app/backends/win32/src/app_win32_input.cpp:216-236, :782-795 (scan code to layout VK; 0 = NotSupported; MOD_NOREPEAT; NotAllowed); lib/app/include/pr/app_input.h:409-413; src/style.h:89-100 (Alt = Command on PC).

11.13: lib/app/include/pr/app_window.h:30-68 (roles, decoration, backdrop); lib/app/include/pr/app_application.h:28-38 (Accessory); lib/app/backends/appkit/src/app_appkit_window.mm:456, :465-500 (overlay panel: status level, all spaces, no shadow; normal: titled, closable, resizable, miniaturizable), :1375-1400 (HUD material); lib/app/backends/appkit/src/app_appkit.mm:16-20 (accessory policy); lib/app/backends/win32/src/app_win32_window.cpp:17-19 (WS_OVERLAPPEDWINDOW), :1520-1531 (overlay topmost toolwindow noactivate), :1545, :700-725 (Acrylic, fallback opaque); lib/app/backends/win32/src/app_win32.cpp:410-425 (accessory owned by message window); lib/app/backends/x11/src/app_x11_window.cpp:160-170 (skip taskbar/pager), :187-192 (transparent needs compositor; Blur is opaque), :715-730, :790-801 (override-redirect, utility, above); lib/app/backends/wayland/src/app_wayland_window.cpp:79-84, :495-520 (layer shell or undecorated fullscreen; Blur opaque); lib/studio/app/include/pr/studio_window.h:134-138, lib/studio/app/src/studio_window.cpp:609 (decoration System by default); src/main.cpp:301-303 (overlayBackdrop), :2303-2337 (roles, transparent, Accessory); policy/rules/config.json:689-690.

11.14: lib/studio/terminal/include/pr/terminal.h:76-77 (10000), :131, :191-193; lib/vterm/include/pr/vterm.h:139; src/terminals.cpp:204-213 (nexus passes default); lib/studio/terminal/src/terminal.cpp:1045-1108 (alt sends Escape off Mac; clipboard, prompt and link modifiers), :669-669 (Command translations, claimKeys), :669-669 (Shift-Page scroll), :669-669 (wheel rows), :663-668 (title or name); lib/vterm/src/vterm.cpp:1381-1392 (OSC 0/2 title); lib/vterm/src/vterm_parser.h:57-59 (32 MiB string limit); lib/app/include/pr/app_input.h:24-37 (Left..Insert covers Enter, Escape, Backspace, Delete, Tab).

11.15: src/ui_audio_prax.cpp:1-31 (Prax output on Windows only, WASAPI by name); src/ui_audio.cpp:79-85 (48000/2 asked, format read back); lib/audio/backends/windows/src/audio_windows.cpp:25 (20 ms buffer), :47 (Pro Audio), :111-139 (default device, float32 at requested format, shared, event callback, AUTOCONVERTPCM), :156 (format = requested).

11.12 (main, see differs): prax@77764d7c lib/app/backends/appkit/src/app_appkit_window.mm:968-972 vs prax@c99549fe same file :968-971 (repeat only for NSEventTypeKeyDown); prax-77764d7c/lib/app/CMakeLists.txt:191-195 and lib/app/backends/appkit/tests/test_app_appkit_window.mm (new test); origin/main CMakeLists.txt:151 (pins 77764d7c). `diff -rq` of the two trees shows no other difference.

## Later revisions (R220, R228, R229; indexed to v1.0.62)

## w5-E sources (a959ed95 file:line, by section)

- 0.2.5, 7.1, 11.5 (R229, no toolkit dialogs, `#1225`): tests/window/dialog_guard_scan.cmake; src/view.cpp:8238 (`modalCard`), :8321 (`selectionCard`), :8001 (`accountDialog`), :7432 (`secretDialog`), :8438 (`serverDialog`), :1230 (`limitPanel`); policy/rules/config.json:491 (`dialog_margin` 24); policy/rules/client/window.star:335-380 (`_modals`: `server`, `secret`, `vault`, `vault_entry`, `title_size`)
- 0.2.5, 7.10 (rounded modal): src/view.cpp:8388-8412 (modalCard, prKitModal, selectorModalCard); :7497-7512 (askCard); policy/rules/client/window.star:341, :360 (logout modal)
- 0.5.3, 3.1, 4.3.4 (R220, draws nothing on screen): src/window_app.cpp:749-756, :1626-1643
- 1.4 (help_keys a layer key): policy/native/src/ui_layer.rs:24
- 2.4 (sign_in_title not drawn): src/view.cpp:8020-8024, :8057 (heading account_title on the slot picker)
- 2.4 ("signing out" still in v1.0.23): src/frame_host.cpp:2041; src/sync/hub.cpp:4415, :4429
- 2.10 (server transcript lines still in v1.0.23): src/server/supervisor.cpp:974, :980, :988
- 2.21, 7.14 (no help key, R228; `/help` in Essentials): policy/rules/client/window.star:402-404, :480; tests/window/test_help_overlay.cpp:361, :819, :1389
- 7.3 (dismissal): src/view.cpp:10944-10965 (dismissModal kinds)
- 7.8 (vault pages): src/view.cpp:7432-7487 (`secretDialog`: Names `selectionCard` :7469, keys.previous/next wrap :7472-7473; Read `modalCard` `vault_entry` `held` field :7476)
- 7.9 (server dialog): src/view.cpp:8438-8469
- 7.11, 7.19 (selection dialog, no scroll): src/view.cpp:1571-1585 (selectorModalCard), :1587-1604 (accountSelector, height cap only, no scroll), :1612-1653 (rows)
- 7.12 (accounts list): src/view.cpp:7997-8057 (prKitMenu :8057, dialog_text_em :8057, accept cue :8057)
- 7.15 (dialog_text_em readers): src/view.cpp:8057, :8425
- 7.16 (session_menu_passes): policy/rules/client/window.star:876-877, :1342
- 7.17 (Load as standard selection dialog): src/view.cpp:1587 (`accountSelector`), :899-919 (`openArchivedSessions`); policy/rules/client/window.star:1191-1245 (`choice_kind` "load", `visible_rows`, `selector_wrap`); src/frame_host.cpp:1750-1758
- 11 (toolkit pin): CMakeLists.txt:144-148 (prax 77764d7c)
- 11.4 (no "Cancel" / "Sign out" buttons in v1.0.23): src/view.cpp (no such literal); buttons in modals :7143, :7153, :8026

## v1.0.62 additions (R230–R245)

- R230 (`ui_flags.paste_link_plain`): policy/rules/config.json:711; src/view.cpp (plain single-link paste)
- R231 (first-frame session switch): src/frame_host.cpp (`switchSession`)
- R232 (session menu Command-Enter / Command-Escape): src/view.cpp:10550 (`routeSessionMenu`)
- R233 (compact tab strip: height 52, tab_height 42): policy/rules/config.json:284, :293
- R234 (2/3rds knight rider bar + grey `+N` pill): policy/rules/config.json:479 (`scanner_share_percent`); src/scanner_glow.h:247-273 (`scannerFit`)
- R235 (peer talk default `"show"`): policy/rules/config.json:339
- R236 (Out of credits blue trying cursor & sibling clear): src/sync/credit_checks.h; src/server/supervisor.cpp
- R237 (`max_subagents` 1024): src/accounts/registry.cpp; src/policy/limits.h:68 (`childStallMs` 900000)
- R238 (blank line between held messages): src/model.h:77 (`kHeldJoin`)
- R239 & R240 (LOCKED `/usage` card, never waits): policy/rules/server/conversation.star:56-79 (`_usage_lines`); src/server/usage_lookup.h
- R241 (`/new`, `/terminal`, `/close`, Command-W last session `clear_session`): policy/rules/client/window.star:355-358, :1381-1402; src/view.cpp:8700 (`closeShownSession`)
- R242 (`/merge`, `/close all`, `"Merging"`, `"Closed all"`): policy/rules/config.json:81-88, :308-309; policy/rules/client/window.star:1386-1401; src/sync/merge.h; src/sync/hub_merge.cpp:209
- R243 (slash commands on all three send keys): policy/rules/client/window.star:245-268 (`_slash_command`), :1352-1354
- R244 (tab row wrap, menu open or not): policy/rules/client/window.star:1016-1023 (`tab_navigation_wrap` default `True`)
- R245 (the blank slate: `/stop all` and last tab closed): policy/rules/client/window.star:1369-1370; src/sync/hub.cpp:5759 (`Hub::blankSlate`)
- Queued dashed outline snapped to perimeter (64 steps): src/pending_dash.h:25-61 (`pendingDashPattern`)
- One-symbol inline LaTeX math & table-cell local images: src/chat_markdown.cpp:13-28 (`latexSymbols`), :172-175
- R246 (terminal undo close, `#1051`): src/terminal_undo.h; src/remote_terminals.h; policy/native/src/ui_layer.rs:32 (`terminal_undo_close_kept`, `terminal_undo_close_seconds`); policy/rules/client/window.star:461, :473, :651, :824, :863, :1324-1326 (`Command+Shift+T` `reopen_terminal`, `terminal_reopen`, `quote_click` in AI); docs/terminals.md:39-42; docs/ui-configuration.md:685-693
- R229 (no toolkit dialogs, `#1225`): tests/window/dialog_guard_scan.cmake; policy/rules/config.json:491 (`dialog_margin` 24); policy/rules/client/window.star:335-380 (`title_size`, `server`, `secret`, `vault`, `vault_entry`); src/view.cpp:1230 (`limitPanel`), :7432 (`secretDialog`), :8001 (`accountDialog`), :8238 (`modalCard`), :8321 (`selectionCard`), :8438 (`serverDialog`)
