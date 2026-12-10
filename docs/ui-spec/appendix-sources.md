# Appendix: sources

All repository file:line citations are indexed to `v1.0.62` (tag `v1.0.62`, commit `0e5d52b9`, 2026-12-10). Evidence for each section of the body, keyed by section number. Paths are relative to the repository unless they name prax (the toolkit, pinned at `77764d7c`).

## 00 Principles

## Sources for 00-principles.md

nexus paths are `v1.0.62` (`0e5d52b9`). Prax paths are the pinned Prax tree (`77764d7c`).

### 0.1 Purpose
- policy/rules/config.json, policy/rules/client.star, policy/rules/client/window.star, policy/rules/client/accounts.star (the shipped policy)

### 0.2.1 Input reacts in the same frame and never waits
- prax lib/studio/app/src/studio_window.cpp:479 (up to 4 rounds a frame), :561-565 (FrameHost::event first)
- prax lib/ui/src/ui.cpp:2360-2362, :2943-2972 (a routed key sets `transitioned`; settle round); lib/ui/include/pr/ui.h:125-131
- src/frame_host.cpp:2874-2993 (`FrameHost::event`: modal Escape, session menu, holds)
- src/view.cpp:6074-6334 (`promptKey`); :6112 (`policy::messagePlan`); :6123 (`sounds.nudge`); :6285 (`sounds.hold`); :6297 (`sounds.send`)
- src/frame_host.cpp:1212-1231 (`FrameHost::cursorShown`, pressed look); :707-719 (sending gives way silently)
- src/frame_host.cpp:101 (`keepComposers`, writer thread)
- src/window_app.cpp:1495-1501; policy/rules/client/window.star:1136 (`draft_commands_only`); docs/policy.md:259-263
- src/frame_host.cpp:2250-2302; src/sync/tab_sessions.cpp:24 (Command-N waits for the server's state)
- @main: `Mirror::awaitNewShown`, `FrameHost::sendAfterCreate` (#996)

### 0.2.2 Nothing the person made is lost
- src/tab_order.h:343-380 (`ComposerKeeper`, `loadKeptDrafts`); src/frame_host.cpp:101
- src/sync/mirror.h:252 (`Mirror::drafts_`); src/sync/mirror.cpp:132-139 (`swapDraft`), :514 (held stays on session switch)
- AGENTS.md:20 (design principle 6, one chance); AGENTS.md:269 (Enter under Disconnected)

### 0.2.3 Quiet by default
- src/sync/hub.cpp:2694 (goal not set), :4231, :4321 (could not sign in), :5713 (server started again)
- src/sync/hub.cpp:3059 (`Responder::settingChanged`, `/model` to the log)
- src/server/supervisor.cpp:703-708 (broken session shows Busy while recovery is owed)
- src/frame_host.cpp:2932-2942 (the next key clears `View::problem`)
- AGENTS.md@main:141 (`noAttentionDotOnTabs`)

### 0.2.4 Grey means stopped
- src/cursor.cpp:8-9 (`cursorLook`: Idle alone is the grey cell)
- src/view.cpp:807 (`scannerLamp` off = `prompt_style.fill`); :947-964 (Lost outline); src/cursor.h:35 (`kLostOutlinePoints`)
- src/view.cpp:767-770 (cursor colours: working, lost, down breathing); :7858-7859 (session menu light: tab ink, cursor colours)

### 0.2.5 Every modal is one rounded thing, centred on the whole window
- src/view.cpp:8938 (`centreOverWholeWindow`); :1434-1480 (`modalOutline`); :551-556 (`message_card.radius`)
- src/view.h:397-399 (`kPopupKinds`); :1193-1194 (`kModalKinds`); view.h@main:1077-1078 (`modal`)
- src/view.cpp:10782, :10786-10815 (`dismissModal`, `sounds.cancel`); src/frame_host.cpp:2952-2969
- src/view.cpp:2021-2027 (`typedDialogStyle`, no corner); :8244 (`modalCard`, generic rounded modal)
- prax lib/studio/kit/src/kit_menu.cpp:850-855, :879-882 (focus to the header close button; Enter closes)
- @main: window.star `_modals`, `_MODAL_DEFAULTS`, `modalCard`, `dialogCard`, `roundPopups` (#996)

### 0.2.6 No square edges
- src/view.cpp:565-569 (`transcript_style.radius`), :609-615 (`prompt_style.radius`), :790, :833, :6505 (`caret_radius`), :2104 (`tab_style.selected_radius`), :1611 (`message_card.selected_radius`), :7679 (`account_menu.radius`), :3639 (`code_radius`), :3652 (quote bar), :1692 (`attachmentCorner`)
- src/view.cpp:7764-7789 (`placeRow`, no corner); :7820-7830, :7911-7924 (menus); :7820-7823 (menu separate from tab)
- src/view.cpp:541, :5371-5375 (panel corners squared on overflow); :3972-3986 (table cells); :1941-1951 (`accountDropdown`)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (`kPrKitRadius` unused); lib/studio/kit/src/kit.cpp:326-334
- prax lib/layout/src/layout_paint.cpp:2478-2484 (highlights square); src/view.cpp:4167-4169, :6847-6850

### 0.2.7 Launch shows nothing until the hotkey
- models/Overlay.tla:55 (`Init`, hidden); src/main.cpp:2282 (fonts load while nothing shows)
- AGENTS.md:114-115, :125-129
- policy/rules/config.json:119-122 (`overlay_hotkey`)

### 0.2.8 No focus steal
- src/main.cpp:1050 (`protectOverlayFocus`); policy/rules/config.json:691 (`ui_flags.protect_overlay_focus`)
- AGENTS.md:117

### 0.2.9 Sounds only on real events
- src/view.cpp:6123, :6285, :6297 (`view.chirp` on the key's path)
- src/frame_host.cpp:2959-2960 (Escape repeats play nothing)
- src/session_menu.h:182-183 (clamp); src/view.cpp:10530-10535 (step cue every step; cancel on Escape)

### 0.2.10 A held key that creates never repeats
- policy/rules/client/window.star:1309-1311 (`repeating_keys`); src/view.cpp:7539
- tests/window/test_input.cpp:1065-1068

### 0.2.11 Never ship half a feature
- policy/rules/client/window.star:812-837 (`_WINDOW_KEYS`), :819 (Command-N)
- src/view.cpp:10544-10560 (session menu opens by click only)
- AGENTS.md:142, :144 (Command-T, Command-W)

### 0.2.12 Everything keyboard navigable, first
- src/style.h:91-100; src/window_app.cpp:27-54 (Command / Alt chords)
- policy/rules/client/window.star:432-442 (`_ui_keys`, mac mode copy/paste); src/edit_keys.h:64-94 (mac mode rewrites, Control dropped, copy selection)
- prax lib/text_edit/src/text_edit_command.cpp:205-224 (Control+letter as Command on macOS)
- prax terminal.cpp:1054-1100, :1537-1560 (terminal clipboard, scrollback, prompt keys)
- policy/rules/client/window.star:1241-1247, window.star@main:568-570 (Control-Up/Down)
- policy/rules/client/window.star:1202-1206 (model/effort repeat steps); src/view.cpp:10857-10862 (help key while open)
- policy/rules/client/window.star:802 (`output_selection_keys`); AGENTS.md:139, :320
- src/chat_selection.cpp:254-287 (drag select, link click); src/view.cpp:2052-2072 (Details); :4005 (table cell quote); :9658-9663 (iOS Change server); :1811-1824, :1134-1138 (microphones)
- src/view.cpp, src/account_picker.h (no list filter)

### 0.2.13 Escape backs out one context
- src/frame_host.cpp:2952-2960 (`dismissModal`); AGENTS.md:118, :151, :404

### 0.2.14 Short fixed text, nothing around the prompt
- policy/rules/config.json (`ui_text`, `words`, `driver_messages`; `close_session.ask`)
- AGENTS.md:155, :506, :533

### 0.2.15 The form factor decides, never the operating system
- src/device_facts.h:16 (`DeviceFacts`, `systemShowsClock`); src/view.h:514 (`View::idiom`)

### 0.2.16 The server decides; the window is a portal
- AGENTS.md:84-85, :135, :264 (`View::serverCursor`)

### 0.3 The AI vs human colour scheme
- policy/rules/config.json:105, :107-108 (`message_card.email_ink`, `.fill`); window.star:1104 (fallback)
- policy/rules/config.json:303, :362-383 (`command_ink`, `tool_inks`); :323 (`message_inks`); :518-523 (`cursor_working_*`, `cursor_idle_*`)
- src/view.cpp:808 (`scanner_ink` falls back to `tab_style.selected_fill`); :934 (held outline); :1451 (modal outline lamp); :960 (Lost stroke)
- src/cursor.h:15 (stale "steady dark blue")
- commit cbae2329 (app icon)

### 0.4 Why Starlark for the UI
- docs/ui-configuration.md:7-35, :45-78; docs/policy.md:4, :14-16, :259-263, :540
- AGENTS.md:30-33, :37, :239

### 0.5.1 Everything is data; code holds only the default
- cmake/ui_defaults.cmake (generated fallbacks); docs/roadmap.sexp:866, :1173 (`look-settings-sweep`)

### 0.5.2 A change is live at once, by asking an AI
- policy/native/src/lib.rs:440-476, :599-628, :635-646 (reader thread, compile, `refresh`)
- src/view.cpp:8537; src/window_app.cpp:1506 (`host.refresh()` in the build)
- docs/ui-configuration.md:37-39 (launch-only settings), :80-84 (`nexus_ui` MCP tool to build)

### 0.5.3 The person's layer sits over the shipped defaults
- policy/native/src/ui_layer.rs:5-6; AGENTS.md:14-15; AGENTS.md@main:51-55 (#998)

### 0.5.4 What is locked, and what is only a default
- policy/native/src/ui_layer.rs:39-56 (`LOCKED`); AGENTS.md:206, :244; commit 4753809c

### 0.5.5 All UI is declared in Starlark over standard C++ builders
- policy/rules/client/window.star:191 (`_COMMANDS`), :614-723 (help rows)

### Later additions (indexed to v1.0.62)
- 0.2.17, 4.2 (output state per session, R216/R224, #1029): src/view.h:929-940 (`SessionOutput`, `sessionOutputs`, `outputSession`); src/view.cpp:2371-2416 (`Builder::followSession`), :5386 (called per frame)
- 0.2.17, 5.5 (held and sending bubbles per session, #1029): src/sync/mirror.cpp:141-173 (`swapHeld`, `heldOf`, `restoreHeld`); src/sync/mirror.h:188, :231, :253; src/view.h:588-603 (`OutgoingBubble::session`, `showsOutgoing`); src/view.cpp:5389, :5685; src/frame_host.cpp:622, :639, :1070 (a send that did not go back into its session's held bubble)

## 01 Customizing

## 01 Sources (v1.0.62)

### 1.0 Introduction
- docs/ui-configuration.md:4-5 (no settings screen; ask your AI)
- policy/native/src/ui_layer.rs:5-6 (customize by talking to AIs, live)

### 1.1 The layers
- policy/native/src/lib.rs:68 (SHIPPED_CONFIG, packaged rules), build.rs (embedded modules)
- policy/native/src/ui_layer.rs:14-16 (LAYER_FILE, HISTORY_FILE, LAYER_VERSION), :104-110 (layer format)
- policy/native/src/ui_layer.rs:113-127 (merge)
- policy/native/src/lib.rs:516-542 (compile_inputs: bundle, nova-friends.json into config.nova_ais, layer merge)
- src/main.cpp:1891 (bundle path); src/main_ios.cpp:520; src/main_android.cpp:745
- src/client_home.h:1-4 (client home)
- docs/policy.md:47-48, :57-69 (bundle stays across builds)
- docs/roadmap.sexp:1172 (layer in git: to build)

### 1.2 Which path
- AGENTS.md:44-49 (owner's requests are vanilla changes, by pull request)
- docs/policy.md "Customizing nexus in your fork"
- src/window_app.cpp:71-175 (window commands)
- src/server/ui_call.cpp:74-78 (`who` required)

### 1.3 The tools
- docs/ui-configuration.md:53-57, :84-86; docs/roadmap.sexp:1171-1172 (t-nexus-ui-tool, :todo)
- src/server/ui_call.cpp:45-105 (`nexus_ui` MCP tool handler; `nexus ui` CLI removed in R222); docs/builds.md:29-37
- policy/native/src/ui_layer.rs:57-71 (key form, 8 parts), :133-152 (unset), :181-193, :216-265 (plan), :250-259 (history entry), :269-297 (show)
- policy/native/src/lib.rs:818-861 (set/unset/undo flow)
- src/ui_layer.cpp:23-31 (validator check); src/window_app.cpp:1672-1699 (windowPolicyProblem, three cases :1677-1681)
- policy/native/Cargo.toml:18 (sorted JSON keys)
- policy/native/src/main.rs:10-67, :69-150 (nexus-policy verbs and checks); policy/native/src/lib.rs:21, :291-359
- docs/policy.md:20-21 (nexus-policy built beside the window)
- docs/policy.md:399-403; src/policy/host.cpp wallFloor (walled AI cannot write ~/.nexus)

### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-34 (CLIENT_KEYS), :393-414 (unit test keeps it whole), :63-69 (server key refusal)
- origin/main:policy/native/src/ui_layer.rs:25,29 @main (modals, session_menu_passes)
- policy/rules/client/window.star:861 (window_keys default), :812-837 (_WINDOW_KEYS)
- docs/policy.md:31-36 (server policy)

### 1.5 What is refused
- policy/native/src/ui_layer.rs:59-62, :63-69, :203-209, :230, :237
- src/ui_layer.cpp:27-29; policy/native/src/lib.rs:844-846 (wrapper)
- src/window_app.cpp:27-54 (chords), :71-175 (commands), :449-463 (transcript_style), :720-793 (sounds), :821-858, :858-874 (ui_palette), :1005-1025 (cross-checks), :1032-1052, :1061-1084 (prompt_style), :1166-1199, :1182 (caret_motion), :1186 (generic reason)
- cmake/ui_defaults.cmake; nexus_ui_defaults.inc (generated key list)
- policy/rules/client/window.star:850-865 (unknown window_keys action dropped)
- policy/native/src/lib.rs:536-539 (layer merged with no check)

### 1.6 Going live, and refusals
- policy/native/src/lib.rs:599-628 (reader, 250 ms at :601), :440-476 (no recompile), :635-646 (refresh); src/window_app.cpp:1506; src/view.cpp:8537
- src/main.cpp:2306-2326; docs/ui-configuration.md:39-42 (read at launch)
- src/window_app.cpp:1579-1599 (refusal log line), :1620-1659 (packaged fallback); src/window_app.h:388-391
- policy/native/src/lib.rs:593, :620-624 (compile log lines); src/main.cpp:1892-1896 (bundle differs)
- src/platform.h:27-31 (Windows log)
- @main: policy/rules/config.json:653 (ui_text.policy_refused); policy/native/src/main.rs:116-142 (verdict wait); PR #998 28b59f37

### 1.7 Undo and history
- policy/native/src/ui_layer.rs:181-193, :236-245
- docs/policy.md:44-45, :53-54 (bundle rollback)

### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:36-54 (LOCKED), :74-88, :226-228, :356-359
- AGENTS.md:105-107, :206-241, :256

### 1.9 Worked examples
- policy/rules/config.json:138 (prompt_style.fill); policy/rules/client/window.star:26-42, :1112; src/window_app.cpp:1063
- src/view.cpp:807, :961, :1790, :7479-7491 (prompt fill reuse)
- policy/rules/client/window.star:611, :812-857, :861, :1280; src/window_app.cpp:31, :138-141 (replace_draft)
- src/view.cpp:8115-8121 (sounds.tab); policy/rules/config.json:145, :271-276; window.star:99, :1092, :1329-1330
- src/ui_audio.cpp:34; src/ui_audio_cue.h:5; src/window_app.cpp:764 (gain range)

### 1.10 Fixed values
- see 01-fixed.tsv

### Later additions (indexed to v1.0.62)
#### 1.1 The layers
- src/server/server.cpp:832-846 (nexus_ui place: $HOME/.nexus/client and the host name)
- docs/ui-configuration.md:84-86 (relay to another machine: still to build)
#### 1.2 Which path
- policy/native/src/ui_layer.rs:18-34 (CLIENT_KEYS: server keys not here), :63-69 (refusal text)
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
- policy/native/src/ui_layer.rs:203-213 (who required, "the shipped default"), :216-265 (plan, entry, text), :267-297 (show)
- policy/native/Cargo.toml:18 (serde_json without preserve_order: sorted keys)
- AGENTS.md:63-76 (the way in; recovery by undo or deleting the layer file)
#### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-34 (CLIENT_KEYS incl. modals :25, session_menu_passes :29)
- policy/rules/client/window.star, client.star, client/accounts.star: config.get defaults for the 26 whole-map keys (modals, session_menu_passes added)
#### 1.6 Going live, and refusals
- src/window_app.cpp:1572-1600 (verdict, refusal, log line; nothing drawn on screen per R220); src/window_app.cpp:720-727 (`readSurface` named setting reasons)
- policy/native/src/main.rs:117-140 (nexus-policy apply verdict texts)
#### 1.7 Undo and history
- policy/native/src/ui_layer.rs:180-193 (in_effect stack), :236-245 (undo; locked check :240-242)
#### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:39-54 (LOCKED, 14 keys and rule texts), :74-88 (locked and parent refusal texts), :226-228, :240-242
- AGENTS.md:105 (owner's decisions heading), :206 ("Prompts and sending (LOCKED ...)")
#### 1.9 Worked examples
- policy/rules/config.json: prompt_style.fill "#272728"; sounds.tab "select"; sounds.select {from_hz 710, to_hz 510, duration_ms 42, gain 0.07}
- policy/rules/client/window.star:812-836 (_WINDOW_KEYS, 20 entries), :851-857 (window_keys actions), :1239-1240 (archived_sessions)
- src/window_app.cpp:749-758 (a cue named by string; an object replaces it), :373-380 (missing fields keep defaults); src/ui_audio_cue.h:25-26 (Chirp defaults 440 Hz, 50 ms, gain 0)
- src/view.cpp:8121 (tab switch plays sounds.tab)
- src/window_app.cpp:1182, :1186 (caret_motion reason; the generic reason)
#### 1.10 Fixed values
- drivers/claude/src/house.ts:22-24 (field limits)
- src/server/server.cpp:835-837 (place)

## 02 Words

## Sources for 02-words.md (v1.0.62)

### 2.1 How words reach the window
- policy/rules/client/window.star:1096 (ui_text passed through); src/window_app.cpp:877 (window reads it)
- src/ui_settings.h:30 (struct UiText, compiled fallback); cmake/ui_defaults.cmake (generated from config.json)
- src/ui_settings.h:70 (uiFormat, one pass); window.star:1108 and src/window_app.cpp:1174 (account_auto_label)
- src/frame_host.cpp:2932-2942 (problem line cleared by the next key)

### 2.2 Sign-in
- src/view.cpp:7963 (sign_in_title); :1654, :1664 (sign_in_action, sign_in_hint)
- src/frame_host.cpp:437-466 (why a page did not open, in order); :882-883 (code ask card)
- src/frame_host.cpp:260, :264-268, :296, :309, :488-491, :528, :573, :700-701, :1260-1296, :1444-1495, :1623
- src/signin_gate.cpp:43, :97, :112, :187, :195, :206, :234
- src/frame_host.cpp:1719 (account switch / sign-in)

### 2.3 Lock
- src/client_lock.cpp:60 (title), :69-73 (detail), :78-85 (line by reason)
- src/lock_mac.mm:49, :58, :67; src/lock_win.cpp:56, :64, :73, :85, :94; src/lock_linux.cpp:14, :18; src/lock_ios.mm:38-40, :51, :60

### 2.4 Accounts
- src/view.cpp:7893-7943, :7963, :7990-8000 (dialog rows, title, lines); :10228-10241 (problem lines); :8786, :8791 (/select)
- accounts.star:37 (signed-out card's first row); src/account_menu.h:34, :67, :105; src/account_picker.h:49
- src/frame_host.cpp:1898-1912 (caption); src/view.cpp:2116 (caption only with centered_account_menu false)
- src/view.cpp:8244 (`modalCard` logout modal); :6159, :6166, :10250 (connect_sign_out, enable_sign_out)
- src/frame_host.cpp:1655-1672, :2031-2056
- origin/main window.star `_modals` (logout title from sign_out_title; archive_session); origin/main config.json (log out words)
- window.star:1059-1081 (limit panel)

### 2.5 Model and effort
- src/view.cpp:10282-10287 (touch menu rows); window.star:1191-1195 (picker words)

### 2.6 Sessions
- src/sync/tab_sessions.cpp:20-26, :39-43, :47; src/sync/hub.h:247; src/frame_host.cpp:2308
- window.star:1367-1369 (/close), :286-287 (_CLOSE_SESSION copy)
- origin/main config.json session_unnamed, session_new_prompt; origin/main src/frame_host.cpp:1295-1296, :1921; src/view.cpp:9112
- origin/main window.star:86 (/name row); conversation.star:94 (/name on main)

### 2.7 Prompt and sending
- src/view.cpp:6114, :6188, :6281, :9880, :9895, :9922; src/view.h:1218
- src/frame_host.cpp:645-651, :1071, :1957, :2006, :2097; src/sync/client.cpp:79

### 2.8 Attachments
- src/view.cpp:1795, :1801; src/main.cpp:529, :535, :598-703, :710
- src/frame_host.cpp:2068, :2128, :2174, :2182, :2193, :2559, :2566, :2570, :2606, :3163-3164

### 2.9 Transcript notices and answers
- src/view.cpp:2066-2071 (Details), :4061 (bus_label), :5613-5624 (credits bubble); src/window_app.h:311-312 (compaction defaults), :273 (tool preview map empty)
- src/model.h:27 ("Switched to "); src/sync/mirror.cpp:28, :564
- policy/rules/server/conversation.star:288-290 (driver_messages)
- src/view.cpp:3118-3157, :4859; src/reply_images.h:56; src/reply_images.cpp:46-60; src/frame_host.cpp:3267; src/chat_markdown.cpp:188
- src/view.cpp:75-111, :4704, :4741 (usage card)
- src/view.cpp:7245-7249 (prompt refocused each frame); prax lib/studio/kit/src/kit_button.cpp:225

### 2.10 Server lines
- src/sync/hub.cpp:677, :1766, :2567, :2684, :2694, :2762, :2792, :3305, :4231, :4321, :5713
- src/server/drivers.cpp:546, :1284, :1341; src/server/server.cpp:2769; src/server/supervisor.cpp:974, :980, :988, :1451
- AGENTS.md@main:279 (R095 rule text and its kept list)

### 2.11 Find bar
- src/view.cpp:4220-4233

### 2.12 Secrets and vault
- src/frame_host.cpp:826-872 (vault lines by state); src/view.cpp:6089, :6093, :7378, :7404, :7412-7415, :7446, :10748-10749

### 2.13 Server and connection
- src/view.cpp:6406, :9038, :8318-8347, :9661; src/frame_host.cpp:202-206, :803
- src/sync/client.cpp:21-27; src/sync/formats.cpp:40, :48
- src/main_ios.cpp:188; src/main_android.cpp:509; src/server_choice.cpp:35-90

### 2.14 Service tabs
- src/view.cpp:8874, :9624; window.star:1046; src/frame_host.cpp:2004-2018

### 2.15 Dashboard
- window.star:925; src/view.cpp:2531-2538; src/board.cpp:537, :1024-1029

### 2.16 Terminals
- src/view.cpp:2499-2502; src/remote_terminals.cpp:126-127, :227, :248, :285, :294; src/sync/terminal_state.h:76; src/terminals.cpp:242; src/terminal_launch.cpp:156-189

### 2.17 Phone and voice
- window.star:956-958; src/view.cpp:1046, :1126, :1133
- src/voice/voice_turn.cpp:97-164; src/voice/voice_host.cpp:13, :66; src/voice/speech_apple.mm:73-349; cmake/ios_info.plist.in:92-98

### 2.18 Notifications
- src/frame_host.cpp:2439-2451; src/desktop_notify.cpp:405, :411; src/platform_win.cpp:282, :300; src/platform_mac.mm:609; src/platform_ios.mm:144

### 2.19 Launch errors and window names
- src/main.cpp:1120-1123, :2040, :2305; src/platform_win.cpp:129-131; src/platform_linux.cpp:52; src/platform_mac.mm:257; src/platform_ios.mm:22; src/main_ios.cpp:760; src/main_android.cpp:850; src/hotkey_portal.cpp:26

### 2.20 Window commands and problem lines
- src/view.cpp:6179, :6267, :10731; src/ui_sounds.cpp:32
- window.star:118, :147, :151-173, :1328, :1375; origin/main window.star _REMOVED_COMMANDS, :168

### 2.21 Help sheet
- window.star:65-105 (_COMMAND_HELP), :112, :123, :447, :456-473, :518-524, :585-706, :719, :771-792
- origin/main window.star:86 and the /account row; key rows session_step, session_archive, prompt_history

### 2.22 Clock and tab names
- config.json clock; window.star:10-11, :19, :925; src/ui_settings.h:62 (UiClockNames)

### Later additions (indexed to v1.0.62)
- 2.6 archive question words "Archive {session}?": policy/rules/client/window.star:352; the name filled from the session menu's label, else session_unnamed: src/view.cpp:8902; ui_text.session_unnamed policy/rules/config.json:577.
- 2.6 Load words: "Archived sessions" src/view.cpp:8295; row "archived {weekday} {day} {month}, {hour12}:{minute} {ampm}" and " · " src/view.cpp:8296; "Loading archived sessions…", "No archived sessions." src/view.cpp:8295-8296; "Loading more…" src/view.cpp:8295; "The server sent no archived sessions." src/frame_host.cpp:3241; "This window has no server to ask for archived sessions." src/frame_host.cpp:1757; "The primary conversation is one session: it has no archived sessions." src/view.cpp:905.
- 2.7 refused settings (R220; draws nothing on screen, named setting reason in log/tool): src/window_app.cpp:720-727, :1572-1600.
- 2.9 /agents words and table: policy/rules/server/conversation.star:78-84 (_AGENTS_WORDS), :85 (_EFFORT_ORDER), :87-97 (_short_model), :105-159 (_agents_table), :171-172 (answer as one notice); chip colour policy/rules/config.json:515-517 (cursor_busy_bright_*), table_highlight_ink in ui_colors.
- 2.20 /load problem line: policy/rules/client/window.star:157.
- 2.21 help rows: /load "Load session" window.star:79; /agents "Show agents" window.star:96; groups window.star:471, :473; key row session_load "Load session" window.star:649.

## 03 Chrome

## 03 Sources (v1.0.62)

### 3.1 How a value reaches the window
- window.star:1092-1119 (describe copies groups); window.star:5-24 (`_clock`); window.star:924-925, :1138-1139 (`_titles`, `tab_titles`)
- src/window_app.cpp:885-967 (unknown keys refused), :940 (`hide_on_blur` allowed), :979 (0 to 4096), :1008-1029 (narrower ranges)
- cmake/ui_defaults.cmake; src/ui_settings.h:15-56 (generated fallbacks)
- src/window_app.h:85-92 (`TabStyle`); src/style.h:85 (`kOverlayOpacity`); `UiClockNames`
- src/main.cpp:2303-2327 (read once at launch)

### 3.2 The whole window, per platform
- src/view.cpp:2194, :2202-2204 (header height); :336-341 (panel top margin, flush top); :2028-2030 (`boardExtent`)
- window.star:871-875 (`_BUILTINS` group order)
- src/view.cpp:2278-2280, :2305 (no tabs: filler and divider); :2243-2244 (flex); :2261-2271 (notch lane scroll)
- src/accounts/registry.cpp:354-362 (`accounts::isName`); src/window_app.cpp:1108-1114 (512-byte title)
- src/view.cpp:2340-2345 (untitled terminal); :1190-1228 (phone title cut)
- src/view.cpp:1038-1228 (phone list and back bar); :1061, :1078, :1185 (Ghost Lg rows, chevron); window.star:947 (focus_prompt false)
- prax lib/ui/src/ui.cpp:1255-1267 (Tab traversal, Enter/Space activate); prax lib/studio/kit/src/kit_choice.cpp:88-103, :121-131 (overflow)

### 3.3 The overlay window
- src/main.cpp:2304-2313 (title, role, transparent, hidden, HDR intent); :301-303 (backdrop); :2326-2327 (accessory); :1770-1779 (`--print-window-config`)
- src/view.cpp:527 (canvas alpha); :9699 (`bg0`); :531-532 (`opaque_history_backdrop`); :547-548 (strip fill)
- src/main.cpp:1088-1097, :412 (`coverScreen`); :398-402 (Wayland); :412-414 (work-area fallback)
- src/platform_mac.mm:498-516 (macOS frame); src/platform.h:67-84 (`prepareOverlayPanel`); src/platform_win.cpp:191; src/platform_linux.cpp:64
- src/main.cpp:420-423, :1349-1366 (show in one step, v1.0.19)
- AGENTS.md:110 (v1.0.62) (R002); config.json `overlay_opacity` (R001)

### 3.4 The normal window (`--windowed`)
- src/main.cpp:1627 (`--windowed`); :2307-2311 (role, opaque, centred); :1939 (`view.hide` overlay only); :2326 (accessory overlay only); :2291 (screenshot literal)
- src/window_app.cpp:1024 (window_width/height at least 100)
- src/main.cpp:2304-2322 (no `minExtent`); prax lib/studio/app/include/pr/studio_window.h:126-128; prax app_appkit_window.mm:93-96; app_win32_window.cpp:1071-1080; app_x11_window.cpp:79-82; app_wayland_window.cpp:54-57
- src/scanner_glow.h:247-273 (`scannerFit`, at least one lamp, 2/3rds cap and `+N` overflow pill)

### 3.5 The phone and tablet window
- src/main_ios.cpp:761-763, src/main_android.cpp:851-853 (extent, role, backdrop); src/platform.h:46-50 (scene fills)
- src/main_ios.cpp:428 (safe area); :670 (UIKit idiom); src/idiom.h:1-5, :17, :19-22; src/main_android.cpp:646
- src/device_facts.h:26-31 (`systemShowsClock`); window.star:941-946 (`_phone`)
- src/view.cpp:10921-10929 (tablet edge on prompt); :2120-2121 (first tab margin); src/window_app.cpp:1025 (at most 200); AGENTS.md:349 (R016)
- src/main_ios.cpp:433-435, src/main_android.cpp:648 (`fullWidthMessages`); src/view.cpp:9792-9798 (R073)
- src/main_ios.cpp:390 (new terminal button iOS only)

### 3.6 Canvas, theme and palette
- src/view.cpp:9688-9779 (`windowTheme`); :9693 (Dark); src/terminals.cpp:223 (terminal Dark)
- src/view.cpp:9699-9714 (slot wiring); :9716-9750 (`ui_palette` applied); src/window_app.cpp:857-875 (allowed slots)
- prax lib/studio/kit/src/kit_theme.cpp:25-55 (unset slots; body 11.10)
- src/view.cpp:536-539 (output border); :577-597 (credits and switch bubbles)

### 3.7 The tab strip
- src/view.cpp:2179-2324 (`strips`); :2188 (`show_tabs`); window.star:1109-1110 (fallbacks)
- src/window_app.cpp:818-834 (tab_style ranges); :822 (divider read); :831-833 (tab_height, gap, leading); src/window_app.h:86-89
- src/view.cpp:470-473, :547-548 (strip row); :2232-2246 (groups); :2242 (group caption); :2075-2176 (`strip`)
- src/view.cpp:2137-2144 (tab roles, inks); :2117 (tab height); :2000-2016, :2125-2134 (reserve width); :2120-2121 (margins)
- src/view.cpp:2247-2252 (the "+"); :464-468, :544-545, :2305-2322 (divider and top rule); :8107 (terminal room)
- prax lib/studio/kit/src/kit_choice.cpp:105-120 (tab padding, border); kit.cpp:62-65 (hover/press square); kit.cpp:326-334, ui.cpp:1214-1218 (focus ring)

#### 3.7.2 Tab states
- src/view.cpp:2093-2111 (pill); :1301-1322, :2098-2104 (breath); :8739, src/frame_host.cpp:2931-2932 (key selection); src/view.cpp:2326-2340 (`keepFocusOnTheActiveTab`); :2077-2087, :8091-8098 (drag); :2033-2034, :2151-2175 (press)
- src/view.cpp:8115-8124 (`sounds.tab`); :8110-8113 (dashboard home)

#### 3.7.3 Keys of the tab strip
- src/view.cpp:2044-2048 (dashboard number home); src/style.h:97-100 (Command is Alt on a PC); src/view.cpp:10544-10568 (session menu by click)

#### 3.7.4 Notch lanes
- src/platform_mac.mm:420-443 (`displayNotch`); src/main.cpp:984; src/view.cpp:8373-8379 (`ui.notch`); :2194-2230, :2272-2277 (lanes); :2205-2209 (below the notch); :2261-2271 (scroll into view)

#### 3.7.5 Tab labels
- src/view.cpp:8392-8401 (kind, label sent); window.star:924-925 (`_titles`), :1138-1139; src/view.cpp:2123-2124; :2340-2345; src/model.h:109-118
- AGENTS.md@main:358 (R142)

### 3.8 The clock
- src/main.cpp:1066 (tick); :1168-1171, :979; src/window_clock.h:11-24
- src/view.cpp:8380-8390 (`ui.clock`); window.star:5-24 (`_clock`); src/window_app.cpp:1032-1059 (names and `clock_text` limits)
- src/view.cpp:2278-2302 (look); :2281 (Meta); AGENTS.md:347 (R014)

### 3.9 Corners
- src/view.cpp:2104 (pill radius); :540-541 (panel radius, square when flush); :470-473, :547-548 (strip row); :464-468, :2304-2322 (divider)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (unused radius); kit.cpp:50-65 (square looks); src/platform_mac.mm:515

### 3.10 Text scale
- src/ui_settings.h:17-20; src/main.cpp:1942; src/main_ios.cpp:521; src/tab_order.h:155; src/window_app.cpp:1013-1029; src/view.cpp:9868

### 3.11 Faces and text roles
- src/main.cpp:2281 (default family); src/view.cpp:9694-9695, :9867 (ui_fonts)
- src/view.cpp:9752-9778 (roles); :174-176 (reused slots); :3713-3714, :4013-4014 (code strong); :6895, :7153 (bold_weight); :9774 (Strong weight); :893-896 (tones)
- prax kit_theme.cpp:91-119, :201-202; font_coretext.cpp:81-84, :107-117; font_directwrite.cpp:129-132; font_fontconfig.cpp:33-36; font_android.cpp:92-95
- Role per element: src/view.cpp:2137, :2242, :2281, :1952, :1584, :1597, :1652, :1796, :1799, :1066, :1108, :1166, :2503, :2544, :6407, :4814, :5140, :5182, :5267, :5619, :4229, :7093, :7444, :7639, :7871, :8013, :9035, :9656; src/chat_markdown.cpp:66

### 3.12 Type metrics and other ui_style keys
- config.json ui_style; src/window_app.cpp:1012 (at least 1); src/view.cpp:6405-6419 (connecting line); :1038-1228 (phone geometry uses `kLinePitch`)
- src/view.cpp:339, :453 (footer_padding); :391-394 (action_width); :536-539 (output border); :9812, src/window_app.cpp:1008 (dashboard retry)
- src/style.h:18-45 (built-in constants); src/terminals.cpp:426, src/remote_terminals.cpp:57 (terminal base cell); src/style.h:90-109 (Command key)

### 3.13 Glyphs and icons
- src/chat_markdown.cpp:63, :99, :115-123, :168, :173-189; src/view.cpp:4793-4799 (bar stand-in); :4885, :5061 (quote marks)
- src/account_menu.h:178-198 (`ellipsize`); src/view.cpp:5314 (tool cut); :6987-7022 (goal cut); :1226 (phone title); :1115-1122 (voice tail); :4223 (find "+"); :2249 (new terminal); :7415 (secret mask)
- Icons: src/view.cpp:1127, :1135, :1184, :1758, :1816, :1953, :1982, :5256, :8020; prax kit_icon.cpp:31-53, kit_button.cpp:19, :236

## 04 Transcript

## Part 04 sources (v1.0.62)

### 4.1 Entries, items and values
- Entry kinds, items: src/view.cpp:2568-2706 (itemsOf)
- `_transcript_style`: policy/rules/client/window.star:44-58
- readTranscriptStyle: src/window_app.cpp:442; refusal of a malformed object :712-715; `person_ink` fallback :710-711
- TranscriptStyle defaults: src/window_app.h:198-324
- quote hooks: policy/rules/client/window.star:970-973; src/view.cpp:3509-3535; width range :3531-3532
- Server lines written today: src/sync/hub.cpp:2694, :4231, :4321, :5713 (removed on main by PR #1005 c5f51233, a61c0a16)
- R095 AGENTS.md@main:279; S9 settlements

### 4.2 The column
- Panel: src/view.cpp:333-347, 525-541; flush top :340-342, :541, :5365-5376
- Padding: src/view.cpp:367-371, 276-283; panel off :349-358
- Entry gap, flex end: src/view.cpp:646-652; alignment :672-680; person right margin :377-381
- Order: src/view.cpp:5360-6012; bar out of flow :5887-5910
- Following: src/view.cpp:5392-5396, 2274-2287; virtualisation :5403-5412; pieces src/view.h:244
- Tones: src/view.cpp:893-896; selection opacity :4679; highlights prax lib/layout/src/layout_paint.cpp:2478-2484

### 4.3 Bubble kinds
- Bubble and caption geometry: src/view.cpp:433-449, 563-576

### 4.3.1 The AI's reply
- No decoration, width: src/view.cpp:360-366
- Measure: src/view.cpp:3175-3197; character estimate src/window_app.h:326-330
- seatReply: src/view.cpp:4494-4520
- Orphans: src/reply_orphan.h:82-123 (share :118, spare :122); src/view.cpp:4349, 4757-4779
- Arriving: src/view.cpp:5552-5570; link hold src/chat_markdown.cpp:445-459 (bound :447)
- Joined: src/view.cpp:2612-2624, 5345-5348, 5014-5021; hide-mode continuation :385-389, 2497-2500, 5356-5368
- Empty block: src/view.cpp:4787-4790; long word :5404-5406
- R040 AGENTS.md@main:263; R073 AGENTS.md@main:503; edge rule commit 55d9f86a

### 4.3.2 The person's message
- src/view.cpp:433-441, 5040-5043, 3279-3289; message_inks :4635-4641; sent outline :570-575; pictures :5231-5240
- message_inks stray key: policy/rules/config.json:323 (emptied on main by PR #1005 7bb1eccb)

### 4.3.3 Notice
- src/view.cpp:442-449, 563-576, 4463-4465
- Details: src/view.cpp:2052-2074 (button :2053, :2065-2072, open state :2062)
- Focus returns to the prompt: src/view.cpp:7245-7249; prax lib/studio/kit/src/kit_button.cpp:225
- Email notice: src/view.cpp:5091-5101

### 4.3.4 Problem line
- src/view.cpp:5592-5595, 5937-5944; ends src/frame_host.cpp:2933-2942
- policy_refused: PR #998 (7b8bae13); archive line: PR #944

### 4.3.5 Sign-in caption
- src/view.cpp:5596-5602; ends src/frame_host.cpp:2940; progress captions removed by PR #1005 (7bb1eccb)

### 4.3.6 Cut line
- src/view.cpp:5605-5608, 9012-9048 (separator :9885, cutLine :9894); limit src/view.h:1218; scroll src/view.cpp:5387-5400

### 4.3.7 Account-switch bubble
- src/view.cpp:588-597, 4989-4992; switchLine src/model.h:53-58; always shown src/view.cpp:4053; run src/view.cpp:2656-2674

### 4.3.8 Compaction bubble
- src/view.cpp:598-607, 4980-4988, 5379-5387; validation src/window_app.cpp:563-588; run src/view.cpp:2666-2674
- hideModeKeeps src/view.h:297-299; defaults src/window_app.h:307-320

### 4.3.9 Out-of-credits bubble
- src/view.cpp:5609-5624, 577-587; src/credits_bubble.h:1-26, 45-52

### 4.3.10 Message from another AI
- src/view.cpp:433-441, 4941-4958 (label role :5140), 4798-4801

### 4.3.11 Tool lines and the work group
- Group: src/view.cpp:2633-2640; geometry :480-491, 563-576, 703-708
- work_lines clamp :5091-5094; cut :5074-5085, 5112-5121 (slack :5078, no ellipsis :5119)
- Labels :5096-5108, 156-167; colour :5124-5127; links :5133-5162; chevron :487-489, 5058-5071
- Double-click quotes the group :5052-5055

### 4.3.12 Goal overlay
- src/view.cpp:6908-7016 (place :6927-6933, fill :6951-6967, outline :6949-6963, radius :6964, text :6974-6988, cut :6991-7016, ellipsis :7012)

### 4.4 Markdown
- Parse: src/chat_markdown.cpp:198-208, 122-124; one label src/view.cpp:4693-4696, 4575-4580
- Block gaps: src/view.cpp:717-721, 4641-4654; src/chat_markdown.cpp:360-380
- Headings :48-49; emphasis src/view.cpp:5002-5006; thematic break src/chat_markdown.cpp:99
- Inline code: src/view.cpp:3610-3643, 4799
- Code blocks: src/view.cpp:5015-5076; hanging indent :892
- Quotes: src/view.cpp:3545-3554, 3503-3561, 4695-4704, 4803-4808, 4868
- Lists: src/chat_markdown.cpp:113-125; src/view.cpp:4903-4917, 4893-4895
- Tables: src/view.cpp:3711-3742, 3741-3865 (rules :3917-3919, 3835-3845; header :3984, 3858-3860; cell quote :4003-4006); mobile :4772-4786; alignment src/chat_markdown.cpp:136-140
- Links: src/chat_markdown.cpp:162-171, 234-239; open src/chat_selection.cpp:259, 282-288
- Reply images: src/chat_markdown.cpp:172-189; src/view.cpp:3109-3140, 3014-3027, 1624-1628, 3290-3300, 4665-4672; src/reply_images.h:56
- Sent pictures: src/view.cpp:3471-3508, 1622, 9750-9754; src/view.h:633

### 4.5 Data cards
- Recognition: src/view.cpp:66-76, 4451-4462, 4529-4574; usage box :4787-4790
- Cost report: src/view.cpp:78-122 (words :80, :89, :104-106, :111, :115)
- Grid: src/view.cpp:4698-4750 (footers :4704-4705, title :4741)
- /info: src/chat_markdown.cpp:382-411; src/view.cpp:4522-4613
- /agents: R093 (relayed 2026-12-05); no code in v1.0.19 or origin/main
- /name: R143, R144; origin/main policy/rules/server/conversation.star:206; none in v1.0.19

### 4.6 Visibility and hide mode
- Always out: src/view.cpp:4053-4055; src/window_app.h:237-242; limits src/window_app.cpp:478-486
- Hide mode: src/view.cpp:2432-2462; file src/tab_order.cpp:616-663 (header :193, default :645)
- Kinds: src/window_app.h:249-263; src/view.h:297-299
- Peer talk: src/view.cpp:2598-2611, 5360-5364; src/peer_talk.h:1-30; question src/sync/attention.h:50-52

### 4.7 Find: what matches
- Opens on AI tabs: src/view.cpp:4253-4264
- Units: src/view.cpp:4069-4097 (peer ignored :4069-4072, tool raw :4082-4085)
- Matching: src/transcript_find.cpp:9, 25-46, 139-167; limits src/transcript_find.h:40-41
- Frames: src/view.cpp:4236-4249; src/view.h:289
- Showing: src/view.cpp:4142-4182, 5296-5324 (fraction :5517)
- Rule: AGENTS.md:166; docs/policy.md:787

### 4.8 Whole-window lone lines
- src/view.cpp:9000-9023, 981-984, 2371-2416, 5183-5189; second line :9010
- Quiet-link status: src/sync/client.h:29-34; removed by PR #1005 (7bb1eccb)

### 4.9 Platforms
- src/view.cpp:9791-9800; src/main_ios.cpp:435; src/main_android.cpp:648; src/chat_selection.h:75

### 4.10 Keys
- policy/rules/client/window.star:275, 798-799, 1014-1020, 1051-1055; policy/rules/config.json:26-29
- Selection steps AI blocks only: src/view.cpp:8650, 7835-7837
- Double-click quote: src/chat_selection.cpp:260-282
- Top/bottom keys on main: window.star@main:568-570 (PR #941)

### 4.11 Values
- policy/rules/config.json:30, 230-352 (transcript_style), 353-  (ui_style)
- C++ defaults: src/window_app.h:198-324 (reply_width :281, markdown :321, conversation_panel :322, link/read_path/code ink :204, sent_outline_ink :234, goal_fill :228)
- reply_measure: policy/rules/client/window.star:56
- Retired keys: src/window_app.cpp:465-472, 537-539

### Later additions (indexed to v1.0.62)
- 4.3.2, 5.4 person headings (R226, #1032): src/chat_markdown.cpp:213 (`chatAsPrompt`); src/window_app.cpp:507-513 (parse, refusal of a bad value), :1340; src/window_app.h:276; src/view.cpp:4764; policy/rules/config.json:347 (`person_headings` "as_prompt"); docs/policy.md:829
- 4.3.3 Details open state per session: src/view.h:936 (`details` in `SessionOutput`); src/view.cpp:2371-2416
- 4.3.9 Grok out of credits (R225, #1037): drivers/rpc/nexus_rpc/driver.py:1127 (`ask_reset`), :1145-1162 (`grok_refused`), :1575; drivers/rpc/nexus_rpc/backends.py:628-649 (`grok_quota`: `creditUsagePercent`, `on_demand_enabled`)
- 4.4.6 table corners and highlighted cell (R223, #1033): src/view.cpp:3988-3994 (corner cells), :4019-4035 (chip); src/chat_markdown.h:20-32 (`ChatCell::highlight`); policy/rules/config.json:480-482 (`table_corner_radius` 8, `table_highlight_radius` 6, `table_highlight_padding` 6), :555 (`table_highlight_ink`), :515-517 (`cursor_busy_bright_*`); docs/ui-configuration.md:307-308, :378
- 4.5.4 /agents (R223, #1033): policy/rules/server/conversation.star:78-172 (`_AGENTS_WORDS`, `_EFFORT_ORDER`, `_short_model`, `_agents_table`, the command); drivers/rpc/nexus_rpc/backends.py:759, :791 (Codex model and effort), :1052-1073 (Grok `subagent_spawned`); drivers/claude/src/driver.ts (Agent call `model`); AGENTS.md:263 (per-harness table); docs/driver-protocol.md (`child-agents` `models`, `efforts`)

## 05 Prompt entry

### 5.1 What it feels like
- Cue on the press, sending shown at once: src/frame_host.cpp:2138-2156; pressed look src/frame_host.cpp:1212-1231
- Enter follows the end: src/view.cpp:6076, :5394-5402
- Large paste off the frame thread: src/frame_host.cpp:3159-3165
- Once per press: src/view.cpp:1256-1262
- A cut send or failed upload returns to the held bubble: src/frame_host.cpp:612-624, :632-641
- Held bubble motion: src/view.cpp:6012

### 5.2 Layout and balance
- Footer padding (`Part::Footer`): src/view.cpp:451-454
- Panel and prompt widths: src/view.cpp:336-344, :455-463; tray :1743
- Panel padding (`Part::Conversation`): src/view.cpp:367-370; `leftEdgeInset` :276-278; `caretInset` :280-283
- Person entry right inset (`Part::Entry`): src/view.cpp:376-381
- Caret drawn moved down by caret_offset_y: src/view.cpp:6494-6495
- Pinned state row: src/view.cpp:5830-5910 (above :5830, :5884; below :5831, :5904)
- Person bubble width budget uses the room below: src/view.cpp:3222
- Bubble order at the foot: src/view.cpp:6012; column gap `Part::Column` :646-652
- Transcript flex-grow: src/view.cpp:635-641
- Desktop widths: src/view.cpp:9787-9801; tablet `promptWidthFor` src/view.cpp:10925-10929; src/main_ios.cpp:435; src/main_android.cpp:648
- Phone focus: policy/rules/client/window.star:947; microphone `promptMic` src/view.cpp:1811-1826; no key bound window.star:927-950
- No minimum window size: src/main.cpp:2304-2322
- Prompt height default: src/style.h:18, :31; src/window_app.h:100; read src/window_app.cpp:1068; caret_height, caret_offset_y policy/rules/config.json:131, :134

### 5.3 The prompt box
- Decoration (`Part::Prompt`): src/view.cpp:609-616; flex :685-690; padding :459-460
- Frameless text area: src/view.cpp:1831-1843
- `oneLineArea`, `promptPadY`: src/view.cpp:253-261
- Wrapping: src/view.cpp:5404-5406; `promptRows` :6037-6049; `quoteAreaHeight` :6019-6030
- `kPromptBytes`: src/view.h:1218; server limit src/frame_host.cpp:32; cut src/view.cpp:9913-9916, src/frame_host.cpp:3172-3193
- Combined limit: src/view.cpp:6279-6283
- Focus: src/view.cpp:7245-7249; `focus_prompt` window.star:947
- Values: policy/rules/config.json:125-142, :462; src/style.h:31-35; text_peak use src/view.cpp:7208, :7302

### 5.4 Typing
- No undo: prax lib/ui/src/ui_text_edit.cpp:369-374 (see 11-sources 11.1)
- Faces: src/view.cpp:6541-6544, :7090-7097; restyle round `promptRestyleRound` :6684-6689
- Styled span cap `kPromptStyledSpans`: src/view.cpp:6573-6592; Markdown off `promptMarkdown` :6785-6831; code highlight past the cap :6822-6824
- Hidden markers `hiddenLook`: src/view.cpp:3593-3604; just-typed exception `view.promptSettled` :6608-6617
- Caret `promptCaret`: src/view.cpp:6426-6518 (shown :6436-6442; hidden marker edge :6455-6473; thin caret :6482-6493); `segmentSize` src/window_app.h:106-109; left edge :321-324; caret_height cap src/window_app.cpp:1074
- Caret light `promptLamp`: src/view.cpp:6392-6399; `PipPulse::opposite` src/scanner_glow.h:232-235; `scannerClock` src/view.cpp:6371-6376; animation off src/view.cpp:1294-1299
- Prompt pulse `promptPulseGain`: src/view.cpp:6346-6361; users :7117, :6423; `_prompt_style` window.star:26-42
- Selection: src/view.cpp:7113-7120; `prompt_style.selection` users :3114, :4526, :9714; `snapPromptOffset` :7284-7295; `prompt_selection_shortcuts` window.star:1000-1002
- Quotes: `quoteIntoPrompt` src/view.cpp:10007; `promptQuoteBars` :6712; copy as Markdown :7067-7082
- Paste: `readClipboard` src/main.cpp:740-746; src/frame_host.cpp:3159-3193; `pastePreviewBytes` src/frame_host.h:289
- Attachments sent: src/frame_host.cpp:2107-2120; remove newest src/view.cpp:7043-7049
- Draft keeping: caret to end src/view.cpp:7324-7336; `Mirror::swapDraft` src/sync/mirror.cpp:132-139; held stays `Mirror::restart` :89-129, :514; `ComposerKeeper` src/tab_order.h:343-380; writer src/frame_host.cpp:101; `kKeptJoin` src/tab_order.h:235, src/tab_order.cpp:1007-1012

### 5.5 The bubbles above the prompt
- Shape `Part::PendingBubble`, `Part::PersonBubble`: src/view.cpp:433-439, :563-575
- Held outline `paintBubbleOutline`: src/view.cpp:898-942; march :935, :6012; breath :6012
- Held join `Model::hold_draft`: src/model.cpp:135-142; restore `Model::restore_held` :150-154
- Pending values: src/window_app.h:212-213; policy/rules/config.json:346, :475-476
- Sending: src/frame_host.cpp:723-727, :2156-2159; no sending bubble for commands :2140-2150
- Sent and unread mirror: src/sync/mirror.cpp:611-633; drawn src/view.cpp:6012
- Silent echo `blipped_`: src/frame_host.cpp:707-719
- Person flash: src/view.cpp:6304, :6332-6334
- Refusals `sendRefused`: src/frame_host.cpp:1190-1207; caption src/view.cpp:5590-5592; cleared at next key src/frame_host.cpp:2933-2942; sentences built at :2103, :2248

### 5.6 Balancing a person's bubble
- `balanceSentBubble`: src/view.cpp:3425-3434, called :5238, :6012, :6012, :6012
- `balancedSentMaxWidth`, `measureBalancedWidth`: src/view.cpp:3238-3423; `personRoom` :3219-3224
- Constants: long run :3208; narrowest :3247; stride :3249; tries :3250; allowance :3262; weight :3263; step :3269; spare :3274; cache :3116

### 5.7 Keys in the prompt
- Policy `prompt_key`: policy/rules/client/window.star:1314-1431 (window commands :1323-1383; cosmetic and real nudge :1397-1404; hold rules :1406-1427; hold_on_enter off :1428-1431)
- C++ `promptKey`: src/view.cpp:6074-6334 (nudge :6116-6125, :6189-6199; hold :6284-6287; release :6288-6309; full send :6311-6312; commands :6313-6330; working state :6103-6106; held counts attachments :6111)
- Keys routed: src/view.cpp:7050-7054, :7316-7322; IME :7316, :8087-8097
- `clear_composer`: window.star:1280-1282; src/view.cpp:8705-8719
- Command-Escape: window.star:836; src/view.cpp:8879-8881; src/frame_host.cpp:2215-2223
- Tab completion: window.star:1213-1230
- Escape: src/frame_host.cpp:2957-2969; src/view.cpp:10786-10815, :8083-8098
- Session menu keys: src/frame_host.cpp:2945-2948; src/view.cpp:10439-10535
- Disconnected: src/frame_host.cpp:2984-2987
- Same frame: prax lib/ui/src/ui.cpp:2943-2972, :2360-2362; lib/studio/app/src/studio_window.cpp:479
- No Starlark on typing: src/window_app.cpp:1495-1501
- hold_on_enter help rows: window.star:604-610, :766-773
- Prompt history (main): origin/main window.star:748-750; config.json@main:661-662, :868-869; `routePromptHistory` src/view.cpp@main
- Values: policy/rules/config.json:101, :673-680

### 5.8 Queue and steering
- Queue action with hold_on_enter: src/view.cpp:6300; src/frame_host.cpp:2109-2116
- Server queue: src/sync/hub.cpp:2622-2623, :2701-2702; src/server/drivers.cpp:1345; idle start src/sync/hub.h:301-303
- Steer: src/server/drivers.cpp:1289-1293; take_queue policy/rules/server.star:53-61
- `take_queue.join`: policy/rules/config.json:89

### 5.9 Sounds
- `sounds.hold` src/view.cpp:6285; `sounds.send` :6297-6298, :6314-6320; `sounds.nudge` :6122-6123; `sounds.discard` :8713-8714; copy cue :7076
- No cue: src/view.cpp:6314-6320; src/frame_host.cpp:707-719

### Later additions (indexed to v1.0.62)
- 5.4 drafts kept (memory only for sessions not shown): src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360
- 5.4 paste as quote (R218, #1039): src/frame_host.cpp:3160-3171 (large paste first, then `pasteAsQuote`); src/frame_host.h:289 (`pastePreviewBytes` 4096); src/view.cpp:10048-10057 (`pasteAsQuote`: AI tab, flag, leading `>`, blank), :10007-10034 (`quoteIntoPrompt`, cut to room), :9605-9606 (text drop); src/main.cpp:875-879 (`dropText`); policy/rules/config.json:710 (`paste_as_quote` true); docs/ui-configuration.md (ui_flags)

## 06 Knight rider bar

### 6.1 What it feels like
- src/scanner_glow.h:33-36, :141-145, :173-174, :232-234 (ease, phantom flashes, nudge, caret)
- src/cursor.h:34 (Lost outline)

### 6.2 Where the bar stands
- src/view.cpp:276-278 (`leftEdgeInset`)
- src/view.cpp:280-283 (`caretInset`), :5830-5886 (`above`, the row's top), :5831, :5904 (`below`, the pinned row's bottom)
- src/view.cpp:6494-6495 (caret moved down by `caret_offset_y`)
- src/window_app.h:106-109 (`segmentSize`); src/view.cpp:492-496 (cell size)
- src/view.cpp:497-503 (red cell by `cursor_gap`)
- src/view.cpp:5888-5910 (pinned row beside the person's bubbles), :5890 (glow room), :5897-5906 (left edge out by the glow room)
- src/style.h:18, :31; src/window_app.h:100; src/window_app.cpp:1068 (`prompt_style.height` 81.2)
- config.json:131, :134 (`caret_height`, `caret_offset_y`); config.json:441 (`cursor_gap`)

### 6.3 The states
- src/sync/client.cpp:40-69 (`cursorFrom`, `withCredits`); src/sync/client.cpp:32-34 (`linkLost`); src/sync/client.h:30 (`kQuietMs`)
- src/frame_host.cpp:1212-1231 (`cursorShown`, the pressed look); :2250-2303 (Command-N)
- src/cursor.cpp:5-15 (`cursorLook`); src/cursor.h:35 (`kLostOutlinePoints`)
- src/server/supervisor.cpp:696-708 (`Supervisor::activity`), :731-744 (`shownActivity`); src/server/supervisor.h:576 (`activeAgents`)
- src/view.cpp:5792 (count at least 1); :808 (`scanner_ink` fallback); :813 (activity 0 is the prompt fill)
- src/view.cpp:6006-6011 (red cell and glow); :949-965 (`paintLostOutline`), :5943-5964; :5777-5785 (Lost resets the row)
- src/view.cpp:756-782 (`cursorFill`; credits check now shows blue working strip per R236)
- src/window_app.h:283 (`scannerInk`)
- config.json:487-488, :524-526 (cursor glow, Down colour)
- models/PressedLook.tla (`PressedIsNeverGrey`, `PendingIsActive` on main); models/Supervisor.tla (`BrokenNeverBusy` on main)

### 6.4 The sweep
- src/scanner_glow.h:247-273 (`scannerFit` lamp count and `+N` overflow pill), src/view.cpp:6004
- src/scanner_glow.h:50-52 (`motionStep`), :66-99 (`spanFromNextCycle`, `ScannerSweep::span`), :102-106 (`head`), :109-135 (`lights`, afterglow), :112-115 (Gaussian), :119, :121 (step, horizon)
- src/scanner_glow.h:146-170 (`ScannerCount`); src/view.cpp:5924-5928 (spans per cycle)
- src/scanner_glow.h:228-235 (`PipPulse::light`, `opposite`); src/view.cpp:5971-5973
- src/view.h:895-950 (`View::scanners`); src/view.cpp:5704-5731 (tabs not shown followed)
- src/window_app.cpp:383-399 (`readCurve`), :474-475 (motion names), :663-679 (`transcript_style` ranges)
- src/window_app.h:287-289 (C++ defaults); window.star:44-57 (`_transcript_style`, curve and motion)
- config.json:356, :478-483 (`scanner_count_hold`, `scanner_spread`, `scanner_decay_seconds`)
- docs/policy.md:1434-1435 (a curve with a hold)
- prax-resolutions 06 item 4 (caption tone, for the v1.0.19 difference)

### 6.5 The lamp: glow and bloom
- src/view.cpp:806-820 (`scannerLamp`), :810-811 (curves), :812-817 (linear light)
- src/view.cpp:850-860 (`lampGlow`), :856 (rim)
- src/view.cpp:1327-1333 (`glowShadows`), :1328 (quantum), :1330-1331 (halo, bloom)
- src/view.cpp:5911, :5980 (HDR peak), :5993 (stacking level)
- config.json:477, :484-486 (dim gain, glow radius and strength, core)
- prax app_appkit_display.mm:78-79, app_uikit.mm:95-101, app_win32_display.cpp:200-210, app_display.cpp:26, app_android.cpp:221 (headroom per platform)
- prax layout_paint.cpp:1058, draw_lower.cpp:1570-1601 (shadow sigma, reach, corners)

### 6.6 Transitions
- src/view.cpp:5704-6012 (the scanner block), :5786 (no touch under red), :5789-5795, :5804-5823 (start, spread, fold, snap), :5916-5920 (frozen sweep and nudge origin), :5935 (activity fade)
- src/scanner_glow.h:170-244 (`ScannerNudge::origin`)
- src/view.h:953-958 (`nudgeScanner` clears the spans)
- src/view.cpp:6371-6376 (`scannerClock`, the caret's clock)

### 6.7 The nudge
- window.star:1397-1423 (`prompt_key` plans)
- src/view.cpp:6101-6106 (`serverCursor`, working for the keys), :6117-6125 (sound and `nudgeScanner` on the press)
- src/scanner_glow.h:181-207 (`ScannerNudge`), :189-191 (fade curve), :211-216 (`nudgedLights`)
- src/view.cpp:5916-5920, :5975 (nudge applied), :6380-6384 (`scannerNudge` from the settings)
- src/view.cpp:1256-1262 (`uiKey`, repeats dropped)
- config.json:353-355 (nudge values)

### 6.8 Feedback without poking
- src/view.cpp:6117-6125, :6295-6297, :6316-6323 (sounds on the press)
- src/frame_host.cpp:2234-2248 (`takeQueue`, `blipped_`, `takes_`)
- src/sync/hub.cpp:557-569 (`Hub::takeQueueAction`)
- src/view.cpp:6101-6103 (`serverCursor`); :7050-7054 (repeats dropped)
- src/frame_host.cpp:1212-1231 (pressed look)

### 6.9 Reduced motion
- src/view.cpp:1294-1299 (`idleAnimation`), :5922, :5934 (still head), :6380-6384 (no flash under reduced motion), :6392-6395 (caret held lit)

### 6.10 Many agents, narrow windows, platforms
- src/scanner_glow.h:252-273 (`scannerFit` room and pitch)
- config.json:142, :432, :450 (`prompt_style.width`, `bubble_padding_x`, `tablet_edge`)

### 6.11 Session lights
- src/view.cpp:7810-7861 (`sessionDropMenu`), :7811-7812 (size, column), :7858-7859 (colour at the top breath), :767, :769 (working, lost colours)
- src/frame_host.cpp:1703-1718 (`sessionList`, the shown row takes the tab's cursor)
- src/cursor.h:39 (`kBreathLevels`)
- config.json:512-529 (cursor colours)
- window.star:1093, :1105; cmake/ui_defaults.cmake; src/ui_settings.h:14-16; src/window_app.cpp:1020-1023 (how the values reach the window)

### 6.12 Keys
- src/view.cpp:7050-7054 (repeats); window.star:1397-1423

### Later additions (indexed to v1.0.62)
- 6.2, 6.4 bar per session (R216, #1029): src/view.h:899-927 (`kSessionScanner`, `scanners`, `tabSession`, `sessionScanners`, `scannerKey`, `scannerOf`); src/view.cpp:5714-5779 (following every live session, Command-N's page strip taken on, archived dropped); AGENTS.md:265
- 6.4 full-width row, no caption (#1026): src/scanner_glow.h:252 (`scannerFit`); src/view.cpp:5832-5870

## 07 Cards, menus and bars

## 07 Sources (v1.0.62)

Paths: view.cpp = src/view.cpp; frame_host.cpp = src/frame_host.cpp; window.star = policy/rules/client/window.star;
accounts.star = policy/rules/client/accounts.star; config.json = policy/rules/config.json.

### 7.1 Where a card stands
- centreOverWholeWindow view.cpp:8938; popupLayer view.cpp:8972-8984; popupShown view.cpp:8988
- typedDialogStyle view.cpp:2021; ui_flags.mobile_top_dialogs read at src/main_ios.cpp:436, src/main_android.cpp:649
- kPopupKinds src/view.h:397-399; kModalKinds src/view.h:1193-1194; "modal" kind view.h@main:1077-1078
- policy modal modalCard src/view.cpp@main; _modals window.star@main:235-278

### 7.2 Look, dim and outline
- card look view.cpp:417-425, :550-554; Display role view.cpp:9765 (also :1584, :1652, :7639, :9035)
- dim view.cpp:8972-8984; dimDialogBackdrop view.cpp:1499-1510; help.dim view.cpp:9430-9438
- modalOutline view.cpp:1440-1480 (colour source :1445-1453)
- Prax dialog square: prax kit_theme.h:262-263; kit_menu.cpp:494-510, :867-885 (11.4, 11.5)

### 7.3 Escape, and what a card lets through
- FrameHost::route frame_host.cpp:2930; lock frame_host.cpp:2696-2711, :2945; session menu :2951; dismissModal
  frame_host.cpp:2956-2966, view.cpp:10786-10815 (cue :10790); openModal order view.cpp:10774-10783
- Disconnected pass-through frame_host.cpp:2790-2811, :2795; nothing open view.cpp:8091-8095
- selector input view.cpp:7531-7534, frame_host.cpp:3030-3063; ask/vault frame_host.cpp:3027-3029, view.cpp:7519-7522;
  Prax dialogs frame_host.cpp:3010-3011
- Prax press outside: prax kit_menu.cpp:177-183, :826-831; ui.cpp:1550-1551

### 7.4 Shared values
- readMessageCard src/window_app.cpp:417; C++ struct src/window_app.h:181-196; window.star:1104; accounts.star:8-18
- config.json message_card, ui_style, transcript_style blocks

### 7.5 Disconnected card
- disconnectedCard view.cpp:9027-9035; disconnectedHolds src/view.h:1166
- linkLost src/sync/client.cpp:32-34; kQuietMs src/sync/client.h:30; status line client.h:28-33
- kDisconnectedGraceMs src/sync/disconnected.h:23 (DisconnectNotice :5-23; disconnected.cpp:6-20); heardOnce
  frame_host.cpp:2339; Enter under the card frame_host.cpp:2984-2987

### 7.6 Lock card
- lockScreen view.cpp:7607, keys :7647-7649; lockScreenTakes frame_host.cpp:2696-2711 (:2705-2707)
- iOS triggers src/main_ios.cpp:22-26; --locked src/main.cpp:21, :248; words src/client_lock.h:98-111; kLockInput
  client_lock.h:99-103
- lock_idle_minutes window.star:979; kLockIdleMinutesDefault src/window_app.h:120

### 7.7 Ask card
- askCard view.cpp:7428; secretDialog view.cpp:7354; selectors go view.cpp:1633-1640; selectorModalCard view.cpp:1517
- askLine view.cpp:10747-10750; askPill view.cpp:7480-7501; paste gives view.cpp:7463-7475; askValue view.cpp:10752-10761
- give cue modalCue view.cpp@main (#996)

### 7.8 Vault pages
- secretDialog view.cpp:7354-7416 (title :7379; keys :7398-7399; mask/reveal :7412-7416); /secrets not in help
  window.star:112

### 7.9 Server dialog
- serverDialog view.cpp:8304-8358 (square :8318); AskedServer src/main_ios.cpp:156, src/main_android.cpp:477;
  change_server view.cpp:9661; field cut kFieldChrome @main (#979)

### 7.10 Policy modals
- window.star@main:235-278 (_MODAL_DEFAULTS, _modals), :1103-1109 (Command-W), :1018; config.json@main ui_flags
  archive_clean_session_without_asking; sounds.modal_open, session_close config.json@main:156-185
- /logout modal `modalCard` src/view.cpp:8244; /logout window.star:1372-1374,
  view.cpp:6152-6156

### 7.11 Account picker
- accountSelector view.cpp:1533-1627 (height cap :1539-1549; rows :1559-1627; roles :1597; focus :1619-1625);
  Part::SelectorCard view.cpp:417-430; SelectorBackground :409-416
- accounts.star:25-45 (signed-out), :64-67 (keys, reveal); window.star:1089-1090, :1257-1259
- picks frame_host.cpp:1840-1850 (sign_in_on_select), view.cpp:1405, :1413-1415; arrows frame_host.cpp:2990-3009
- /account <name> view.cpp:8769-8799; /select rename window.star@main:79-106, :1107-1111, :1144-1148
- accountPanel view.cpp:1633-1667 (not vanilla)

### 7.12 Accounts dialog
- accountDialog view.cpp:7945-8031 (rows :8003-8026; cut :8006-8015; switch cue :8031); accountMenuRows
  src/account_menu.h:61; kCardChrome @main (#976)

### 7.13 Limit offer
- limitPanel view.cpp:1230-1250; window.star:1053-1083

### 7.14 Help sheet
- helpSheet view.cpp:9422-9523 (layer :9430-9438; card :9443-9462; rule :9297; close gap :9497; version size :9523);
  fit view.cpp:9136-9145; helpInput view.cpp:10838-10905 (keys :10854-10871)
- _help_sheet window.star:446-531, :726, :764-791; rows :125-155, :585-724; _pc_keys :418
- help_sheet.cpp:120 (read), :275 (helpType), :298-305, :312, :346, :375-381, :437; fallbacks help_sheet.h:49-67

### 7.15 The drop menus' shared look
- layoutAccountMenu src/account_menu.h:160-178 (gap :164); kMinRowHeight account_menu.h:139; AccountMenuStyle
  :116-128; placeFixed view.cpp:7665; placeRow view.cpp:7764-7789; text inset view.cpp:7817-7819; role view.cpp:175,
  :7301-7302; ellipsize account_menu.h:180

### 7.16 Session menu
- sessionDropMenu view.cpp:7797-7861 (light :7811-7812, :7858-7859; closes :7803-7807); routeSessionMenu
  view.cpp:10296-10542 (keys :10436-10542); opening view.cpp:10544-10574; pointer :10593; frame_host.cpp:2945-2951
- sessionRows src/sync/tab_sessions.h:57-79 (kSessionLabelChars :78)
- @main: window.star@main:720-760, :1181; view.cpp@main:9679, :9845, :9881 (cues)

### 7.17 Load
- R152 only; PR #986 unmerged

### 7.18 Account menu (touch)
- accountDropMenu view.cpp:7896-7936; routeAccountMenu view.cpp:10618-10693 (double tap :10634; open cue :10658; switch
  :9508); addKeyRows view.cpp:10274; kTouchMenuKeys src/touch_keys.h:25-33; phone anchor view.cpp:1175
- accountDropdown view.cpp:1940-1969 (not vanilla)

### 7.19 Model and effort pickers
- window.star:1154-1206; selectorAction view.cpp:1363-1415

### 7.20 Phone list and back bar
- phoneMenu view.cpp:1012-1094 (gap :1038, padding :1039, rows :1063, :1080, none :1045-1047); phoneBack
  view.cpp:1144-1192 (room :1145-1146); _phone window.star:936-950; FingerScroll frame_host.cpp:2829; kLinePitch
  src/style.h:25; tab cue view.cpp:8121

### 7.21 Find bar
- findBar view.cpp:4189-4263 (gap :4193, padding :4194, field :4203, refreshFind :4241); window.star:1287-1295;
  kMaxMatches src/transcript_find.h:41; wrap transcript_find.cpp:157-167; closes view.cpp:8518-8519

### 7.22 Terminal key row
- src/remote_terminals.cpp:223-247; RemoteTerminals src/main_ios.cpp:386

### 7.23 Attachment tray
- attachmentStrip view.cpp:1719-1792 (corners :1736, glyph :1787-1792); remove view.cpp:7047

### 7.24 Voice
- menuTalk view.cpp:1099-1140 (padding :1104, kTail :1117); promptMic view.cpp:1811-1824; VoiceWindow
  src/main_ios.cpp:675; docs/voice.md

### Later additions (indexed to v1.0.62)
- 7.1 popup and modal kinds incl. "archived": src/view.h:397-399, :1193-1194.
- 7.10 modal defaults and declarations: policy/rules/client/window.star:313-358; no buttons (refused): src/window_app.cpp:252-254; card drawn with title and lines only: src/view.cpp:8272-8287; Enter answers (plain Enter, press only): src/frame_host.cpp:2971-2982; Escape and press outside back out: src/view.cpp:10785-10802; cues: src/view.cpp:10193-10219 (modalCue, answerModal); archive's close-cue path: src/frame_host.cpp:1733-1749.
- 7.11, 7.19 choices are the session's own (R224): AGENTS.md "Sessions" (v1.0.23), #1035; FrameHost::setAccount, Hub::set (tests/sync/sync_test.cpp settings_are_the_sessions_own).
- 7.16 opening step and wrap: src/session_menu.h:196-218 (command), :292-298 (wrap), :222-250 (tabStep lights the shown row); ui_flags.session_menu_wrap_sessions true policy/rules/config.json:704; window.star:818-830.
- 7.17 Load: one path for Command-L and /load src/view.cpp:899-919 (`openArchivedSessions`), :6136-6143 (`/load` delivery), :8888-8890 (Command-L); standard selection dialog `accountSelector` src/view.cpp:1533; `choice_kind == "load"` window.star:1161-1215; pages src/frame_host.cpp:3232-3256 (`stepArchived`), :1750-1759 (`askArchived`); load src/frame_host.cpp:1760-1784 (`loadSession`); Escape plays cancel src/view.cpp:10785-10802.

## 08 Indicators, motion, scroll

## 08 Sources (v1.0.62)

### 8.1 Rules every animation shares
- idleAnimation: src/view.cpp:1294-1299
- saving power (low power, battery): src/main.cpp:805, :1175
- idle_animations, battery_animation_idle_seconds: policy/rules/config.json:408-409; fallbacks src/window_app.h:221-222; range src/window_app.cpp:638
- glyph birth and person flash read only Reduce Motion: src/view.cpp:3061, :3088, :5196, :6333
- HDR gain clamp and rounding: src/view.cpp:3067, :5203, :6359
- Reduce Motion per platform: prax c99549fe app_win32_window.cpp:141-143 (Windows), app_shared_linux.cpp:248 (Linux), app_android.cpp:223-224 (Android)
- Dashboard key scrolls ignore Reduce Motion: prax html_view.cpp:1428-1431, :1645; nexus glide reads none: src/scroll_glide.cpp (no Reduce Motion reference)

### 8.2 The connecting pulse
- phase Connecting: src/frame_host.cpp:799; starts Connecting src/frame_host.cpp:2000
- placement by panels: window.star:906-922; Status panel src/view.cpp:9651-9654; Dashboard line src/view.cpp:2534-2536
- connectingMessage: src/view.cpp:6405-6421; gain promptPulseGain(true, 1) src/view.cpp:6346-6360, used at :6423
- caret_* keys drive promptPulseGain only (selection fill :6700, Connecting :6024); caret light PipPulse::opposite src/view.cpp:6392-6395 (settlements S2)

### 8.3 Glyph birth
- lightNewText, glyphLight: src/view.cpp:3057-3101; off at peak 1 src/view.cpp:3088-3089
- runs per packet: src/view.cpp:3091-3094; birth spacing and stagger cap :3096-3097; gain :3063-3067; expire :3103-3107
- quoted text not lit: src/view.cpp:5011
- keys: policy/rules/config.json:314-316, :501; ranges src/window_app.cpp:657-659

### 8.4 The person flash
- flash record and gain: src/view.cpp:5194-5205; press sites src/view.cpp:6301-6305, :6331-6334
- keys: policy/rules/config.json:349-350; ranges src/window_app.cpp:661-662

### 8.5 The overlay's show and hide
- carryOut: src/main.cpp:342-433; trace src/main.cpp:1349-1375
- veil and unpaced frame: src/main.cpp:414-424; reveal and open cue src/main.cpp:1355-1369
- opacity in one step: src/main.cpp:422, :1359; ordered out at once src/main.cpp:377; hide path src/main.cpp:356-391
- hotkey during a veiled show hides: src/main.cpp:1242
- AppKit animation off: src/platform_mac.mm:449
- key check 0.5 s: src/main.cpp:294 (kKeyCheckSeconds)
- target (origin/main, #996 21ec30c5): src/toggle_motion.h (kLead :93), src/toggle_motion.cpp:27-30 (ease), src/platform_mac.mm scaleOverlay, policy/rules/config.json:588-590, range src/window_app.cpp:1146-1147; AGENTS.md@main:94 (R006)

### 8.6 macOS transition activity
- prioritizeOverlayTransition: src/platform_mac.mm:259-271 (floor :266, reason and options :262-263); called src/main.cpp:355

### 8.7 How scrolling feels
- touch drag scrolls: AGENTS.md "Phones and tablets" (R015)
- toolkit wheel/trackpad: 11-sources 11.7

### 8.8 The transcript
- no scrollbars, overflow: src/view.cpp:246-248, :330-347
- follow end: src/view.cpp:5395-5396; anchoring src/view.cpp:344-347
- prompt key to end: src/view.cpp:6074-6076, :5394-5402; cutFollow src/view.cpp:9926
- keepScroll, leaveTranscript: src/view.cpp:2348-2427
- hide mode anchor: src/view.cpp:2429-2449, :5437-5467
- keys: window.star:1241-1247; ScrollTranscript src/view.cpp:8690-8704
- scroll_page_fraction: policy/rules/config.json:492

### 8.9 Reveal
- output selection: src/view.cpp:5469-5489, :5570-5574
- find: src/view.cpp:5491-5522 (third :5518), :4182-4184
- picker row: src/view.cpp:1992; selected tab src/view.cpp:2261-2267

### 8.10 The help sheet
- helpInput: src/view.cpp:10837-10877 (keys :10865-10871, page step :10846, notch :10875)
- scrollHelp: src/view.cpp:10820-10834; opens at top src/view.cpp:10737

### 8.11 The Dashboard glide
- GlideScroller: src/scroll_glide.h, src/scroll_glide.cpp (hold :177-195, hide :226-241, pan :249-306, rest :310-340)
- values per frame: src/view.cpp:9810; src/board.cpp:370-377, :581
- scrollEvent: src/board.cpp:1192-1235 (interrupt :1227-1232)
- keyDirection: src/board.cpp:1143-1154; Command-Up/Down as Home/End src/board.cpp:1176-1188
- ui_scroll: policy/rules/config.json:719-728; window.star:1100; src/window_app.cpp:881 (decay range :1007); UiScroll{} src/ui_settings.h:54-59 via cmake/ui_defaults.cmake; constants src/scroll_glide.h:52-66

### 8.12 The phone's list of AIs
- FingerScroll: src/finger_scroll.h (constants :29-35), src/finger_scroll.cpp (compiled ui_scroll :53-54, :194; stop :185)
- wiring: src/frame_host.cpp:2829-2871; drawn src/view.cpp:1012-1042; list window.star:941-967

### 8.13 A finger on Android (TouchPan)
- src/touch_pan.h, src/touch_pan.cpp:13, :101, :134, :153; used src/main_android.cpp:692-697; touchPans src/view.h:1082

### 8.14 Tap slop
- watchTap: src/frame_host.cpp:2741-2772; kTapSlop src/frame_host.cpp:2731
- PromptTap::kSlop: src/soft_keyboard.h:48

## 09 Sound

## 09 Sources (v1.0.62)

Paths: view.cpp = src/view.cpp; view.h = src/view.h; frame_host.cpp = src/frame_host.cpp; main.cpp = src/main.cpp;
window_app.* = src/window_app.*; window.star = policy/rules/client/window.star; config.json = policy/rules/config.json.

### 9.0 What nexus sounds like
- slot values config.json:145-278; copy default window_app.h:140
- cue on the press: AGENTS.md@main:180-181 (LOCKED rules 3-5); cut fade and duck src/ui_audio.cpp:125-145
- cancel character AGENTS.md@main:99; close cue AGENTS.md@main:97

### 9.1 How a cue's value reaches the window
- `"sounds": config.get("sounds", {})` window.star:1092
- readSurface window_app.cpp:720-793 (reset :728, slots :786-793); invalid answer window_app.cpp:1186
- field defaults src/ui_audio_cue.h:25-32; policy read before the window runs main.cpp:1898
- @main: readSurface slots and parts window_app.cpp@main:710-765; copyChirp window_app.h@main:138

### 9.2 The cue format
- Chirp defaults src/ui_audio_cue.h:26-28; kChirpMostNotes :34; ranges window_app.cpp:764-776
- gain 0 opens nothing src/ui_audio.cpp:34; packing src/ui_audio_cue.cpp:9-20; length :52
- @main: shape fields and ranges window_app.cpp@main:715-729; parts window_app.cpp@main:733-757;
  kChirpMostParts src/ui_audio_cue.h@main:35; packShape src/ui_audio_cue.cpp@main:24-30; docs/policy.md@main:1391

### 9.3 The synth
- strike src/ui_audio_cue.cpp:102; notes :104-111; partials :114; swell :116-117
- @main: shaped envelope, sweep, noise, end fade src/ui_audio_cue.cpp@main:68-96

### 9.4 The slots
- slots window_app.cpp:786-793; values config.json:145-278 (cancel :146-160, close :161-202, confirm :203-208,
  dialog :153-158, discard :159-164, hold :165-167, nudge :168-175, open :176-181, ready :182-187, send :188-193,
  startup :194-200, step :201-206, tab :207-212); copy window_app.h:140
- @main: config.json@main:134-260 (cancel :135, chick :143, modal_open :156, session_menu_open :165,
  session_close :171, session_new :239, step :254); window_app.h@main:138-144
- rulings R178, R180-R184; tests/window/test_ui_audio_cue.cpp@main cancelLetsGo (cancel length halved, comment :297-298)

### 9.5 The event-to-cue map
- overlay: launch main.cpp:1118-1129; show main.cpp:1367; hide main.cpp:367; windowed main.cpp:1079-1080;
  @main reversed hide main.cpp@main:411, shown-only close :367
- prompt: nudge view.cpp:6117-6126; hold :6284-6286; send :6288-6297, :6311-6325; echo frame_host.cpp:705-721,
  count :1794, take :1914-1915; window commands view.cpp:6270-6273
- tabs: tab cue view.cpp:8114-8123 (@main :8114-8129 skips a gone tab); discard view.cpp:8705-8715;
  ready frame_host.cpp:693-696; Command-W view.cpp:8840-8870; Command-N view.cpp:8883-8887
- @main: chirpClosed view.h@main:504, view.cpp@main:8190, frame_host.cpp@main:1640, :1652; chirpNewSession
  view.h@main:507, frame_host.cpp@main:2097; openModalCard/open_cue view.cpp@main:9516-9521; _modals
  window.star@main:246-278
- copy: frame_host.cpp:3012-3020, :3095-3100; view.cpp:7069-7074, :8674-8687, :967-970
- modals: dismissModal view.cpp:10786-10790; frame_host.cpp:2955-2966; view.cpp:1366-1368, :10860-10861, :10897-10898;
  picker confirm view.cpp:1404-1405; popover confirm frame_host.cpp:1841-1842; account dialog view.cpp:8029-8032;
  dialog cue view.cpp:8133-8137; step view.cpp:1602-1607, :1987-1990; logout modal view.cpp:8244
- @main: modalCue view.cpp@main:9524-9540; accept sites view.cpp@main:6977, :7033, :7469, :7799; AGENTS.md@main:258
- menus: session menu open view.cpp:10545-10572; step :10483-10531, :10589-10593; pick :10415-10428; Escape :10532-10535;
  touch account menu :9441-9474, :9490-9492, :9494-9510; ends src/session_menu.h:174-184
- @main: stepCue view.cpp@main:9645-9647; keyboard open :9681; click open :9883; pick :9750; Escape menu_close :9847;
  touch menu_open :9970; AGENTS.md@main:352-358
- rulings R022, R047, R053, R054, R175, R177, R179-R187

### 9.6 Playing a cue
- View::chirp view.h:530-532; App::play main.cpp:188; UiSounds::play src/ui_sounds.cpp:11, :42-46; clients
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
- lock view.h:529-532; hand-over main.cpp:885-887
- /quiet window.star:1329-1330, help row :463; clears draft view.cpp:6270-6273; scope frame_host.cpp:1680-1687,
  src/sound_choices.h:5-10; refusal src/ui_sounds.cpp:32; files src/ui_sounds.cpp:15-25; set before each cue :44;
  quiet closes src/ui_audio_session.cpp:9-12; no home src/ui_sounds.h:28-30

### 9.9 System notification sounds
- notification_sound frame_host.cpp:2452; when active src/notice_look.h:18-21
- macOS src/platform_mac.mm:611; iOS src/platform_ios.mm:146; Linux src/desktop_notify.cpp:414-415;
  Windows src/notice_tray.h:27-30; Android sets no host.notify (src/main_android.cpp)

### Later additions (indexed to v1.0.62)
- 9.4 values: policy/rules/config.json sounds (cancel :137-144, modal_open :158-166, session_menu_open :167-172, session_close :173-, select :262-267, tab :268, session_new :241-); menu_open/menu_close slots src/window_app.cpp:789.
- 9.5 archive and clear Enter play select alone: window.star:352-356 (`accept_cue` "select"); src/view.cpp:10193-10219; src/frame_host.cpp:1745-1747. Load uses the selection dialog's cues (`accountSelector` src/view.cpp:1533; cancel on Escape src/view.cpp:10790).

## 10 Keys and behaviour

## 10 Sources (v1.0.62)

Paths: window.star = policy/rules/client/window.star; conversation.star = policy/rules/server/conversation.star;
client.star = policy/rules/client.star; config.json = policy/rules/config.json; C++ under src/.

### 10.1 How keys are read
- chord parser window_app.cpp:27-54 (modifier words :27-40); Command/Option by position style.h:91-92, :99-100
- Option by position @main #941 (5ff8dba6) style::kOption
- once per press View::uiKey view.cpp:1256-1262; captureShortcuts view.cpp:7540-7541; repeating_keys window.star:1311
- mac mode edit_keys.h:64-84, editKeyTaken frame_host.cpp:2879-2910, captures first :2892-2900; _ui_keys window.star:431-443
- ui_flags.mac_mode config.json:701; ui_keys.copy/cut config.json:678-679
- refused answers window_app.cpp:921-947; hide_on_blur :938-940; defaults generated cmake/ui_defaults.cmake
- AGENTS.md@main:342-343 (R162, R164); :180 (R175); window.star:1306-1308 (R165, R166)

### 10.2 Keys on every tab
- window event bindings window.star:980-999; window_keys window.star:812-837; hide_mode_keys :275; help_keys :383
- tab_navigation :804-807; tab_reorder :808-809; reload_dashboard_keys :212, :810-812; help fallbacks :493, :501
- captured ahead view.cpp:8057-8072; move_tab model.cpp:315-321
- Command-Up/Down, Command-Option-Up/Down window.star@main:737-738, :568-570 (#941, #996); Command-L #986 (open)
- Alt-Shift-= arriving as "=" window.star:414-415; iOS "+" view.cpp:2247-2251, main_ios.cpp:390
- AGENTS.md@main:117, :122, :127, :136, :371

### 10.3 An AI tab: sessions, pickers, accounts
- AI bindings window.star:1000-1012, :1067-1090, :1147-1260; model_effort_keys config.json:22, window.star:270
- account_shortcuts window.star:1007; account_picker_shortcuts config.json:20; account_switch_keys config.json:21
- Tab completion window.star:1213-1230; Enter on /model, /effort :1154-1156; picker drops bindings :1161-1212
- limit_choice_keys window.star:1071-1081; signed-out Escape :1084-1085
- new_session view.cpp:8883-8887, frame_host.cpp:2250-2302, sync/tab_sessions.cpp:19
- close_tab view.cpp:8840-8868; AI group not closable window.star:871-875
- archive_session @main window.star:1367-1369, :409; _SESSION_MENU_PASSES @main :936 (#944, #1003, #996)
- AGENTS.md@main:98, :129, :350-362 (R130, R145-R151); R152 live 2026-12-05

### 10.4 The transcript and find
- transcript_scroll_keys window.star:1241-1247 (help copy :658-660); output_selection_keys config.json:26, window.star:802,
  :1052-1054; copy_message_keys config.json:29, window.star:804
- transcript copy frame_host.cpp:3013-3021, edit_keys.h:90-94; typing drops selection frame_host.cpp:3022
- pointer frame_host.cpp:3093-3124 (drag :3093-3103, double-click :3107-3117, click :3118-3124, link :3102-3103)
- find bindings window.star:1287-1295
- AGENTS.md@main:371 (R167); window.star:712-713

### 10.5 The tab strip by pointer
- click and home view.cpp:8110-8113; tab cue :8115-8121; drag model.cpp:315-321; session menu click view.cpp:10544-10574;
  touch never shows it view.cpp:10296; tablet drag prax kit_choice.cpp:67, :820-823 (11.6)

### 10.6 Terminal tabs
- capture view.cpp:8057-8072; Escape to the shell view.cpp:8083-8086; Command-Escape taken :8081-8082
- terminal keys prax terminal.cpp:1054-1100, :1480-1560; AGENTS.md:129, :154

### 10.7 The sprint tab
- board keys board.cpp:1143-1188 (scroll :1149-1152, Command-Up/Down :1176-1188); page gets unbound keys
  frame_host.cpp:3130-3138; keyboard path prax html_view.cpp:1407-1425; board forward board.cpp:1197-1236

### 10.8 The overlay: keys the system sees
- overlay_hotkey config.json:119-122, window.star:602, :977; Command-Q platform_mac.mm:287-294; Alt-F4 main.cpp:1298-1304
- Command-Escape forward main.cpp:789-799, key_forward_mac.mm:10-27; Command-H release main.cpp:801-802,
  key_forward_mac.mm:32-48; app menu prax app_appkit.mm:55-68, app_appkit_menu.mm:208-238
- app switcher main.cpp:768-776, :999-1004; help Command-Q macOS only window.star:704-705

### 10.9 Phones and tablets
- touch rows touch_keys.h:24-29, view.cpp:10274-10291; phone rows window.star:955-959; _phone window.star:941-968
- hardware keyboard frame_host.cpp:2743; tap ends editing frame_host.cpp:2741-2786; no Escape hide main.cpp:1938-1939
- first frame main_ios.cpp:435-437, :665, :671; main_android.cpp:647-650, :770; mobile_tap_ends_editing config.json:695
- help close box view.cpp:10879-10901; key row remote_terminals.cpp:243-249

### 10.10 Keys still to build
- link frame_host.cpp:3102-3103; transcript control :3067-3088; Details view.cpp:2061-2069; selection start
  frame_host.cpp:3093-3124; vault reveal view.cpp:7412-7416; change server view.cpp:9661; 00 §0.2.12 list

### 10.11 Who gets a key first
- FrameHost::route frame_host.cpp:2930-3160: notices :2936-2942; lock :2945, :2696-2711, view.cpp:7647-7649; session
  menu :2541, view.cpp:10436-10541; modal Escape :2674-2686, dismissModal view.cpp:10786-10819, openModal :10774-10784;
  help :2560; Disconnected :2384-2417; picker rows :2567-2586; copy :2590-2598; picker :2611-2627
- bindings view.cpp:7516-7558, _bind window.star:867-868; overlay Escape view.cpp:8083-8098
- ui_keys config.json:681-684; dismiss fallback frame_host.cpp:2917
- session menu silent Escape @main (R187); settlements S10

### 10.12 The prompt's focus
- view.cpp:7247-7249; _phone focus_prompt window.star:947; prax ui.cpp:1255-1261

### 10.13 What passes over a modal
- no bindings view.cpp:7521-7523; over selector view.cpp:7531-7534; pointer frame_host.cpp:3030-3057;
  session menu outside session_menu.h:7-14; AGENTS.md:330

### 10.14 The overlay hides by itself
- OverlayRules::observe overlay.cpp:21-32; keyCheck :34-40; Linux switch :46-62, main.cpp:996-997; app switcher
  main.cpp:999-1004; macOS activation platform_mac.mm:187-195; Windows main.cpp:1006-1012; launcher main.cpp:777-786
- hand-off overlay.cpp:68-70, main.cpp:369-383; hide_when_apps_open config.json:91, window.star:1115

### 10.15 Slash commands
- _COMMANDS window.star:191-230; _NEXUS_COMMANDS :232; prompt_commands :1131, :1136; _UNLISTED_COMMANDS :112;
  _REMOVED_COMMANDS :99; _command_problem :141-149
- server commands conversation.star:50-164 (/usage :55-86, /goal :87-93, /compact and /clear :94-97, /info :104-130,
  /model :131-164); _PURCHASE_COMMANDS :42
- /help view.cpp:6127-6143; /account, /select window.star:1255-1259, view.cpp:8769-8809; /logout window.star:1372-1375,
  view.cpp:6152-6162; /secrets view.cpp:6080-6095; /stop window.star:1336-1337; /close :1368-1369;
  /restart :1094-1097, view.cpp:6170-6181; /quit window.star:1342-1343; /quiet :1329-1330; /clear signed out
  window.star:1370-1371, view.cpp:6144-6151; /goal cue view.cpp:6316-6325
- /account and removed @main window.star:125, :176 (#973); /name @main conversation.star:159 (#942)
- R093, R144, R153-R155, R157 (appendix-rulings)

### 10.16 How a typed line is tested
- prompt_key window.star:1314-1431; promptKey view.cpp:6074-6334 (/secrets :6080-6095, /logout :6163-6168,
  /restart :5821-5832, limit :5771-5775)

### 10.17 Window actions
- View::shortcut view.cpp:8646-8905: select_tab :8736-8744, select :2037-2050; move_tab :8746-8752; zoom :8824-8828,
  client.star:4-7; stop src/view.cpp:8879-8881, frame_host.cpp:2211-2222, view.cpp:6182-6191; close_tab :8840-8868;
  open_terminal :7816-7822; hide_mode :7972-7973; help :7975-7978; reload :7979-7984; scroll :7867-7881;
  selection :7826-7840, :7807-7813; copy_message :7851-7866
- double-click frame_host.cpp:3107-3117, quoteIntoPrompt view.cpp:10007-10034; copy selectedReplyParts view.cpp:9953
- close cue @main #996 (R180)

### 10.18 Limits
- frame_host.h:265-268; reply_images.h:56; view.h:633; tab_order.h:187; terminals.cpp:213; remote_terminals.cpp:196;
  native_tabs.cpp:13; terminal_launch.h:53; voice/voice_turn.h:64-65; board.cpp:48; main.cpp:291, :298;
  sync/attention.h:45

### 10.19 Notifications
- sync/attention.h:1-12; viewing main.cpp:2115, frame_host.cpp:2408-2412; stepAttention frame_host.cpp:2407-2456
  (name :2072-2078); click main.cpp:1205-1211; noticeLook notice_look.h:18-21
- config.json:48, :90, :530, :700-703; window.star:1114
- macOS platform_mac.mm:531-626; Linux desktop_notify.cpp:402-423; Windows platform_win.cpp:215-390
- per-session click @main #968 (39209da3)

### 10.20 Launch, the hotkey, hiding and quitting
- launch main.cpp:1079-1142, restart show :1131-1139; overlay event window.star:976-977; overlayBinding
  window_app.cpp:1352-1371; re-check main.cpp:1103, :1254-1262; Wayland toggle main.cpp:1105-1117, :1197-1203
- OverlayRules::hotkey overlay.cpp:13-15; portal hotkey_portal.cpp:26, :28, :293
- failure main.cpp:1118-1141, platform_win.cpp:126, platform_linux.cpp:51, platform_mac.mm:257
- hide main.cpp:355-388; quit main.cpp:1885-1886, view.cpp:6264-6269; --windowed main.cpp:191, :1935-1939
- flags config.json:691-699; uses main.cpp:1050, :355, :757, :983, view.cpp:9811, main.cpp:1346

### Later additions (indexed to v1.0.62)
- 10.2 Command-L archived_sessions: policy/rules/client/window.star:832-835, bound on an AI tab :1237-1240.
- 10.3 Command-Up/Down opening step and wrap: src/session_menu.h:196-218; load and create one at a time, pending page: src/frame_host.cpp:1760-1784; AGENTS.md "Sessions" (Command-L bullet).
- 10.11 Escape order (help, modal, archived, secret, server, ...): src/view.cpp:10774-10783; key routing order: src/frame_host.cpp:2946-2983.
- 10.15 /load: window.star:221 (_COMMANDS), :1338-1341 (prompt_key); src/policy/host.cpp (Delivery::Load); src/view.cpp:6136-6143. /agents: window.star:197; policy/rules/server/conversation.star:105-172. Per-session /model, /effort, /account: AGENTS.md "Sessions" (v1.0.23), #1035.
- 10.16 order: window.star:1324-1368.

## 11 Toolkit

## Sources for 11-toolkit.md

Prax paths are relative to the pinned Prax tree (`77764d7c`).
nexus paths are `v1.0.62` (`0e5d52b9`).

11 (intro): CMakeLists.txt:112-153 (FetchContent prax, c99549fe); lib/studio/kit/src/kit.cpp:460-471 (control heights in kit px); src/view.cpp:9685 (nexus's own scale k).

11.1: lib/text_edit/src/text_edit_command.cpp:196-225 (one key map); :117-130 (Backspace by code point, emoji whole); :132-159 (word after/before); :14-47 (word = UAX 29 segment starting with letter/number/connector; Han/Hiragana runs); :208-211 (Control/Super Home/End; word delete); :215-221 (A/C/X/V with Super or Control); lib/text_edit/src/text_edit_motion.cpp:390-393, :406-407, :484-489; lib/ui/src/ui_text_edit.cpp:311-312 (Up/Down multiline only); :343-351 (password delete; Enter in area); :356-375 (copy/cut/paste; Z/Shift-Z fall to default: no-op); :480-483 (Enter inserts line feed); lib/studio/kit/src/kit_input.cpp:1021-1040 (field history Up/Down); lib/ui/src/ui.cpp:1180-1200, :1262-1265 (unclaimed Page keys scroll); lib/app/backends/appkit/src/app_appkit_window.mm:999-1002, :1053-1056 (Command chords skip interpretKeyEvents; doCommandBySelector no-op: no Emacs keys); lib/app/backends/appkit/src/app_appkit_input.mm:215-226 (Option=Alt, Command=Super); lib/app/backends/win32/src/app_win32_input.cpp:240-253 (Alt=Alt, Win=Super); src/edit_keys.h:17-18, :65-86 (mac mode rewrites); src/frame_host.cpp:2879-2915; src/view.cpp:7052-7054 (submit/queue/force_send captured ahead of the area); src/view.cpp:8664-8672, policy/rules/client/window.star:807 (find bar Enter/Escape).

11.2: lib/ui/src/ui_text_edit.cpp:377-425 (clicks 1/2/3/4, drag by unit, shift-click); lib/text_edit/src/text_edit_command.cpp:164-180 (double click = segment); lib/ui/src/ui_text_edit.cpp:609-617, :673-676 (no auto-scroll timer); lib/ui/src/ui.cpp:1554-1556 (multi-click on same node); lib/app/backends/appkit/src/app_appkit_window.mm:816; lib/app/backends/uikit/src/uikit_view.mm:496; lib/app/backends/win32/src/app_win32_input.cpp:126-129; lib/app/backends/shared/src/app_shared_linux.h:48-49; lib/app/backends/android/src/android_input.h:54-56 (click thresholds); lib/ui/src/ui_text_edit.cpp:430-445, :636-670 (composition as ordinary text, commit, focus loss); lib/ui/src/ui.cpp:1219-1223 (composing keys go to focus only); lib/studio/kit/src/kit_input.cpp:1081 (placeholder hidden); lib/app/backends/appkit/src/app_appkit_window.mm:1038-1045, :1125; src/view.cpp:8087-8100 (nexus checks composing); lib/ui/src/ui_text_edit.cpp:233-244 (paste normalisation), :356-367, :651-655; lib/ui/src/ui.cpp:2901-2909 (async paste); src/view.cpp:7055-7072 (nexus captures paste, quote copy/cut).

11.3: lib/ui/src/ui.cpp:1213-1270 (routeKey: capture, claim, Tab, Enter/Space, scroll; focus visible on non-modifier key); :1544 (pointer press hides focus ring); :1115-1148 (focusStep pre-order, focus scope); :1591-1592 (pointer activation on release inside); lib/ui/src/ui_text_edit.cpp:449-498 (keys the edit claims); lib/studio/kit/src/kit_button.cpp:225; kit_choice.cpp:782, :836; kit_menu.cpp:577; kit_input.cpp (focusable controls); lib/studio/kit/src/kit.cpp:317, :326-334 (ring: 1 px accent outline, offset 1); lib/studio/kit/src/kit_input.cpp:160-165, :407, :458-462 (field border accent when focused); src/view.cpp:7540, :8058-8071 (window shortcuts captured on outermost node); src/view.cpp:7245-7249 (prompt refocused every frame); policy/rules/client/window.star:947 (phone focus_prompt false), :1231 (Tab bound only for completions); src/view.cpp:1061, :1078, :1185 (phone rows, back chevron: Ghost buttons).

11.4: lib/studio/kit/src/kit.cpp:17-19, :47-65, :303-318, :389-397, :445-453 (looks, disabled, hand cursor, fades); lib/studio/kit/src/kit_button.cpp:19-33, :55-84, :228, :236 (sizes, padding, border, label role, nowrap, icon sizes); lib/studio/kit/include/pr/kit_theme.h:255-263 (heights; kPrKitRadius 3 unused); lib/studio/kit/src/kit_icon.cpp:31-53, :88-89; lib/studio/icons/include/pr/studio_icon.h:98-99 (24 grid, stroke 2); src/view.cpp:1061, :1078, :1137, :1185, :1818, :1942, :2053, :2249; src/remote_terminals.cpp:237, :248 (variants nexus uses).

11.5: lib/studio/kit/src/kit_menu.cpp:36-46 (scrim 0.55, inset 120, width 420); :823-859 (prKitModal: Escape, outside press, focus move on open); :867-885 (prKitDialog header, close button first, body); :177-183 (dismissed: press outside portal and trigger); :291-321, :537-556, :540-545 (popover); :331-343, :380-418, :558-612 (menu, item look, arrows only with Closer); :494-510 (card style); lib/ui/src/ui.cpp:2048-2064, :2134-2160 (overlay and cover over whole root; placement); :3320-3326, :1550-1551 (pressed outside by layout ancestry); :665-667 (parentOf is layout parent); src/view.cpp:7945-8034 (account and sign-out dialogs, trigger = Part::Window), :1499-1510 (dimDialogBackdrop), :2021-2027 (typedDialogStyle: ui.dialog_width, dialog_inset, top on iPad), :7241-7249 (focus yielded to dialogs), :1960-1991 (account popover, leavesFocus), :1588-1624 (/select rows: Ghost buttons, lit row focused), :8006-8016 (nexus ellipsizes rows); src/frame_host.cpp:2990-3011 (slot picker arrows are nexus's; no window binding while an account dialog is up).

11.6: lib/studio/kit/src/kit_choice.cpp:67, :88-147, :683-765, :802-823, :834-853 (strip, tab, looks, overflow visible, shrink 0, drag threshold 4, drop caret, Left/Right); lib/studio/kit/src/kit.cpp:62-65 (tab looks); lib/ui/src/ui.cpp:1250-1254 (Escape cancels drag), :3291 (no pan while drag armed); src/view.cpp:2075-2176 (nexus restyles tabs, sets widths), :1890-1925 (mirrorMove), :2123-2124 (nexus cuts titles), :470-473 (no overflow on StripRow).

11.7: lib/app/include/pr/app_input.h:239 (line = 40); lib/app/src/app_event.cpp:54-59; lib/app/backends/appkit/src/app_appkit_window.mm:776-791; lib/app/backends/win32/src/app_win32_input.cpp:583-600; lib/app/backends/x11/src/app_x11_input.cpp:270-300, :455-461; lib/app/backends/wayland/src/app_wayland_input.cpp:229-278; lib/app/backends/android/src/android_input.cpp:315-324; lib/ui/src/ui.cpp:1081-1084 (smooth only for lines, not with reduced motion), :1166-1170, :1180-1210; lib/layout/src/layout_scroller.cpp:126-128, :170-174, :201-218, :243-247, :264, :303, :318; lib/layout/src/layout_scroller.h:38 (1500 ms); lib/app/backends/uikit/src/uikit_view.mm:338-352, :587-631 (panner, bounces NO, default deceleration); lib/layout/include/pr/layout_tree.h:116-117; lib/layout/src/layout_scrollbar.cpp:42-66; layout_scrollbar.h:16-18; layout_scrollbars.h:44-52; layout_scene.cpp:100-136; layout_style.cpp:1352-1361; lib/app/backends/appkit/src/app_appkit_window.mm:1292-1298; lib/app/backends/uikit/src/app_uikit.mm:625-626; lib/app/backends/win32/src/app_win32_window.cpp:145-151; src/scroll_glide.h:1-66; src/board.cpp:1197-1236.

11.8: lib/html/src/html_view.cpp:1167, :1174-1199 (scrollByKey), :1400-1431 (Tab, Enter, Space, smooth), :1461, :1602, :1645; lib/html/src/html_focus.cpp:48-79 (focusable elements); lib/html/src/html_style.h:80 (:focus-visible outline auto); lib/css/src/css_style.cpp:50-53 (medium = 3); lib/css/src/css_presentation.cpp:2922-2933; lib/layout/src/layout_paint.cpp:1619-1650 (outline follows radius); src/board.cpp:1197-1236 (keys passed to the page).

11.9: lib/layout/src/layout_paint.cpp:2478-2532 (highlight: square rect per fragment, glyph ink); lib/layout/include/pr/layout_tree.h:262-270; lib/layout/src/layout_paint.cpp:1047-1061 (sigma = blur/2, inset, order); lib/draw/src/draw_lower.cpp:1570-1611 (4 sigma, spread and radii); lib/path/src/path.cpp:526-542, lib/path/include/pr/path.h:65 (corner rect clockwise from top-left arc end); lib/path/src/path_stroke.cpp:623, lib/path/include/pr/path_stroke.h:53 (dash phase); src/view.cpp:898-942, :935, :6012 (nexus decreases the offset); lib/studio/kit/include/pr/kit_theme.h:262-263 (radius 3 never applied); lib/studio/kit/src/kit_panel.cpp:13-91; lib/studio/kit/src/kit_input.cpp:263-283 (area and field boxes), :407, :458-462, :546 (placeholder text4), :1072 (caret text1); lib/layout/include/pr/layout_tree.h:283 (caret 1 px); lib/text_edit/src/text_edit.cpp:1074-1082 (blink 0.5/0.5); lib/ui/src/ui_text_edit.cpp:703-715 (no blink with reduced motion); lib/studio/kit/src/kit_theme.cpp:28 (textSelection); src/view.cpp:1827-1843 (frameless), :253-261 (oneLineArea), :4197-4208 (find field Md), :7453 (secret field Lg), :7110-7120 (prompt selection).

11.10: lib/studio/kit/src/kit_theme.cpp:25-55 (Studio Dark palette), :91-119 (type scale, tones, wrap), :201-202 (SystemUi, Monospace generics); lib/studio/kit/src/kit.cpp:115-121, :398-443 (tone to slot; wrap auto resolves to role's; overflow-wrap anywhere); lib/studio/kit/src/kit_menu.cpp:40 (scrim not a slot); lib/studio/kit/src/kit.cpp:133-139 (scrollbar slots); lib/font/backends/coretext/src/font_coretext.cpp:81-84, :107-117; lib/font/backends/directwrite/src/font_directwrite.cpp:129-132; lib/font/backends/fontconfig/src/font_fontconfig.cpp:33-36; lib/font/backends/android/src/font_android.cpp:92-95; src/view.cpp:9688-9781 (windowTheme: slots nexus sets, overrides last, every role set), :174-176 (role reuse), :886-888 (textStyle wrap Auto), :896 (kStatusTone AxisZ), :6004 (+N caption), :1597 (selected Strong vs Caption); src/window_app.cpp:858-874 (ui_palette slots and #RRGGBB[AA]); policy/rules/client/window.star:1095; policy/rules/config.json:714-717 (ui_fonts empty; no ui_palette shipped).

11.11: lib/app/src/app_display.cpp:26 (default 1); lib/app/backends/appkit/src/app_appkit_display.mm:78-79; lib/app/backends/uikit/src/app_uikit.mm:95-101; lib/app/backends/win32/src/app_win32_display.cpp:200-210, app_win32.h:97; lib/app/backends/android/src/app_android.cpp:221-224; lib/app/backends/appkit/src/app_appkit_window.mm:1290; lib/app/backends/uikit/src/app_uikit.mm:623; lib/app/backends/win32/src/app_win32_window.cpp:141-143; lib/app/backends/shared/src/app_shared_linux.cpp:248, x11/src/app_x11_window.cpp:187, wayland/src/app_wayland_window.cpp:79; src/view.cpp:5911 (prUiDisplay headroom).

11.12: lib/app/include/pr/app_input.h:203-211 (four modifier flags, no Meta flag), :18-41 (PrAppKey_Meta key); lib/app/backends/win32/src/app_win32_input.cpp:89-90, :240-253; lib/app/backends/shared/src/app_shared_xkb.cpp:189-195 (AltGr = Alt key; Super = Meta key), :395-412; lib/app/backends/appkit/src/app_appkit_input.mm:24-28; lib/app/backends/appkit/src/app_appkit.mm:55-68 (main menu installed); lib/app/backends/appkit/src/app_appkit_menu.mm:91-121, :208-238 (application menu items and key equivalents); src/key_forward_mac.mm:31-49, src/main.cpp:801-802 (nexus removes Command-H); lib/app/backends/appkit/src/app_appkit.mm:480-488 (quit request); lib/app/backends/appkit/src/app_appkit_input.mm:323-345 (RegisterEventHotKey); lib/app/backends/win32/src/app_win32_input.cpp:216-236, :782-795 (scan code to layout VK; 0 = NotSupported; MOD_NOREPEAT; NotAllowed); lib/app/include/pr/app_input.h:409-413; src/style.h:89-100 (Alt = Command on PC).

11.13: lib/app/include/pr/app_window.h:30-68 (roles, decoration, backdrop); lib/app/include/pr/app_application.h:28-38 (Accessory); lib/app/backends/appkit/src/app_appkit_window.mm:456, :465-500 (overlay panel: status level, all spaces, no shadow; normal: titled, closable, resizable, miniaturizable), :1375-1400 (HUD material); lib/app/backends/appkit/src/app_appkit.mm:16-20 (accessory policy); lib/app/backends/win32/src/app_win32_window.cpp:17-19 (WS_OVERLAPPEDWINDOW), :1520-1531 (overlay topmost toolwindow noactivate), :1545, :700-725 (Acrylic, fallback opaque); lib/app/backends/win32/src/app_win32.cpp:410-425 (accessory owned by message window); lib/app/backends/x11/src/app_x11_window.cpp:160-170 (skip taskbar/pager), :187-192 (transparent needs compositor; Blur is opaque), :715-730, :790-801 (override-redirect, utility, above); lib/app/backends/wayland/src/app_wayland_window.cpp:79-84, :495-520 (layer shell or undecorated fullscreen; Blur opaque); lib/studio/app/include/pr/studio_window.h:134-138, lib/studio/app/src/studio_window.cpp:609 (decoration System by default); src/main.cpp:301-303 (overlayBackdrop), :2303-2337 (roles, transparent, Accessory); policy/rules/config.json:689-690.

11.14: lib/studio/terminal/include/pr/terminal.h:76-77 (10000), :131, :191-193; lib/vterm/include/pr/vterm.h:139; src/terminals.cpp:204-213 (nexus passes default); lib/studio/terminal/src/terminal.cpp:1045-1108 (alt sends Escape off Mac; clipboard, prompt and link modifiers), :1465-1533 (Command translations, claimKeys), :1535-1556 (Shift-Page scroll), :1765-1778 (wheel rows), :630-635 (title or name); lib/vterm/src/vterm.cpp:1381-1392 (OSC 0/2 title); lib/vterm/src/vterm_parser.h:57-59 (32 MiB string limit); lib/app/include/pr/app_input.h:24-37 (Left..Insert covers Enter, Escape, Backspace, Delete, Tab).

11.15: src/ui_audio_prax.cpp:1-31 (Prax output on Windows only, WASAPI by name); src/ui_audio.cpp:79-85 (48000/2 asked, format read back); lib/audio/backends/windows/src/audio_windows.cpp:25 (20 ms buffer), :47 (Pro Audio), :111-139 (default device, float32 at requested format, shared, event callback, AUTOCONVERTPCM), :156 (format = requested).

11.12 (main, see differs): prax@77764d7c lib/app/backends/appkit/src/app_appkit_window.mm:968-972 vs prax@c99549fe same file :968-971 (repeat only for NSEventTypeKeyDown); prax-77764d7c/lib/app/CMakeLists.txt:191-195 and lib/app/backends/appkit/tests/test_app_appkit_window.mm (new test); origin/main CMakeLists.txt:151 (pins 77764d7c). `diff -rq` of the two trees shows no other difference.

## Later revisions (R220, R228, R229; indexed to v1.0.62)

## w5-E sources (v1.0.62 file:line, by section)

- 0.2.5, 7.1, 11.5 (R229, toolkit dialogs in use): src/view.cpp:8165-8183 (dialogCard, prKitDialog); :8295-8296 (archivedDialog, prKitDialog "Archived sessions"); :7970 (accountDialog); :7379 (secretDialog vault pages); :8318 (serverDialog); :2021-2027 (typedDialogStyle); no guard test: tests/ has no prKitDialog or dialogCard
- 0.2.5, 7.10 (rounded modal): src/view.cpp:8241-8273 (modalCard, prKitModal, selectorModalCard); :7429-7443 (askCard); policy/rules/client/window.star:339, :358 (logout modal)
- 0.5.3, 3.1, 4.3.4 (R220, draws nothing on screen): src/window_app.cpp:720-727, :1579-1596
- 1.4 (help_keys a layer key): policy/native/src/ui_layer.rs:24
- 2.4 (sign_in_title not drawn): src/view.cpp:7964-7966, :7990 (heading account_title on the slot picker)
- 2.4 ("signing out" still in v1.0.23): src/frame_host.cpp:2041; src/sync/hub.cpp:4415, :4429
- 2.10 (server transcript lines still in v1.0.23): src/server/supervisor.cpp:974, :980, :988
- 2.21, 7.14 (no help key, R228; `/help` in Essentials): policy/rules/client/window.star:381-383, :457; tests/window/test_help_overlay.cpp:361, :819, :1384
- 7.3 (dismissal): src/view.cpp:10786-10805 (dismissModal kinds)
- 7.8 (vault pages): src/view.cpp:7354-7414 (dialogCard :7379; name buttons :7402, keys.previous/next wrap :7399-7400; reveal button :7412-7413)
- 7.9 (server dialog): src/view.cpp:8304-8364
- 7.11, 7.19 (selection dialog, no scroll): src/view.cpp:1517-1531 (selectorModalCard), :1533-1550 (accountSelector, height cap only, no scroll), :1558-1599 (rows)
- 7.12 (accounts list): src/view.cpp:7944-8028 (prKitMenu :8003, dialog_text_em :8013, accept cue :8025)
- 7.15 (dialog_text_em readers): src/view.cpp:8013, :8296
- 7.16 (session_menu_passes): policy/rules/client/window.star:847-848, :1312
- 7.17 (Load as standard selection dialog): src/view.cpp:1533 (`accountSelector`), :899-919 (`openArchivedSessions`); policy/rules/client/window.star:1161-1215 (`choice_kind` "load", `visible_rows`, `selector_wrap`); src/frame_host.cpp:1750-1758
- 11 (toolkit pin): CMakeLists.txt:144-148 (prax 77764d7c)
- 11.4 (no "Cancel" / "Sign out" buttons in v1.0.23): src/view.cpp (no such literal); buttons in modals :7143, :7153, :8026

## v1.0.62 additions (R230–R245)

- R230 (`ui_flags.paste_link_plain`): policy/rules/config.json:711; src/view.cpp (plain single-link paste)
- R231 (first-frame session switch): src/frame_host.cpp (`switchSession`)
- R232 (session menu Command-Enter / Command-Escape): src/view.cpp:10393 (`routeSessionMenu`)
- R233 (compact tab strip: height 52, tab_height 42): policy/rules/config.json:284, :293
- R234 (2/3rds knight rider bar + grey `+N` pill): policy/rules/config.json:479 (`scanner_share_percent`); src/scanner_glow.h:247-273 (`scannerFit`)
- R235 (peer talk default `"show"`): policy/rules/config.json:339
- R236 (Out of credits blue trying cursor & sibling clear): src/sync/credit_checks.h; src/server/supervisor.cpp
- R237 (`max_subagents` 1024): src/accounts/registry.cpp; src/policy/limits.h:68 (`childStallMs` 900000)
- R238 (blank line between held messages): src/model.h:77 (`kHeldJoin`)
- R239 & R240 (LOCKED `/usage` card, never waits): policy/rules/server/conversation.star:56-79 (`_usage_lines`); src/server/usage_lookup.h
- R241 (`/new`, `/terminal`, `/close`, Command-W last session `clear_session`): policy/rules/client/window.star:353-356, :1346-1367; src/view.cpp:8595 (`closeShownSession`)
- R242 (`/merge`, `/close all`, `"Merging"`, `"Closed all"`): policy/rules/config.json:81-88, :308-309; policy/rules/client/window.star:1351-1366; src/sync/merge.h; src/sync/hub_merge.cpp:209
- R243 (slash commands on all three send keys): policy/rules/client/window.star:245-268 (`_slash_command`), :1317-1319
- R244 (tab row wrap, menu open or not): policy/rules/client/window.star:986-993 (`tab_navigation_wrap` default `True`)
- R245 (the blank slate: `/stop all` and last tab closed): policy/rules/client/window.star:1334-1335; src/sync/hub.cpp:5759 (`Hub::blankSlate`)
- Queued dashed outline snapped to perimeter (64 steps): src/pending_dash.h:25-61 (`pendingDashPattern`)
- One-symbol inline LaTeX math & table-cell local images: src/chat_markdown.cpp:13-28 (`latexSymbols`), :172-175
