# Appendix: sources

Nexus paths are re-anchored to v1.0.35 (tag v1.0.35, commit ac4191e3). Evidence for each section of the body, keyed by section number. Paths are relative to the repository unless they name prax (the toolkit, pinned at 77764d7c in CMakeLists.txt:148; legacy Part 11 toolkit-internal citations remain anchored at c99549fe unless marked prax@77764d7c).

## 00 Principles

## Sources for 00-principles.md

nexus paths cite v1.0.35 (`git show v1.0.35:<path>`, ac4191e3). Prax paths cite the linked Prax tree.

### 0.1 Purpose
- policy/rules/config.json, policy/rules/client.star, policy/rules/client/window.star, policy/rules/client/accounts.star (the shipped policy)

### 0.2.1 Input reacts in the same frame and never waits
- prax lib/studio/app/src/studio_window.cpp:479 (up to 4 rounds a frame), :561-565 (FrameHost::event first)
- prax lib/ui/src/ui.cpp:2360-2362, :2943-2972 (a routed key sets `transitioned`; settle round); lib/ui/include/pr/ui.h:125-131
- src/frame_host.cpp:2827-2946 (`FrameHost::event`: modal Escape, session menu, holds)
- src/view.cpp:5976-6185 (`promptKey`); :6014 (`policy::messagePlan`); :6025 (`sounds.nudge`); :6136 (`sounds.hold`); :6148 (`sounds.send`)
- src/frame_host.cpp:1194-1213 (`FrameHost::cursorShown`, pressed look); :700-712 (sending gives way silently)
- src/frame_host.cpp:101 (`keepComposers`, writer thread)
- src/window_app.cpp:1494-1500; policy/rules/client/window.star:1086 (`draft_commands_only`); docs/policy.md:257-261
- src/frame_host.cpp:2222-2255; src/sync/tab_sessions.cpp:22 (Command-N waits for the server's state)
- @main: `Mirror::awaitNewShown`, `FrameHost::sendAfterCreate` (#996)

### 0.2.2 Nothing the person made is lost
- src/tab_order.h:343-380 (`ComposerKeeper`, `loadKeptDrafts`); src/frame_host.cpp:101
- src/sync/mirror.h:252 (`Mirror::drafts_`); src/sync/mirror.cpp:132-139 (`swapDraft`), :512 (held stays on session switch)
- AGENTS.md:20 (design principle 6, one chance); AGENTS.md:239 (Enter under Disconnected)

### 0.2.3 Quiet by default
- src/sync/hub.cpp:2290 (goal not set), :3601, :3691 (could not sign in), :5026 (server started again)
- src/sync/hub.cpp:2610 (`Responder::settingChanged`, `/model` to the log)
- src/server/supervisor.cpp:643-645 (broken session shows Busy while recovery is owed)
- src/frame_host.cpp:2885-2895 (the next key clears `View::problem`)
- AGENTS.md:148 (`noAttentionDotOnTabs`)

### 0.2.4 Grey means stopped
- src/cursor.cpp:8-9 (`cursorLook`: Idle alone is the grey cell)
- src/view.cpp:812 (`scannerLamp` off = `prompt_style.fill`); :949-966 (Lost outline); src/cursor.h:36 (`kLostOutlinePoints`)
- src/view.cpp:765-773 (cursor colours: working, lost, down breathing); :7630-7631 (session menu light: tab ink, cursor colours)

### 0.2.5 Every modal is one rounded thing, centred on the whole window
- src/view.cpp:8666 (`centreOverWholeWindow`); :1436-1482 (`modalOutline`); :549-554 (`message_card.radius`)
- src/view.h:355-357 (`kPopupKinds`); :1045-1046 (`kModalKinds`); view.h:1084-1085 (`modal`)
- src/view.cpp:10501, :10505-10534 (`dismissModal`, `sounds.cancel`); src/frame_host.cpp:2905-2922
- src/view.cpp:2023-2029 (`typedDialogStyle`, no corner); :7412-7425 (logout confirm, own C++)
- prax lib/studio/kit/src/kit_menu.cpp:850-855, :879-882 (focus to the header close button; Enter closes)
- @main: window.star `_modals`, `_MODAL_DEFAULTS`, `modalCard`, `dialogCard`, `roundPopups` (#996)

### 0.2.6 No square edges
- src/view.cpp:563-567 (`transcript_style.radius`), :607-613 (`prompt_style.radius`), :795, :838, :6344 (`caret_radius`), :2106 (`tab_style.selected_radius`), :1613 (`message_card.selected_radius`), :7451 (`account_menu.radius`), :3605 (`code_radius`), :3618 (quote bar), :1694 (`attachmentCorner`)
- src/view.cpp:7536-7561 (`placeRow`, no corner); :7592-7602, :7683-7696 (menus); :7592-7595 (menu separate from tab)
- src/view.cpp:539, :5315-5319 (panel corners squared on overflow); :3938-3952 (table cells); :1943-1953 (`accountDropdown`)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (`kPrKitRadius` unused); lib/studio/kit/src/kit.cpp:326-334
- prax lib/layout/src/layout_paint.cpp:2478-2484 (highlights square); src/view.cpp:4133-4135, :6686-6689

### 0.2.7 Launch shows nothing until the hotkey
- models/Overlay.tla:55 (`Init`, hidden); src/main.cpp:2284 (fonts load while nothing shows)
- AGENTS.md:114-115, :124-128
- policy/rules/config.json:111-114 (`overlay_hotkey`)

### 0.2.8 No focus steal
- src/main.cpp:1050 (`protectOverlayFocus`); policy/rules/config.json:677 (`ui_flags.protect_overlay_focus`)
- AGENTS.md:117

### 0.2.9 Sounds only on real events
- src/view.cpp:6025, :6136, :6148 (`view.chirp` on the key's path)
- src/frame_host.cpp:2912-2913 (Escape repeats play nothing)
- src/session_menu.h:182-182 (clamp); src/view.cpp:10249-10254 (step cue every step; cancel on Escape)

### 0.2.10 A held key that creates never repeats
- policy/rules/client/window.star:1254-1256 (`repeating_keys`); src/view.cpp:7348
- tests/window/test_input.cpp:1028-1031

### 0.2.11 Never ship half a feature
- policy/rules/client/window.star:767-792 (`_WINDOW_KEYS`), :774 (Command-N)
- src/view.cpp:10263-10279 (session menu opens by click only)
- AGENTS.md:141, :143 (Command-T, Command-W)

### 0.2.12 Everything keyboard navigable, first
- src/style.h:91-100; src/window_app.cpp:27-54 (Command / Alt chords)
- policy/rules/client/window.star:387-397 (`_ui_keys`, mac mode copy/paste); src/edit_keys.h:64-94 (mac mode rewrites, Control dropped, copy selection)
- prax lib/text_edit/src/text_edit_command.cpp:205-224 (Control+letter as Command on macOS)
- prax terminal.cpp:1054-1100, :1537-1560 (terminal clipboard, scrollback, prompt keys)
- policy/rules/client/window.star:1013-1019, window.star:570-570 (Control-Up/Down)
- policy/rules/client/window.star:1147-1151 (model/effort repeat steps); src/view.cpp:10576-10581 (help key while open)
- policy/rules/client/window.star:757 (`output_selection_keys`); AGENTS.md:138, :290
- src/chat_selection.cpp:254-287 (drag select, link click); src/view.cpp:2054-2074 (Details); :3971 (table cell quote); :9386-9391 (iOS Change server); :1813-1826, :1136-1140 (microphones)
- src/view.cpp, src/account_picker.h (no list filter)

### 0.2.13 Escape backs out one context
- src/frame_host.cpp:2905-2913 (`dismissModal`); AGENTS.md:118, :150, :374

### 0.2.14 Short fixed text, nothing around the prompt
- policy/rules/config.json (`ui_text`, `words`, `driver_messages`; `close_session.ask`)
- AGENTS.md:154, :474, :501

### 0.2.15 The form factor decides, never the operating system
- src/device_facts.h:16 (`DeviceFacts`, `systemShowsClock`); src/view.h:514 (`View::idiom`)

### 0.2.16 The server decides; the window is a portal
- AGENTS.md:84-85, :134, :234 (`View::serverCursor`)

### 0.3 The AI vs human colour scheme
- policy/rules/config.json:97, :99-100 (`message_card.email_ink`, `.fill`); window.star:1054 (fallback)
- policy/rules/config.json:294, :348-369 (`command_ink`, `tool_inks`); :312-312 (`message_inks`); :504-509 (`cursor_working_*`, `cursor_idle_*`)
- src/view.cpp:813 (`scanner_ink` falls back to `tab_style.selected_fill`); :937 (held outline); :1453 (modal outline lamp); :962 (Lost stroke)
- src/cursor.h:15 (stale "steady dark blue")
- commit cbae2329 (app icon)

### 0.4 Why Starlark for the UI
- docs/ui-configuration.md:7-34, :45-78; docs/policy.md:4, :14-16, :257-261, :531
- AGENTS.md:30-33, :37, :210

### 0.5.1 Everything is data; code holds only the default
- cmake/ui_defaults.cmake (generated fallbacks); docs/roadmap.sexp:786, :1093 (`look-settings-sweep`)

### 0.5.2 A change is live at once, by asking an AI
- policy/native/src/lib.rs:440-476, :599-628, :635-646 (reader thread, compile, `refresh`)
- src/view.cpp:8300; src/window_app.cpp:1505 (`host.refresh()` in the build)
- docs/ui-configuration.md:37-39 (launch-only settings), :80-84 (`nexus_ui` MCP tool to build)

### 0.5.3 The person's layer sits over the shipped defaults
- policy/native/src/ui_layer.rs:5-6; AGENTS.md:14-15; AGENTS.md:51-58 (#998)

### 0.5.4 What is locked, and what is only a default
- policy/native/src/ui_layer.rs:39-56 (`LOCKED`); AGENTS.md:177, :215; commit 4753809c

### 0.5.5 All UI is declared in Starlark over standard C++ builders
- policy/rules/client/window.star:180 (`_COMMANDS`), :569-678 (help rows)

### Later additions (v1.0.35, ac4191e3)
- 0.2.17, 4.2 (output state per session, R216/R224, #1029): src/view.h:922-933 (`SessionOutput`, `sessionOutputs`, `outputSession`); src/view.cpp:2354-2399 (`Builder::followSession`), :5330 (called per frame)
- 0.2.17, 5.5 (held and sending bubbles per session, #1029): src/sync/mirror.cpp:141-173 (`swapHeld`, `heldOf`, `restoreHeld`); src/sync/mirror.h:188, :231, :253; src/view.h:588-603 (`OutgoingBubble::session`, `showsOutgoing`); src/view.cpp:5333, :5624; src/frame_host.cpp:616, :633, :1052 (a send that did not go back into its session's held bubble)

## 01 Customizing

## 01 Sources (v1.0.35, ac4191e3)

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
- docs/roadmap.sexp:1092 (layer in git: to build)

### 1.2 Which path
- AGENTS.md:44-49 (owner's requests are vanilla changes, by pull request)
- docs/policy.md "Customizing nexus in your fork"
- src/window_app.cpp:71-175 (window commands)
- docs/ui-configuration.md:20-31, :53-70 (whose words count; `nexus_ui` MCP tool)

### 1.3 The tools
- docs/ui-configuration.md:53-53, :84-84; docs/roadmap.sexp:1091-1092 (t-nexus-ui-tool, :todo)
- docs/ui-configuration.md:53-84; docs/policy.md:20-30 (`nexus-policy` tool); src/server/drivers.cpp (`nexus_ui` replaces deleted `src/ui_tool.cpp`, PR #1034)
- policy/native/src/main.rs:10-142 (`nexus-policy` set/unset/undo/show/history/check); docs/ui-configuration.md:53-70 (`nexus_ui`)
- policy/native/src/ui_layer.rs:57-71 (key form, 8 parts), :133-152 (unset), :181-193, :216-265 (plan), :250-259 (history entry), :269-297 (show)
- policy/native/src/lib.rs:818-861 (set/unset/undo flow)
- src/ui_layer.cpp:23-31 (validator check); src/window_app.cpp:1671-1698 (windowPolicyProblem, three cases :1676-1680)
- policy/native/Cargo.toml:18 (sorted JSON keys)
- policy/native/src/main.rs:10-67, :69-150 (nexus-policy verbs and checks); policy/native/src/lib.rs:21, :291-359
- docs/policy.md:20-21 (nexus-policy built beside the window)
- docs/policy.md:390-394; src/policy/host.cpp wallFloor (walled AI cannot write ~/.nexus)

### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-34 (CLIENT_KEYS), :393-414 (unit test keeps it whole), :63-69 (server key refusal)
- policy/native/src/ui_layer.rs:25,29, :33 (modals, session_menu_passes, ui_scroll)
- policy/rules/client/window.star:816 (window_keys default), :767-792 (_WINDOW_KEYS)
- docs/policy.md:31-36 (server policy)

### 1.5 What is refused
- policy/native/src/ui_layer.rs:59-62, :63-69, :203-209, :230, :237
- src/ui_layer.cpp:27-29; policy/native/src/lib.rs:844-846 (wrapper)
- src/window_app.cpp:27-54 (chords), :71-175 (commands), :449-463 (transcript_style), :719-792 (sounds), :820-857, :857-873 (ui_palette), :1004-1024 (cross-checks), :1031-1051, :1060-1083 (prompt_style), :1165-1198, :1181 (caret_motion), :986 (generic reason)
- cmake/ui_defaults.cmake; nexus_ui_defaults.inc (generated key list)
- policy/rules/client/window.star:805-820 (unknown window_keys action dropped)
- policy/native/src/lib.rs:536-539 (layer merged with no check)

### 1.6 Going live, and refusals
- policy/native/src/lib.rs:599-628 (reader, 250 ms at :601), :440-476 (no recompile), :635-646 (refresh); src/window_app.cpp:1505; src/view.cpp:8300
- src/main.cpp:2308-2328; docs/ui-configuration.md:39-42 (read at launch)
- src/window_app.cpp:1578-1598 (refusal log line), :1619-1658 (packaged fallback); src/window_app.h:382-385
- policy/native/src/lib.rs:593, :620-624 (compile log lines); src/main.cpp:1892-1896 (bundle differs)
- src/platform.h:27-31 (Windows log)
- src/window_app.cpp:1578-1595 (silent refusal: log only, no on-screen notice, PR #1041); policy/native/src/main.rs:116-142 (verdict wait)

### 1.7 Undo and history
- policy/native/src/ui_layer.rs:181-193, :236-245
- docs/policy.md:44-45, :53-54 (bundle rollback)

### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:36-54 (LOCKED), :74-88, :226-228, :356-359
- AGENTS.md:105-107, :177-212, :227

### 1.9 Worked examples
- policy/rules/config.json:130 (prompt_style.fill); policy/rules/client/window.star:26-42, :1062; src/window_app.cpp:1062
- src/view.cpp:812, :963, :1792, :7296-7308 (prompt fill reuse)
- policy/rules/client/window.star:566, :767-812, :816, :1225; src/window_app.cpp:31, :138-141 (replace_draft)
- src/view.cpp:7882-7888 (sounds.tab); policy/rules/config.json:137, :263-268; window.star:92, :1042, :1269-1270
- src/ui_audio.cpp:34; src/ui_audio_cue.h:5; src/window_app.cpp:626 (gain range)

### 1.10 Fixed values
- see 01-fixed.tsv

### Later additions (v1.0.35, ac4191e3)
#### 1.1 The layers
- src/server/server.cpp:819-833 (nexus_ui place: $HOME/.nexus/client and the host name)
- docs/ui-configuration.md:84-86 (relay to another machine: still to build)
#### 1.2 Which path
- policy/native/src/ui_layer.rs:18-34 (CLIENT_KEYS: server keys not here), :63-69 (refusal text)
- AGENTS.md:42-49 (vanilla changes by pull request; nexus-policy apply previews)
#### 1.3 The tools
- drivers/rpc/nexus_rpc/tools.json:1119-1310 (nexus_ui description and schema: action enum, key 256, value 16384, who 256)
- drivers/claude/src/house.ts:18-24 (limits), :391-407 (uiFields: unknown field, unknown action), :511-516 (receipt or error as the tool answer), :533-553 (offered when the server names "ui")
- drivers/claude/src/driver.ts:1007-1020 (no ui offered; not live)
- drivers/rpc/nexus_rpc/house_tool.py:328-344 (same shape checks); drivers/rpc/nexus_rpc/driver.py:1532 (features "ui")
- src/server/drivers.cpp:2441-2491 (house line action "ui"; the server names the AI)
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
- src/window_app.cpp:1571-1599 (verdict, refusal, stderr log line; on-screen refusal removed by #1041 and `ui_text.policy_refused` removed by #1064)
- policy/native/src/main.rs:117-140 (nexus-policy apply verdict texts)
#### 1.7 Undo and history
- policy/native/src/ui_layer.rs:180-193 (in_effect stack), :236-245 (undo; locked check :240-242)
#### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:39-54 (LOCKED, 14 keys and rule texts), :74-88 (locked and parent refusal texts), :226-228, :240-242
- AGENTS.md:105 (owner's decisions heading), :177 ("Prompts and sending (LOCKED ...)")
#### 1.9 Worked examples
- policy/rules/config.json: prompt_style.fill "#272728"; sounds.tab "select"; sounds.select {from_hz 710, to_hz 510, duration_ms 42, gain 0.07}
- policy/rules/client/window.star:767-791 (_WINDOW_KEYS, 20 entries), :806-812 (window_keys actions), :1184-1185 (archived_sessions)
- src/window_app.cpp:748-757 (a cue named by string; an object replaces it), :373-380 (missing fields keep defaults); src/ui_audio_cue.h:25-26 (Chirp defaults 440 Hz, 50 ms, gain 0)
- src/view.cpp:7888 (tab switch plays sounds.tab)
- src/window_app.cpp:1181, :1150 (caret_motion reason; the generic reason)
#### 1.10 Fixed values
- drivers/claude/src/house.ts:22-24 (field limits)
- src/server/server.cpp:822-824 (place)

## 02 Words

## Sources for 02-words.md (v1.0.35, ac4191e3)

### 2.1 How words reach the window
- policy/rules/client/window.star:1046 (ui_text passed through); src/window_app.cpp:876 (window reads it)
- src/ui_settings.h:30 (struct UiText, compiled fallback); cmake/ui_defaults.cmake (generated from config.json)
- src/ui_settings.h:70 (uiFormat, one pass); window.star:1058 and src/window_app.cpp:1173 (account_auto_label)
- src/frame_host.cpp:2885-2895 (problem line cleared by the next key)

### 2.2 Sign-in
- src/view.cpp:7735 (sign_in_title); :1656, :1666 (sign_in_action, sign_in_hint)
- src/frame_host.cpp:437-466 (why a page did not open, in order); :875-876 (code ask card)
- src/frame_host.cpp:260, :264-268, :296, :309, :488-491, :520, :573, :694-694, :1243-1278, :1426-1477, :1605
- src/signin_gate.cpp:43, :97, :112, :187, :195, :206, :234
- origin/main src/frame_host.cpp:1580 (Retry /account)

### 2.3 Lock
- src/client_lock.cpp:60 (title), :69-73 (detail), :78-85 (line by reason)
- src/lock_mac.mm:49, :58, :67; src/lock_win.cpp:56, :64, :73, :85, :94; src/lock_linux.cpp:14, :18; src/lock_ios.mm:38-40, :51, :60

### 2.4 Accounts
- src/view.cpp:7665-7715, :7735, :7761-7771 (dialog rows, title, lines); :9950-9963 (problem lines); :8479, :8484 (/select)
- accounts.star:37 (signed-out card's first row); src/account_menu.h:34, :67, :105; src/account_picker.h:49
- src/frame_host.cpp:1880-1894 (caption); src/view.cpp:2118 (caption only with centered_account_menu false)
- src/view.cpp:7412-7426 (logout dialog); :6061, :6068, :9972 (connect_sign_out, enable_sign_out)
- src/frame_host.cpp:1637-1654, :2013-2038
- policy/rules/client/window.star:296-325 (`_modals`: logout, archive_session); policy/rules/config.json:560-570
- window.star:1009-1031 (limit panel)

### 2.5 Model and effort
- src/view.cpp:10004-10009 (touch menu rows); window.star:1136-1140 (picker words)

### 2.6 Sessions
- src/sync/tab_sessions.cpp:18-24, :37-48, :55; src/sync/hub.h:239; src/frame_host.cpp:2262
- window.star:1279-1285 (/close), :244-246 (_CLOSE_SESSION copy)
- policy/rules/config.json:562-563 (`session_new_prompt`, `session_unnamed`); src/frame_host.cpp:1140-1143, :1680-1705; src/view.cpp:8303
- policy/rules/client/window.star:73 (/name row); policy/rules/server/conversation.star:94 (/name)

### 2.7 Prompt and sending
- src/view.cpp:6016, :6089, :6132, :9605, :9620, :9647; src/view.h:1212
- src/frame_host.cpp:639-645, :1053, :1939, :1988, :2079; src/sync/client.cpp:76

### 2.8 Attachments
- src/view.cpp:1797, :1803; src/main.cpp:529, :535, :598-703, :710
- src/frame_host.cpp:2050, :2109, :2155, :2163, :2174, :2512, :2519, :2523, :2559, :3120-3121

### 2.9 Transcript notices and answers
- src/view.cpp:2068-2073 (Details), :4027 (bus_label), :5557-5568 (credits bubble); src/window_app.h:310-311 (compaction defaults), :272 (tool preview map empty)
- src/model.h:27 ("Switched to "); src/sync/mirror.cpp:28, :562
- policy/rules/server/conversation.star:335-337 (driver_messages)
- src/view.cpp:3084-3123, :4808; src/reply_images.h:56; src/reply_images.cpp:46-60; src/frame_host.cpp:3224; src/chat_markdown.cpp:165
- src/view.cpp:73-109, :4669, :4689 (usage card)
- src/view.cpp:7072-7077 (prompt refocused each frame); prax lib/studio/kit/src/kit_button.cpp:225

### 2.10 Server lines
- src/sync/hub.cpp:505, :1209, :1648, :1746, :2290, :1809, :1841, :2834, :3601, :3691, :5026
- src/server/drivers.cpp:491, :1227, :1284; src/server/server.cpp:2714; src/server/supervisor.cpp:899, :905, :913, :1291
- AGENTS.md:287 (R095 rule text and its kept list)

### 2.11 Find bar
- src/view.cpp:4186-4199

### 2.12 Secrets and vault
- src/frame_host.cpp:819-865 (vault lines by state); src/view.cpp:5991, :5995, :7202, :7228, :7236-7239, :7265, :10467-10468

### 2.13 Server and connection
- src/view.cpp:6257, :8766, :8084-8110, :9389; src/frame_host.cpp:202-206, :796
- src/sync/client.cpp:20-26; src/sync/formats.cpp:29, :37
- src/main_ios.cpp:188; src/main_android.cpp:509; src/server_choice.cpp:35-90

### 2.14 Service tabs
- src/view.cpp:8567, :9352; window.star:996; src/frame_host.cpp:1986-2000

### 2.15 Dashboard
- window.star:880; src/view.cpp:2514-2521; src/board.cpp:537, :1024-1029

### 2.16 Terminals
- src/view.cpp:2482-2485; src/remote_terminals.cpp:126-127, :227, :248, :285, :294; src/sync/terminal_state.h:76; src/terminals.cpp:242; src/terminal_launch.cpp:156-189

### 2.17 Phone and voice
- window.star:911-913; src/view.cpp:1048, :1128, :1135
- src/voice/voice_turn.cpp:97-164; src/voice/voice_host.cpp:13, :66; src/voice/speech_apple.mm:73-349; cmake/ios_info.plist.in:92-98

### 2.18 Notifications
- src/frame_host.cpp:2392-2404; src/desktop_notify.cpp:405, :411; src/platform_win.cpp:282, :300; src/platform_mac.mm:609; src/platform_ios.mm:144

### 2.19 Launch errors and window names
- src/main.cpp:1120-1123, :2040, :2307; src/platform_win.cpp:129-131; src/platform_linux.cpp:52; src/platform_mac.mm:257; src/platform_ios.mm:22; src/main_ios.cpp:760; src/main_android.cpp:850; src/hotkey_portal.cpp:26

### 2.20 Window commands and problem lines
- src/view.cpp:6081, :6118, :10450; src/ui_sounds.cpp:32
- policy/rules/client/window.star:104-150 (`_REMOVED_COMMANDS`, `_command_rows`), :1104-1145

### 2.21 Help sheet
- window.star:65-97 (_COMMAND_HELP), :104, :115, :402, :411-428, :473-479, :540-661, :674, :726-747
- policy/rules/client/window.star:65-103 (`_COMMAND_HELP` incl. `/account`, `session_step`, `session_archive`, `prompt_history`)

### 2.22 Clock and tab names
- config.json clock; window.star:10-11, :19, :880; src/ui_settings.h:62 (UiClockNames)

### Later additions (v1.0.35, ac4191e3)
- 2.6 archive question words "Archive {session}?": policy/rules/client/window.star:311; the name filled from the session menu's label, else session_unnamed: src/view.cpp:8624-8630; ui_text.session_unnamed policy/rules/config.json:563.
- 2.6 Load words (v1.0.35 `#1045`/`#1052`): title `ui_text.load_title` (`"Load Session"`) policy/rules/config.json:564; window.star:1113-1125; empty `ui_text.load_empty` (`"No archived sessions"`); "This window has no server to ask for archived sessions." src/frame_host.cpp:1739; "The primary conversation is one session: it has no archived sessions." src/view.cpp:910.
- 2.7 refused settings (v1.0.35 `#1041`/`#1064`): logged to stderr only, no on-screen caption (src/window_app.cpp:1578-1595).
- 2.9 /agents words and table: policy/rules/server/conversation.star:109-115 (_AGENTS_WORDS), :116 (_EFFORT_ORDER), :118-128 (_short_model), :136-186 (_agents_table), :192-193 (answer as one notice); chip colour policy/rules/config.json:501-503 (cursor_busy_bright_*), table_highlight_ink in ui_colors.
- 2.20 /load problem line: policy/rules/client/window.star:149.
- 2.21 help rows: /load "Load session" window.star:77; /agents "Show agents" window.star:89; groups window.star:426, :428; key row session_load "Load session" window.star:604.

## 03 Chrome

## 03 Sources (v1.0.35, ac4191e3)

### 3.1 How a value reaches the window
- window.star:1042-1069 (describe copies groups); window.star:5-24 (`_clock`); window.star:879-880, :1088-1089 (`_titles`, `tab_titles`)
- src/window_app.cpp:884-966 (unknown keys refused), :939 (`hide_on_blur` allowed), :978 (0 to 4096), :1007-1028 (narrower ranges)
- cmake/ui_defaults.cmake; src/ui_settings.h:15-56 (generated fallbacks)
- src/window_app.h:85-92 (`TabStyle`); src/style.h:85 (`kOverlayOpacity`); `UiClockNames`
- src/main.cpp:2305-2329 (read once at launch)

### 3.2 The whole window, per platform
- src/view.cpp:2177, :2185-2187 (header height); :334-339 (panel top margin, flush top); :2030-2032 (`boardExtent`)
- window.star:826-830 (`_BUILTINS` group order)
- src/view.cpp:2261-2263, :2288 (no tabs: filler and divider); :2226-2227 (flex); :2244-2254 (notch lane scroll)
- src/accounts/registry.cpp:354-362 (`accounts::isName`); src/window_app.cpp:1107-1113 (512-byte title)
- src/view.cpp:2323-2328 (untitled terminal); :1192-1230 (phone title cut)
- src/view.cpp:1040-1230 (phone list and back bar); :1063, :1080, :1187 (Ghost Lg rows, chevron); window.star:902 (focus_prompt false)
- prax lib/ui/src/ui.cpp:1255-1267 (Tab traversal, Enter/Space activate); prax lib/studio/kit/src/kit_choice.cpp:88-103, :121-131 (overflow)

### 3.3 The overlay window
- src/main.cpp:2306-2315 (title, role, transparent, hidden, HDR intent); :301-303 (backdrop); :2328-2329 (accessory); :1770-1779 (`--print-window-config`)
- src/view.cpp:525 (canvas alpha); :9427 (`bg0`); :529-530 (`opaque_history_backdrop`); :545-546 (strip fill)
- src/main.cpp:1088-1097, :412 (`coverScreen`); :398-402 (Wayland); :412-414 (work-area fallback)
- src/platform_mac.mm:498-516 (macOS frame); src/platform.h:67-84 (`prepareOverlayPanel`); src/platform_win.cpp:191; src/platform_linux.cpp:64
- src/main.cpp:420-423, :1349-1366 (show in one step)
- AGENTS.md:110 (R002); policy/rules/config.json `overlay_opacity` (R001)

### 3.4 The normal window (`--windowed`)
- src/main.cpp:1627 (`--windowed`); :2309-2313 (role, opaque, centred); :1939 (`view.hide` overlay only); :2328 (accessory overlay only); :2293 (screenshot literal)
- src/window_app.cpp:1023 (window_width/height at least 100)
- src/main.cpp:2306-2324 (no `minExtent`); prax lib/studio/app/include/pr/studio_window.h:126-128; prax app_appkit_window.mm:93-96; app_win32_window.cpp:1071-1080; app_x11_window.cpp:79-82; app_wayland_window.cpp:54-57
- src/view.cpp:5561-5563 (at least one lamp)

### 3.5 The phone and tablet window
- src/main_ios.cpp:761-763, src/main_android.cpp:851-853 (extent, role, backdrop); src/platform.h:46-50 (scene fills)
- src/main_ios.cpp:428 (safe area); :670 (UIKit idiom); src/idiom.h:1-5, :17, :19-22; src/main_android.cpp:646
- src/device_facts.h:26-31 (`systemShowsClock`); window.star:896-901 (`_phone`)
- src/view.cpp:10640-10648 (tablet edge on prompt); :2122-2123 (first tab margin); src/window_app.cpp:1024 (at most 200); AGENTS.md:319 (R016)
- src/main_ios.cpp:433-435, src/main_android.cpp:648 (`fullWidthMessages`); src/view.cpp:9520-9526 (R073)
- src/main_ios.cpp:390 (new terminal button iOS only)

### 3.6 Canvas, theme and palette
- src/view.cpp:9416-9507 (`windowTheme`); :9421 (Dark); src/terminals.cpp:223 (terminal Dark)
- src/view.cpp:9427-9442 (slot wiring); :9444-9478 (`ui_palette` applied); src/window_app.cpp:856-874 (allowed slots)
- prax lib/studio/kit/src/kit_theme.cpp:25-55 (unset slots; body 11.10)
- src/view.cpp:534-537 (output border); :575-595 (credits and switch bubbles)

### 3.7 The tab strip
- src/view.cpp:2162-2307 (`strips`); :2171 (`show_tabs`); window.star:1059-1060 (fallbacks)
- src/window_app.cpp:817-833 (tab_style ranges); :821 (divider read); :830-832 (tab_height, gap, leading); src/window_app.h:86-89; policy/rules/config.json:274-287 (shipped `tab_style`)
- src/view.cpp:468-471, :545-546 (strip row); :2215-2229 (groups); :2225 (group caption); :2077-2159 (`strip`)
- src/view.cpp:2139-2146 (tab roles, inks); :2119 (tab height); :2002-2018, :2127-2136 (reserve width); :2122-2123 (margins)
- src/view.cpp:2230-2235 (the "+"); :462-466, :542-543, :2288-2305 (divider and top rule); :7874 (terminal room)
- prax lib/studio/kit/src/kit_choice.cpp:105-120 (tab padding, border); kit.cpp:62-65 (hover/press square); kit.cpp:326-334, ui.cpp:1214-1218 (focus ring)

#### 3.7.2 Tab states
- src/view.cpp:2095-2113 (pill); :1303-1324, :2100-2106 (breath); :8432, src/frame_host.cpp:2884-2885 (key selection); src/view.cpp:2309-2323 (`keepFocusOnTheActiveTab`); :2079-2089, :7858-7865 (drag); :2035-2036, :2153-2158 (press)
- src/view.cpp:7882-7891 (`sounds.tab`); :7877-7880 (dashboard home)

#### 3.7.3 Keys of the tab strip
- src/view.cpp:2046-2050 (dashboard number home); src/style.h:97-100 (Command is Alt on a PC); src/view.cpp:10263-10287 (session menu by click)

#### 3.7.4 Notch lanes
- src/platform_mac.mm:420-443 (`displayNotch`); src/main.cpp:984; src/view.cpp:8136-8142 (`ui.notch`); :2177-2213, :2255-2260 (lanes); :2188-2192 (below the notch); :2244-2254 (scroll into view)

#### 3.7.5 Tab labels
- src/view.cpp:8155-8164 (kind, label sent); window.star:879-880 (`_titles`), :1088-1089; src/view.cpp:2125-2126; :2323-2328; src/model.h:104-113
- src/view.cpp:175-176, :2058-2065; src/frame_host.cpp:1545-1565 (session title / tab label)
- AGENTS.md:366 (R142)

### 3.8 The clock
- src/main.cpp:1066 (tick); :1168-1171, :979; src/window_clock.h:11-24
- src/view.cpp:8143-8153 (`ui.clock`); window.star:5-24 (`_clock`); src/window_app.cpp:1031-1058 (names and `clock_text` limits)
- src/view.cpp:2261-2285 (look); :2264 (Meta); AGENTS.md:317 (R014)

### 3.9 Corners
- src/view.cpp:2106 (pill radius); :538-539 (panel radius, square when flush); :468-471, :545-546 (strip row); :462-466, :2287-2305 (divider)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (unused radius); kit.cpp:50-65 (square looks); src/platform_mac.mm:515

### 3.10 Text scale
- src/ui_settings.h:17-20; src/main.cpp:1919; src/main_ios.cpp:602; src/tab_order.h:155; src/window_app.cpp:1012-1028; src/view.cpp:9593

### 3.11 Faces and text roles
- src/main.cpp:2283 (default family); src/view.cpp:9422-9423, :9592 (ui_fonts)
- src/view.cpp:9480-9506 (roles); :172-174 (reused slots); :3679-3680, :3979-3980 (code strong); :6734, :6980 (bold_weight); :9502 (Strong weight); :898-901 (tones)
- prax kit_theme.cpp:91-119, :201-202; font_coretext.cpp:81-84, :107-117; font_directwrite.cpp:129-132; font_fontconfig.cpp:33-36; font_android.cpp:92-95
- Role per element: src/view.cpp:2139, :2225, :2264, :1954, :1586, :1599, :1654, :1798, :1801, :1068, :1110, :1168, :2486, :2527, :6258, :4763, :5089, :5126, :5211, :5563, :4195, :6931, :7263, :7411, :7643, :7784, :8763, :9384; src/chat_markdown.cpp:48

### 3.12 Type metrics and other ui_style keys
- config.json ui_style; src/window_app.cpp:1011 (at least 1); src/view.cpp:6256-6270 (connecting line); :1040-1230 (phone geometry uses `kLinePitch`)
- src/view.cpp:337, :451 (footer_padding); :389-392 (action_width); :534-537 (output border); :9540, src/window_app.cpp:1007 (dashboard retry)
- src/style.h:18-45 (built-in constants); src/terminals.cpp:426, src/remote_terminals.cpp:57 (terminal base cell); src/style.h:90-109 (Command key)

### 3.13 Glyphs and icons
- src/chat_markdown.cpp:45, :77, :93-101, :146, :151-166; src/view.cpp:4742-4748 (bar stand-in); :4834, :5010 (quote marks)
- src/account_menu.h:178-198 (`ellipsize`); src/view.cpp:5258 (tool cut); :6826-6861 (goal cut); :1228 (phone title); :1117-1124 (voice tail); :4189 (find "+"); :2232 (new terminal); :7239 (secret mask)
- Icons: src/view.cpp:1129, :1137, :1186, :1760, :1818, :1955, :1984, :5200, :7791; prax kit_icon.cpp:31-53, kit_button.cpp:19, :236

## 04 Transcript

## Part 04 sources (v1.0.35, ac4191e3)

### 4.1 Entries, items and values
- Entry kinds, items: src/view.cpp:2551-2672 (itemsOf)
- `_transcript_style`: policy/rules/client/window.star:44-58
- readTranscriptStyle: src/window_app.cpp:442; refusal of a malformed object :711-714; `person_ink` fallback :709-710
- TranscriptStyle defaults: src/window_app.h:198-318
- quote hooks: policy/rules/client/window.star:925-928; src/view.cpp:3475-3501; width range :3497-3498
- Server lines written today: src/sync/hub.cpp:2290, :3601, :3691, :5026 (removed on main by PR #1005 c5f51233, a61c0a16)
- R095 AGENTS.md:287; S9 settlements

### 4.2 The column
- Panel: src/view.cpp:331-345, 525-541; flush top :338-340, :539, :5309-5320
- Padding: src/view.cpp:365-369, 276-283; panel off :347-356
- Entry gap, flex end: src/view.cpp:644-650; alignment :670-678; person right margin :375-379
- Order: src/view.cpp:5304-5914; bar out of flow :5800-5823
- Following: src/view.cpp:5336-5340, 2274-2287; virtualisation :5347-5356; pieces src/view.h:244
- Tones: src/view.cpp:898-901; selection opacity :4645; highlights prax lib/layout/src/layout_paint.cpp:2478-2484

### 4.3 Bubble kinds
- Bubble and caption geometry: src/view.cpp:431-447, 563-576

### 4.3.1 The AI's reply
- No decoration, width: src/view.cpp:358-364
- Measure: src/view.cpp:3141-3163; character estimate src/window_app.h:320-324
- seatReply: src/view.cpp:4460-4486
- Orphans: src/reply_orphan.h:82-123 (share :118, spare :122); src/view.cpp:4315, 4757-4779
- Arriving: src/view.cpp:5496-5514; link hold src/chat_markdown.cpp:422-436 (bound :424)
- Joined: src/view.cpp:2595-2607, 5345-5348, 5014-5021; hide-mode continuation :383-387, 2497-2500, 5356-5368
- Empty block: src/view.cpp:4736-4739; long word :5348-5350
- R040 AGENTS.md:271; R073 AGENTS.md:516; edge rule commit 55d9f86a

### 4.3.2 The person's message
- src/view.cpp:431-439, 5040-5043, 3279-3289; message_inks :4601-4607; sent outline :568-573; pictures :5175-5184
- message_inks stray key: policy/rules/config.json:312-312 (emptied on main by PR #1005 7bb1eccb)

### 4.3.3 Notice
- src/view.cpp:440-447, 563-576, 4463-4465
- Details: src/view.cpp:2054-2076 (button :2055, :2067-2074, open state :2064)
- Focus returns to the prompt: src/view.cpp:7072-7077; prax lib/studio/kit/src/kit_button.cpp:225
- Email notice: src/view.cpp:5040-5050

### 4.3.4 Problem line
- src/view.cpp:5536-5539, 5937-5944; ends src/frame_host.cpp:2886-2895
- archive line: PR #944 (`policy_refused` on-screen line removed in #1041/#1064)

### 4.3.5 Sign-in caption
- src/view.cpp:5540-5546; ends src/frame_host.cpp:2893; progress captions removed by PR #1005 (7bb1eccb)

### 4.3.6 Cut line
- src/view.cpp:5549-5552, :9604-9640 (separator :9610, cutLine :9619); limit src/view.h:1212; scroll src/view.cpp:5331-5344

### 4.3.7 Account-switch bubble
- src/view.cpp:586-595, :4989-4992; switchLine src/model.h:53-58; always shown src/view.cpp:4019; run src/view.cpp:2639-2657

### 4.3.8 Compaction bubble
- src/view.cpp:596-605, :4980-4988, :5379-5387; validation src/window_app.cpp:563-587; run src/view.cpp:2649-2657
- hideModeKeeps src/view.h:297-299; defaults src/window_app.h:306-314

### 4.3.9 Out-of-credits bubble
- src/view.cpp:5553-5568, 577-587; src/credits_bubble.h:1-26, 45-52

### 4.3.10 Message from another AI
- src/view.cpp:431-439, 4941-4958 (label role :5089), 4798-4801

### 4.3.11 Tool lines and the work group
- Group: src/view.cpp:2616-2623; geometry :478-489, 563-576, 703-708
- work_lines clamp :5091-5094; cut :5074-5085, 5112-5121 (slack :5078, no ellipsis :5119)
- Labels :5096-5108, 156-167; colour :5124-5127; links :5133-5162; chevron :487-489, 5058-5071
- Double-click quotes the group :5052-5055

### 4.3.12 Goal overlay
- src/view.cpp:6747-6855 (place :6766-6772, fill :6790-6806, outline :6788-6802, radius :6803, text :6813-6827, cut :6830-6855, ellipsis :6851)

### 4.4 Markdown
- Parse: src/chat_markdown.cpp:175-185, 122-124; one label src/view.cpp:4659-4662, 4575-4580
- Block gaps: src/view.cpp:715-719, 4641-4654; src/chat_markdown.cpp:337-357
- Headings :48-49; emphasis src/view.cpp:4951-4955; thematic break src/chat_markdown.cpp:77
- Inline code: src/view.cpp:3576-3609, 4799
- Code blocks: src/view.cpp:4964-5025; hanging indent :897
- Quotes: src/view.cpp:3511-3520, 3503-3561, 4695-4704, 4803-4808, 4868
- Lists: src/chat_markdown.cpp:91-103; src/view.cpp:4852-4866, 4893-4895
- Tables: src/view.cpp:3677-3708, 3741-3865 (rules :3883-3885, 3835-3845; header :3950, 3858-3860; cell quote :3969-3972); mobile :4721-4735; alignment src/chat_markdown.cpp:114-118
- Links: src/chat_markdown.cpp:140-149, 234-239; open src/chat_selection.cpp:259, 282-288
- Reply images: src/chat_markdown.cpp:150-166; src/view.cpp:3075-3106, 3014-3027, 1624-1628, 3290-3300, 4665-4672; src/reply_images.h:56
- Sent pictures: src/view.cpp:3437-3474, 1622, 9750-9754; src/view.h:633

### 4.5 Data cards
- Recognition: src/view.cpp:64-74, 4451-4462, 4529-4574; usage box :4736-4739
- Cost report: src/view.cpp:76-120 (words :78, :87, :102-104, :109, :113)
- Grid: src/view.cpp:4664-4698 (footers :4669-4670, title :4689)
- /info: src/chat_markdown.cpp:359-388; src/view.cpp:4488-4579
- /agents: policy/rules/server/conversation.star:136-193 (relayed prompt to server)
- /name: R143, R144; policy/rules/server/conversation.star:94

### 4.6 Visibility and hide mode
- Always out: src/view.cpp:4019-4021; src/window_app.h:237-242; limits src/window_app.cpp:478-486
- Hide mode: src/view.cpp:2415-2445; file src/tab_order.cpp:616-663 (header :193, default :645)
- Kinds: src/window_app.h:249-262; src/view.h:297-299
- Peer talk: src/view.cpp:2581-2594, 5360-5364; src/peer_talk.h:1-29; question src/sync/attention.h:50-52

### 4.7 Find: what matches
- Opens on AI tabs: src/view.cpp:4219-4230
- Units: src/view.cpp:4035-4063 (peer ignored :4035-4038, tool raw :4048-4051)
- Matching: src/transcript_find.cpp:9, 25-46, 139-167; limits src/transcript_find.h:40-41
- Frames: src/view.cpp:4202-4215; src/view.h:289
- Showing: src/view.cpp:4108-4148, 5296-5324 (fraction :5461)
- Rule: AGENTS.md:165; docs/policy.md:773

### 4.8 Whole-window lone lines
- src/view.cpp:8728-8751, 981-984, 2371-2416, 5183-5189; second line :8738
- Quiet-link status: src/sync/client.h:28-33; removed by PR #1005 (7bb1eccb)

### 4.9 Platforms
- src/view.cpp:9519-9528; src/main_ios.cpp:435; src/main_android.cpp:648; src/chat_selection.h:75

### 4.10 Keys
- policy/rules/client/window.star:233, 798-799, 1014-1020, 1051-1055; policy/rules/config.json:27-30
- Selection steps AI blocks only: src/view.cpp:8343, 7835-7837
- Double-click quote: src/chat_selection.cpp:260-282
- Top/bottom keys: policy/rules/client/window.star:1187-1192 (`Command+Option+ArrowUp/Down`, `Control+ArrowUp/Down`, `PageUp`/`PageDown`)

### 4.11 Values
- policy/rules/config.json:31, 230-352 (transcript_style), 353-  (ui_style)
- C++ defaults: src/window_app.h:198-318 (reply_width :280, markdown :315, conversation_panel :316, link/read_path/code ink :204, sent_outline_ink :234, goal_fill :228)
- reply_measure: policy/rules/client/window.star:56
- Retired keys: src/window_app.cpp:465-472, 537-539

### Later additions (v1.0.35, ac4191e3)
- 4.3.2, 5.4 person headings (R226, #1032): src/chat_markdown.cpp:190 (`chatAsPrompt`); src/window_app.cpp:507-513 (parse, refusal of a bad value), :1339; src/window_app.h:275; src/view.cpp:4713; policy/rules/config.json:333 (`person_headings` "as_prompt"); docs/policy.md:814
- 4.3.3 Details open state per session: src/view.h:929 (`details` in `SessionOutput`); src/view.cpp:2354-2399
- 4.3.9 Grok out of credits (R225, #1037): drivers/rpc/nexus_rpc/driver.py:799 (`ask_reset`), :817-834 (`grok_refused`), :1174; drivers/rpc/nexus_rpc/backends.py:426-447 (`grok_quota`: `creditUsagePercent`, `on_demand_enabled`)
- 4.4.6 table corners and highlighted cell (R223, #1033): src/view.cpp:3954-3960 (corner cells), :3985-4001 (chip); src/chat_markdown.h:20-32 (`ChatCell::highlight`); policy/rules/config.json:466-468 (`table_corner_radius` 8, `table_highlight_radius` 6, `table_highlight_padding` 6), :541 (`table_highlight_ink`), :501-503 (`cursor_busy_bright_*`); docs/ui-configuration.md:307-308, :378
- 4.5.4 /agents (R223, #1033): policy/rules/server/conversation.star:109-193 (`_AGENTS_WORDS`, `_EFFORT_ORDER`, `_short_model`, `_agents_table`, the command); drivers/rpc/nexus_rpc/backends.py:557, :589 (Codex model and effort), :797-818 (Grok `subagent_spawned`); drivers/claude/src/driver.ts (Agent call `model`); AGENTS.md:233 (per-harness table); docs/driver-protocol.md (`child-agents` `models`, `efforts`)

## 05 Prompt entry

### 5.1 What it feels like
- Cue on the press, sending shown at once: src/frame_host.cpp:2119-2137; pressed look src/frame_host.cpp:1194-1213
- Enter follows the end: src/view.cpp:5978, :5338-5346
- Large paste off the frame thread: src/frame_host.cpp:3116-3122
- Once per press: src/view.cpp:1258-1264
- A cut send or failed upload returns to the held bubble: src/frame_host.cpp:607-618, :626-635
- Held bubble motion: src/view.cpp:5659-5676

### 5.2 Layout and balance
- Footer padding (`Part::Footer`): src/view.cpp:449-452
- Panel and prompt widths: src/view.cpp:334-342, :453-461; tray :1745
- Panel padding (`Part::Conversation`): src/view.cpp:365-368; `leftEdgeInset` :274-276; `caretInset` :278-281
- Person entry right inset (`Part::Entry`): src/view.cpp:374-379
- Caret drawn moved down by caret_offset_y: src/view.cpp:6333-6334
- Pinned state row: src/view.cpp:5769-5823 (above :5769, :5797; below :5770, :5817)
- Person bubble width budget uses the room below: src/view.cpp:3188
- Bubble order at the foot: src/view.cpp:5914-5914; column gap `Part::Column` :644-650
- Transcript flex-grow: src/view.cpp:633-639
- Desktop widths: src/view.cpp:9515-9529; tablet `promptWidthFor` src/view.cpp:10644-10648; src/main_ios.cpp:435; src/main_android.cpp:648
- Phone focus: policy/rules/client/window.star:902; microphone `promptMic` src/view.cpp:1813-1828; no key bound window.star:882-905
- No minimum window size: src/main.cpp:2306-2324
- Prompt height default: src/style.h:18, :31; src/window_app.h:100; read src/window_app.cpp:1067; caret_height, caret_offset_y policy/rules/config.json:123, :126

### 5.3 The prompt box
- Decoration (`Part::Prompt`): src/view.cpp:607-614; flex :683-688; padding :457-458
- Frameless text area: src/view.cpp:1833-1845
- `oneLineArea`, `promptPadY`: src/view.cpp:251-259
- Wrapping: src/view.cpp:5348-5350; `promptRows` :5939-5951; `quoteAreaHeight` :5921-5932
- `kPromptBytes`: src/view.h:1212; server limit src/frame_host.cpp:32; cut src/view.cpp:9638-9641, src/frame_host.cpp:3129-3150
- Combined limit: src/view.cpp:6130-6134
- Focus: src/view.cpp:7072-7077; `focus_prompt` window.star:902
- Values: policy/rules/config.json:117-134, :448; src/style.h:31-35; text_peak use src/view.cpp:7035, :7130

### 5.4 Typing
- No undo: prax lib/ui/src/ui_text_edit.cpp:369-374 (see 11-sources 11.1)
- Faces: src/view.cpp:6380-6383, :6928-6935; restyle round `promptRestyleRound` :6523-6528
- Styled span cap `kPromptStyledSpans`: src/view.cpp:6412-6431; Markdown off `promptMarkdown` :6624-6670; code highlight past the cap :6661-6663
- Hidden markers `hiddenLook`: src/view.cpp:3559-3570; just-typed exception `view.promptSettled` :6447-6456
- Caret `promptCaret`: src/view.cpp:6277-6357 (shown :6278-6281; hidden marker edge :6294-6312; thin caret :6321-6332); `segmentSize` src/window_app.h:106-109; left edge :315-318; caret_height cap src/window_app.cpp:1073
- Caret light `promptLamp`: src/view.cpp:6243-6250; `PipPulse::opposite` src/scanner_glow.h:232-235; `scannerClock` src/view.cpp:6222-6227; animation off src/view.cpp:1296-1301
- Prompt pulse `promptPulseGain`: src/view.cpp:6197-6212; users :6950, :6274; `_prompt_style` window.star:26-42
- Selection: src/view.cpp:6947-6953; `prompt_style.selection` users :3080, :4492, :9442; `snapPromptOffset` :7112-7123; `prompt_selection_shortcuts` window.star:950-952
- Quotes: `quoteIntoPrompt` src/view.cpp:9732; `promptQuoteBars` :6551; copy as Markdown :6905-6920
- Paste: `readClipboard` src/main.cpp:740-746; src/frame_host.cpp:3116-3150; `pastePreviewBytes` src/frame_host.h:278
- Attachments sent: src/frame_host.cpp:2089-2101; remove newest src/view.cpp:6881-6887
- Draft keeping: caret to end src/view.cpp:7152-7163; `Mirror::swapDraft` src/sync/mirror.cpp:132-139; held stays `Mirror::restart` :89-129, :512; `ComposerKeeper` src/tab_order.h:343-380; writer src/frame_host.cpp:101; `kKeptJoin` src/tab_order.h:235, src/tab_order.cpp:1007-1012

### 5.5 The bubbles above the prompt
- Shape `Part::PendingBubble`, `Part::PersonBubble`: src/view.cpp:431-437, :561-573
- Held outline `paintBubbleOutline`: src/view.cpp:903-944; march :938, :5673; breath :5663-5665
- Held join `Model::hold_draft`: src/model.cpp:135-142; restore `Model::restore_held` :150-154
- Pending values: src/window_app.h:212-213; policy/rules/config.json:332, :461-462
- Sending: src/frame_host.cpp:716-720, :2137-2140; no sending bubble for commands :2121-2131
- Sent and unread mirror: src/sync/mirror.cpp:609-631; drawn src/view.cpp:5914-5914
- Silent echo `blipped_`: src/frame_host.cpp:700-712
- Person flash: src/view.cpp:6155, :6183-6185
- Refusals `sendRefused`: src/frame_host.cpp:1172-1189; caption src/view.cpp:5534-5536; cleared at next key src/frame_host.cpp:2886-2895; sentences built at :2085, :1917

### 5.6 Balancing a person's bubble
- `balanceSentBubble`: src/view.cpp:3391-3400, called :5182, :5667, :5914, :5695
- `balancedSentMaxWidth`, `measureBalancedWidth`: src/view.cpp:3204-3389; `personRoom` :3185-3190
- Constants: long run :3208; narrowest :3247; stride :3249; tries :3250; allowance :3262; weight :3263; step :3269; spare :3274; cache :3116

### 5.7 Keys in the prompt
- Policy `prompt_key`: policy/rules/client/window.star:1259-1347 (window commands :1263-1299; cosmetic and real nudge :1313-1320; hold rules :1322-1343; hold_on_enter off :1344-1347)
- C++ `promptKey`: src/view.cpp:5976-6185 (nudge :6018-6027, :6090-6100; hold :6135-6138; release :6139-6160; full send :6162-6163; commands :6164-6181; working state :6005-6008; held counts attachments :6013)
- Keys routed: src/view.cpp:6888-6892, :7144-7150; IME :7144, :7854-7864
- `clear_composer`: window.star:1225-1227; src/view.cpp:8398-8412
- Command-Escape: window.star:791; src/view.cpp:8572-8574; src/frame_host.cpp:2196-2204
- Tab completion: window.star:1158-1175
- Escape: src/frame_host.cpp:2910-2922; src/view.cpp:10505-10534, :7850-7865
- Session menu keys: src/frame_host.cpp:2898-2901; src/view.cpp:10170-10254
- Disconnected: src/frame_host.cpp:2937-2940
- Same frame: prax lib/ui/src/ui.cpp:2943-2972, :2360-2362; lib/studio/app/src/studio_window.cpp:479
- No Starlark on typing: src/window_app.cpp:1494-1500
- hold_on_enter help rows: window.star:559-565, :721-728
- Prompt history: policy/rules/client/window.star:591-610; config.json `ui_flags.prompt_history_wrap`; `routePromptHistory` src/view.cpp; `PromptCommands` src/view.cpp:5953-5957 (#1056)
- Values: policy/rules/config.json:93, :659-666

### 5.8 Queue and steering
- Queue action with hold_on_enter: src/view.cpp:6151; src/frame_host.cpp:2091-2097
- Server queue: src/sync/hub.cpp:2226-2227, :2297-2298; src/server/drivers.cpp:1288; idle start src/sync/hub.h:289-291
- Steer: src/server/drivers.cpp:1232-1236; take_queue policy/rules/server.star:53-61
- `take_queue.join`: policy/rules/config.json:81

### 5.9 Sounds
- `sounds.hold` src/view.cpp:6136; `sounds.send` :6148-6149, :6165-6171; `sounds.nudge` :6024-6025; `sounds.discard` :8406-8407; copy cue :6914
- No cue: src/view.cpp:6165-6171; src/frame_host.cpp:700-712

### Later additions (v1.0.35, ac4191e3)
- 5.4 drafts kept (memory only for sessions not shown): src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360
- 5.4 paste as quote (R218, #1039): src/frame_host.cpp:3117-3128 (large paste first, then `pasteAsQuote`); src/frame_host.h:278 (`pastePreviewBytes` 4096); src/view.cpp:9773-9782 (`pasteAsQuote`: AI tab, flag, leading `>`, blank), :9732-9759 (`quoteIntoPrompt`, cut to room), :9333-9334 (text drop); src/main.cpp:875-879 (`dropText`); policy/rules/config.json:696 (`paste_as_quote` true); docs/ui-configuration.md (ui_flags)

## 06 Knight rider bar

### 6.1 What it feels like
- src/scanner_glow.h:33-36, :141-145, :173-174, :232-234 (ease, phantom flashes, nudge, caret)
- src/cursor.h:35 (Lost outline)

### 6.2 Where the bar stands
- src/view.cpp:274-276 (`leftEdgeInset`)
- src/view.cpp:278-281 (`caretInset`), :5769-5799 (`above`, the row's top), :5770, :5817 (`below`, the pinned row's bottom)
- src/view.cpp:6333-6334 (caret moved down by `caret_offset_y`)
- src/window_app.h:106-109 (`segmentSize`); src/view.cpp:490-494 (cell size)
- src/view.cpp:495-501 (red cell by `cursor_gap`)
- src/view.cpp:5801-5823 (pinned row beside the person's bubbles), :5803 (glow room), :5810-5819 (left edge out by the glow room)
- src/style.h:18, :31; src/window_app.h:100; src/window_app.cpp:1067 (`prompt_style.height` 81.2)
- config.json:123, :126 (`caret_height`, `caret_offset_y`); config.json:427 (`cursor_gap`)

### 6.3 The states
- src/sync/client.cpp:39-66 (`cursorFrom`, `withCredits`); src/sync/client.cpp:31-33 (`linkLost`); src/sync/client.h:29 (`kQuietMs`)
- src/frame_host.cpp:1194-1213 (`cursorShown`, the pressed look); :2222-2257 (Command-N)
- src/cursor.cpp:5-17 (`cursorLook`); src/cursor.h:36 (`kLostOutlinePoints`)
- src/server/supervisor.cpp:636-645 (`Supervisor::activity`), :669-682 (`shownActivity`); src/server/supervisor.h:552 (`activeAgents`)
- src/view.cpp:5731 (count at least 1); :813 (`scanner_ink` fallback); :818 (activity 0 is the prompt fill)
- src/view.cpp:5908-5913 (red cell and glow); :951-967 (`paintLostOutline`), :5856-5877; :5716-5724 (Lost resets the row)
- src/view.cpp:754-787 (`cursorFill`), :769-775 (credits-check breath)
- src/window_app.h:282 (`scannerInk`)
- config.json:473-474, :510-512 (cursor glow, Down colour)
- models/PressedLook.tla (`PressedIsNeverGrey`, `PendingIsActive` on main); models/Supervisor.tla (`BrokenNeverBusy` on main)

### 6.4 The sweep
- src/view.cpp:5840-5865 (lamp count, scanner sweep), :5632 (`+N` caption)
- src/scanner_glow.h:50-52 (`motionStep`), :66-99 (`spanFromNextCycle`, `ScannerSweep::span`), :102-106 (`head`), :109-135 (`lights`, afterglow), :112-115 (Gaussian), :119, :121 (step, horizon)
- src/scanner_glow.h:146-170 (`ScannerCount`); src/view.cpp:5837-5841 (spans per cycle)
- src/scanner_glow.h:228-235 (`PipPulse::light`, `opposite`); src/view.cpp:5884-5886
- src/view.h:888-943 (`View::scanners`); src/view.cpp:5647-5670 (tabs not shown followed)
- src/window_app.cpp:383-399 (`readCurve`), :474-475 (motion names), :662-678 (`transcript_style` ranges)
- src/window_app.h:286-288 (C++ defaults); window.star:44-57 (`_transcript_style`, curve and motion)
- config.json:342, :464-469 (`scanner_count_hold`, `scanner_spread`, `scanner_decay_seconds`)
- docs/policy.md:1374-1375 (a curve with a hold)
- prax-resolutions 06 item 4 (caption tone)

### 6.5 The lamp: glow and bloom
- src/view.cpp:811-825 (`scannerLamp`), :815-816 (curves), :817-822 (linear light)
- src/view.cpp:855-865 (`lampGlow`), :861 (rim)
- src/view.cpp:1329-1335 (`glowShadows`), :1330 (quantum), :1332-1333 (halo, bloom)
- src/view.cpp:5824, :5893 (HDR peak), :5906 (stacking level)
- config.json:463, :470-472 (dim gain, glow radius and strength, core)
- prax app_appkit_display.mm:78-79, app_uikit.mm:95-101, app_win32_display.cpp:200-210, app_display.cpp:26, app_android.cpp:221 (headroom per platform)
- prax layout_paint.cpp:1058, draw_lower.cpp:1570-1601 (shadow sigma, reach, corners)

### 6.6 Transitions
- src/view.cpp:5643-5913 (the scanner block), :5725 (no touch under red), :5728-5734, :5743-5762 (start, spread, fold, snap), :5829-5833 (frozen sweep and nudge origin), :5848 (activity fade)
- src/scanner_glow.h:181-215 (`ScannerNudge::origin`)
- src/view.h:946-951 (`nudgeScanner` clears the spans)
- src/view.cpp:6222-6227 (`scannerClock`, the caret's clock)

### 6.7 The nudge
- window.star:1313-1339 (`prompt_key` plans)
- src/view.cpp:6003-6008 (`serverCursor`, working for the keys), :6019-6027 (sound and `nudgeScanner` on the press)
- src/scanner_glow.h:181-207 (`ScannerNudge`), :189-191 (fade curve), :211-216 (`nudgedLights`)
- src/view.cpp:5829-5833, :5888 (nudge applied), :6231-6235 (`scannerNudge` from the settings)
- src/view.cpp:1258-1264 (`uiKey`, repeats dropped)
- config.json:339-341 (nudge values)

### 6.8 Feedback without poking
- src/view.cpp:6019-6027, :6146-6148, :6167-6174 (sounds on the press)
- src/frame_host.cpp:2206-2220 (`takeQueue`, `blipped_`, `takes_`)
- src/sync/hub.cpp:474-486 (`Hub::takeQueueAction`)
- src/view.cpp:6003-6005 (`serverCursor`); :6888-6892 (repeats dropped)
- src/frame_host.cpp:1194-1213 (pressed look)

### 6.9 Reduced motion
- src/view.cpp:1296-1301 (`idleAnimation`), :5835, :5847 (still head), :6231-6235 (no flash under reduced motion), :6243-6246 (caret held lit)

### 6.10 Many agents, narrow windows, platforms
- src/view.cpp:5559-5563 (room and pitch)
- config.json:134, :418, :436 (`prompt_style.width`, `bubble_padding_x`, `tablet_edge`)

### 6.11 Session lights
- src/view.cpp:7582-7633 (`sessionDropMenu`), :7583-7584 (size, column), :7630-7631 (colour at the top breath), :765, :767 (working, lost colours)
- src/frame_host.cpp:1685-1700 (`sessionList`, the shown row takes the tab's cursor)
- src/cursor.h:40 (`kBreathLevels`)
- config.json:498-515 (cursor colours)
- window.star:1043, :1055; cmake/ui_defaults.cmake; src/ui_settings.h:14-16; src/window_app.cpp:1019-1022 (how the values reach the window)

### 6.12 Keys
- src/view.cpp:6888-6892 (repeats); window.star:1313-1339

### Later additions (v1.0.35, ac4191e3)
- 6.2, 6.4 bar per session (R216, #1029): src/view.h:892-920 (`kSessionScanner`, `scanners`, `tabSession`, `sessionScanners`, `scannerKey`, `scannerOf`); src/view.cpp:5653-5718 (following every live session, Command-N's page strip taken on, archived dropped); AGENTS.md:235
- 6.4 full-width row, no caption (#1026): src/scanner_glow.h:248 (`scannerFit`); src/view.cpp:5771-5783

## 07 Cards, menus and bars

## 07 Sources (v1.0.35, ac4191e3)

Paths: view.cpp = src/view.cpp; frame_host.cpp = src/frame_host.cpp; window.star = policy/rules/client/window.star;
accounts.star = policy/rules/client/accounts.star; config.json = policy/rules/config.json.

### 7.1 Where a card stands
- centreOverWholeWindow view.cpp:8666; popupLayer view.cpp:8700-8712; popupShown view.cpp:8716
- typedDialogStyle view.cpp:2023; ui_flags.mobile_top_dialogs read at src/main_ios.cpp:436, src/main_android.cpp:649
- kPopupKinds src/view.h:355-357; kModalKinds src/view.h:1045-1046; "modal" kind view.h:1084-1085
- policy modal modalCard src/view.cpp@main; _modals window.star:237-280

### 7.2 Look, dim and outline
- card look view.cpp:415-423, :548-552; Display role view.cpp:9493 (also :1586, :1654, :7411, :8763)
- dim view.cpp:8700-8712; dimDialogBackdrop view.cpp:1501-1512; help.dim view.cpp:9158-9166
- modalOutline view.cpp:1442-1482 (colour source :1447-1455)
- Prax dialog square: prax kit_theme.h:262-263; kit_menu.cpp:494-510, :867-885 (11.4, 11.5)

### 7.3 Escape, and what a card lets through
- FrameHost::route frame_host.cpp:2883; lock frame_host.cpp:2649-2664, :2898; session menu :2904; dismissModal
  frame_host.cpp:2909-2919, view.cpp:10505-10534 (cue :9603); openModal order view.cpp:10493-10502
- Disconnected pass-through frame_host.cpp:2743-2764, :2748; nothing open view.cpp:7858-7862
- selector input view.cpp:7340-7343, frame_host.cpp:2987-3020; ask/vault frame_host.cpp:2980-2986, view.cpp:7328-7331;
  Prax dialogs frame_host.cpp:2963-2964
- Prax press outside: prax kit_menu.cpp:177-183, :826-831; ui.cpp:1550-1551

### 7.4 Shared values
- readMessageCard src/window_app.cpp:417; C++ struct src/window_app.h:181-196; window.star:1054; accounts.star:8-18
- config.json message_card, ui_style, transcript_style blocks

### 7.5 Disconnected card
- disconnectedCard view.cpp:8755-8763; disconnectedHolds src/view.h:1160
- linkLost src/sync/client.cpp:31-33; kQuietMs src/sync/client.h:29; status line client.h:28-33
- kDisconnectedGraceMs src/sync/disconnected.h:23 (DisconnectNotice :5-23; disconnected.cpp:6-20); heardOnce
  frame_host.cpp:2293; Enter under the card frame_host.cpp:2937-2940

### 7.6 Lock card
- lockScreen view.cpp:7379, keys :7419-7421; lockScreenTakes frame_host.cpp:2649-2664 (:2658-2660)
- iOS triggers src/main_ios.cpp:22-26; --locked src/main.cpp:21, :248; words src/client_lock.h:98-111; kLockInput
  client_lock.h:99-103
- lock_idle_minutes window.star:934; kLockIdleMinutesDefault src/window_app.h:120

### 7.7 Ask card
- askCard view.cpp:7252; secretDialog view.cpp:7181; selectors go view.cpp:1635-1642; selectorModalCard view.cpp:1519
- askLine view.cpp:10466-10469; askPill view.cpp:7297-7318; paste gives view.cpp:7285-7292; askValue view.cpp:10471-10480
- give cue modalCue view.cpp@main (#996)

### 7.8 Vault pages
- secretDialog view.cpp:7181-7240 (title :7203; keys :7222-7223; mask/reveal :7236-7240); /secrets not in help
  window.star:104

### 7.9 Server dialog
- serverDialog view.cpp:8070-8121 (square :8084); AskedServer src/main_ios.cpp:156, src/main_android.cpp:477;
  change_server view.cpp:8858; field cut kFieldChrome @main (#979)

### 7.10 Policy modals
- window.star:237-280 (_MODAL_DEFAULTS, _modals), :1102-1128 (Command-W), :1017; config.json@main ui_flags
  archive_clean_session_without_asking; sounds.modal_open, session_close config.json:157-186
- /logout modal: policy/rules/client/window.star:296-325 (`_modals`), :1288-1291; src/view.cpp:9978; accountDialog view.cpp:7717
  view.cpp:6054-6058

### 7.11 Account picker
- accountSelector view.cpp:1535-1629 (height cap :1541-1551; rows :1561-1629; roles :1599; focus :1621-1627);
  Part::SelectorCard view.cpp:415-428; SelectorBackground :407-414
- accounts.star:25-45 (signed-out), :64-67 (keys, reveal); window.star:1039-1040, :1202-1204
- picks frame_host.cpp:1822-1832 (sign_in_on_select), view.cpp:1407, :1415-1417; arrows frame_host.cpp:2943-2962
- /account <name> view.cpp:8025-8049; /select rename window.star:79-107, :1084-1088, :1143-1148
- accountPanel view.cpp:1635-1669 (not vanilla)

### 7.12 Accounts dialog
- accountDialog view.cpp:7717-7801 (rows :7774-7797; cut :7777-7786; switch cue :7467); accountMenuRows
  src/account_menu.h:59; kCardChrome @main (#976)

### 7.13 Limit offer
- limitPanel view.cpp:1232-1252; window.star:1003-1033

### 7.14 Help sheet
- helpSheet view.cpp:9150-9251 (layer :9158-9166; card :9171-9190; rule :9025; close gap :9225; version size :9251);
  fit view.cpp:8864-8873; helpInput view.cpp:10557-10624 (keys :10573-10590)
- _help_sheet window.star:401-486, :681, :719-746; rows :117-147, :540-679; _pc_keys :373
- help_sheet.cpp:120 (read), :275 (helpType), :298-305, :312, :346, :375-381, :437; fallbacks help_sheet.h:49-67

### 7.15 The drop menus' shared look
- layoutAccountMenu src/account_menu.h:160-178 (gap :164); kMinRowHeight account_menu.h:139; AccountMenuStyle
  :119-136; placeFixed view.cpp:7437; placeRow view.cpp:7536-7561; text inset view.cpp:7589-7591; role view.cpp:173,
  :7643-7644; ellipsize account_menu.h:180

### 7.16 Session menu
- sessionDropMenu view.cpp:7569-7633 (light :7583-7584, :7630-7631; closes :7575-7579); routeSessionMenu
  view.cpp:10036-10261 (keys :10155-10261); opening view.cpp:10263-10293; pointer :10312; frame_host.cpp:2898-2904
- sessionRows src/sync/tab_sessions.h:44-66 (kSessionLabelChars :65)
- @main: window.star:721-761, :1205; view.cpp:9738, :9916, :9952 (cues)

### 7.17 Load
- R152 only; PR #986 unmerged

### 7.18 Account menu (touch)
- accountDropMenu view.cpp:7668-7708; routeAccountMenu view.cpp:10337-10412 (double tap :10353; open cue :10377; switch
  :10412); addKeyRows view.cpp:9996; kTouchMenuKeys src/touch_keys.h:25-33; phone anchor view.cpp:1177
- accountDropdown view.cpp:1942-1971 (not vanilla)

### 7.19 Model and effort pickers
- window.star:1104-1151; selectorAction view.cpp:1365-1417

### 7.20 Phone list and back bar
- phoneMenu view.cpp:1014-1096 (gap :1040, padding :1041, rows :1065, :1082, none :1047-1049); phoneBack
  view.cpp:1146-1194 (room :1147-1148); _phone window.star:891-905; FingerScroll frame_host.cpp:2782; kLinePitch
  src/style.h:25; tab cue view.cpp:7888

### 7.21 Find bar
- findBar view.cpp:4155-4229 (gap :4159, padding :4160, field :4169, refreshFind :4207); window.star:1232-1240;
  kMaxMatches src/transcript_find.h:41; wrap transcript_find.cpp:157-167; closes view.cpp:8281-8282

### 7.22 Terminal key row
- src/remote_terminals.cpp:223-247; RemoteTerminals src/main_ios.cpp:386

### 7.23 Attachment tray
- attachmentStrip view.cpp:1721-1794 (corners :1738, glyph :1789-1794); remove view.cpp:6885

### 7.24 Voice
- menuTalk view.cpp:1101-1142 (padding :1106, kTail :1119); promptMic view.cpp:1813-1826; VoiceWindow
  src/main_ios.cpp:675; docs/voice.md

### Later additions (v1.0.35, ac4191e3)
- 7.1 popup and modal kinds incl. "archived": src/view.h:397-399, :1187-1188.
- 7.10 modal defaults and declarations: policy/rules/client/window.star:272-313; no buttons (refused): src/window_app.cpp:252-254; card drawn with title and lines only: src/view.cpp:8038-8053; Enter answers (plain Enter, press only): src/frame_host.cpp:2924-2935; Escape and press outside back out: src/view.cpp:10504-10521; cues: src/view.cpp:9917-9941 (modalCue, answerModal); archive's close-cue path: src/frame_host.cpp:1715-1731.
- 7.11, 7.19 choices are the session's own (R224): AGENTS.md "Sessions", #1035; FrameHost::setAccount, Hub::set (tests/sync/sync_test.cpp settings_are_the_sessions_own).
- 7.16 opening step and wrap: src/session_menu.h:196-218 (command), :292-298 (wrap), :222-250 (tabStep lights the shown row); ui_flags.session_menu_wrap_sessions true policy/rules/config.json:690; window.star:773-785.
- 7.17 Load (`#1045`/`#1052` in v1.0.35): one path for Command-L and /load src/view.cpp:904-924 (`openArchivedSessions`), :6038-6045 (/load delivery), :8581-8583 (Command-L); renders via `accountSelector` + `selectorModalCard` with `choice_kind == "load"` window.star:1110-1144, src/view.cpp:1535-1560, :8055-8068 (`archivedDialog` lifetime guard); `message_card.visible_rows` (10) config.json:105, `ui_flags.selector_wrap` (true) config.json:698; pages src/frame_host.cpp:3189-3213 (`stepArchived`), :1732-1741 (`askArchived`); load src/frame_host.cpp:1742-1766 (`loadSession`); Escape plays cancel src/view.cpp:10504-10521; bound on an AI tab only window.star:790, :1184-1185.

## 08 Indicators, motion, scroll

## 08 Sources (v1.0.35, ac4191e3)

### 8.1 Rules every animation shares
- idleAnimation: src/view.cpp:1296-1301
- saving power (low power, battery): src/main.cpp:805, :1175
- idle_animations, battery_animation_idle_seconds: policy/rules/config.json:394-395; fallbacks src/window_app.h:221-222; range src/window_app.cpp:637
- glyph birth and person flash read only Reduce Motion: src/view.cpp:3027, :3054, :5140, :6184
- HDR gain clamp and rounding: src/view.cpp:3033, :5147, :6210
- Reduce Motion per platform: prax c99549fe app_win32_window.cpp:141-143 (Windows), app_shared_linux.cpp:248 (Linux), app_android.cpp:223-224 (Android)
- Dashboard key scrolls ignore Reduce Motion: prax html_view.cpp:1428-1431, :1645; nexus glide reads none: src/scroll_glide.cpp (no Reduce Motion reference)

### 8.2 The connecting pulse
- phase Connecting: src/frame_host.cpp:792; starts Connecting src/frame_host.cpp:1982
- placement by panels: window.star:861-877; Status panel src/view.cpp:9379-9382; Dashboard line src/view.cpp:2517-2519
- connectingMessage: src/view.cpp:6256-6272; gain promptPulseGain(true, 1) src/view.cpp:6197-6211, used at :6274
- caret_* keys drive promptPulseGain only (selection fill :6700, Connecting :6024); caret light PipPulse::opposite src/view.cpp:6243-6246 (settlements S2)

### 8.3 Glyph birth
- lightNewText, glyphLight: src/view.cpp:3023-3067; off at peak 1 src/view.cpp:3054-3055
- runs per packet: src/view.cpp:3057-3060; birth spacing and stagger cap :3062-3063; gain :3029-3033; expire :3069-3073
- quoted text not lit: src/view.cpp:4960
- keys: policy/rules/config.json:303-305, :487; ranges src/window_app.cpp:656-658

### 8.4 The person flash
- flash record and gain: src/view.cpp:5138-5149; press sites src/view.cpp:6152-6156, :6182-6185
- keys: policy/rules/config.json:335-336; ranges src/window_app.cpp:660-661

### 8.5 The overlay's show and hide
- carryOut: src/main.cpp:342-433; trace src/main.cpp:1349-1375
- veil and unpaced frame: src/main.cpp:414-424; reveal and open cue src/main.cpp:1355-1369
- opacity in one step: src/main.cpp:370, :1359; ordered out at once src/main.cpp:377; hide path src/main.cpp:356-391
- hotkey during a veiled show hides: src/main.cpp:1242
- AppKit animation off: src/platform_mac.mm:449
- key check 0.5 s: src/main.cpp:294 (kKeyCheckSeconds)
- target (#996 21ec30c5): src/toggle_motion.h (`kLead`), src/toggle_motion.cpp:27-30 (ease), src/platform_mac.mm `scaleOverlay`, policy/rules/config.json, range src/window_app.cpp:986-1005; AGENTS.md:101 (R006)

### 8.6 macOS transition activity
- prioritizeOverlayTransition: src/platform_mac.mm:259-271 (floor :266, reason and options :262-263); called src/main.cpp:355

### 8.7 How scrolling feels
- touch drag scrolls: AGENTS.md "Phones and tablets" (R015)
- toolkit wheel/trackpad: 11-sources 11.7

### 8.8 The transcript
- no scrollbars, overflow: src/view.cpp:244-246, :328-345
- follow end: src/view.cpp:5339-5340; anchoring src/view.cpp:342-345
- prompt key to end: src/view.cpp:5976-5978, :5338-5346; cutFollow src/view.cpp:9651
- keepScroll, leaveTranscript: src/view.cpp:2331-2410
- hide mode anchor: src/view.cpp:2412-2432, :5381-5411
- keys: window.star:1186-1192; ScrollTranscript src/view.cpp:8383-8397
- scroll_page_fraction: policy/rules/config.json:478

### 8.9 Reveal
- output selection: src/view.cpp:5413-5433, :5514-5518
- find: src/view.cpp:5435-5466 (third :5462), :4148-4150
- picker row: src/view.cpp:1994; selected tab src/view.cpp:2244-2250

### 8.10 The help sheet
- helpInput: src/view.cpp:10556-10596 (keys :10584-10590, page step :10565, notch :10594)
- scrollHelp: src/view.cpp:10539-10553; opens at top src/view.cpp:10456

### 8.11 The Dashboard glide
- GlideScroller: src/scroll_glide.h, src/scroll_glide.cpp (hold :177-195, hide :226-241, pan :249-306, rest :310-340)
- values per frame: src/view.cpp:9538; src/board.cpp:370-377, :581
- scrollEvent: src/board.cpp:1192-1235 (interrupt :1227-1232)
- keyDirection: src/board.cpp:1143-1154; Command-Up/Down as Home/End src/board.cpp:1176-1188
- ui_scroll: policy/rules/config.json:705-714; window.star:1050; src/window_app.cpp:880 (decay range :1006); UiScroll{} src/ui_settings.h:54-59 via cmake/ui_defaults.cmake; constants src/scroll_glide.h:52-66

### 8.12 The phone's list of AIs
- FingerScroll: src/finger_scroll.h (constants :29-35), src/finger_scroll.cpp (compiled ui_scroll :53-54, :194; stop :185)
- wiring: src/frame_host.cpp:2782-2824; drawn src/view.cpp:1014-1044; list window.star:896-922

### 8.13 A finger on Android (TouchPan)
- src/touch_pan.h, src/touch_pan.cpp:13, :101, :134, :153; used src/main_android.cpp:692-697; touchPans src/view.h:1075

### 8.14 Tap slop
- watchTap: src/frame_host.cpp:2694-2725; kTapSlop src/frame_host.cpp:2684
- PromptTap::kSlop: src/soft_keyboard.h:48

## 09 Sound

## 09 Sources (v1.0.35, ac4191e3)

Paths: view.cpp = src/view.cpp; view.h = src/view.h; frame_host.cpp = src/frame_host.cpp; main.cpp = src/main.cpp;
window_app.* = src/window_app.*; window.star = policy/rules/client/window.star; config.json = policy/rules/config.json.

### 9.0 What nexus sounds like
- slot values config.json:137-270; copy default window_app.h:140
- cue on the press: AGENTS.md:187-188 (LOCKED rules 3-5); cut fade and duck src/ui_audio.cpp:112-127
- cancel character AGENTS.md:106; close cue AGENTS.md:104

### 9.1 How a cue's value reaches the window
- `"sounds": config.get("sounds", {})` window.star:1042
- readSurface window_app.cpp:719-792 (reset :727, slots :785-792); invalid answer window_app.cpp:1185-1185
- field defaults src/ui_audio_cue.h:25-32; policy read before the window runs main.cpp:1898
- @main: readSurface slots and parts window_app.cpp:711-776; copyChirp window_app.h:138

### 9.2 The cue format
- Chirp defaults src/ui_audio_cue.h:26-28; kChirpMostNotes :34; ranges window_app.cpp:621-626
- gain 0 opens nothing src/ui_audio.cpp:34; packing src/ui_audio_cue.cpp:9-20; length :52
- @main: shape fields and ranges window_app.cpp:716-739; parts window_app.cpp:743-768;
  kChirpMostParts src/ui_audio_cue.h:35; packShape src/ui_audio_cue.cpp:24-30; docs/policy.md:1394

### 9.3 The synth
- strike src/ui_audio_cue.cpp:102; notes :104-111; partials :114; swell :116-117
- @main: shaped envelope, sweep, noise, end fade src/ui_audio_cue.cpp:68-96

### 9.4 The slots
- slots window_app.cpp:785-792; values config.json:137-270 (cancel :138-152, close :153-194, confirm :195-200,
  dialog :201-206, discard :207-212, hold :213-215, nudge :216-223, open :224-229, ready :230-235, send :236-241,
  startup :250-256, step :257-262, tab :263-268); copy window_app.h:140
- @main: config.json:135-261 (cancel :136, chick :144, modal_open :157, session_menu_open :166,
  session_close :172, session_new :240, step :255); window_app.h:138-144
- rulings R178, R180-R184; tests/window/test_ui_audio_cue.cpp@main cancelLetsGo (cancel length halved, comment :297-298)

### 9.5 The event-to-cue map
- overlay: launch main.cpp:1118-1129; show main.cpp:1367; hide main.cpp:367; windowed main.cpp:1079-1080;
  @main reversed hide main.cpp:410, shown-only close :366
- prompt: nudge view.cpp:6019-6028; hold :6135-6137; send :6139-6148, :6162-6176; echo frame_host.cpp:698-714,
  count :2095, take :1914-1915; window commands view.cpp:6121-6124
- tabs: tab cue view.cpp:7628-7633 (@main :7628-7639 skips a gone tab); discard view.cpp:7965-7975;
  ready frame_host.cpp:686-689; Command-W view.cpp:8533-8563; Command-N view.cpp:8576-8580
- @main: chirpClosed view.h:504, view.cpp:8242, frame_host.cpp@main:1640, :1713; chirpNewSession
  view.h:507, frame_host.cpp:2159; openModalCard/open_cue view.cpp:9575-9580; _modals
  window.star:248-280
- copy: frame_host.cpp:2965-2973, :3052-3057; view.cpp:6907-6912, :8367-8380, :969-972
- modals: dismissModal view.cpp:10505-10508; frame_host.cpp:2908-2919; view.cpp:1368-1370, :10579-10580, :10616-10617;
  picker confirm view.cpp:1406-1407; popover confirm frame_host.cpp:1823-1824; account dialog view.cpp:7800-7803;
  dialog cue view.cpp:7900-7904; step view.cpp:1604-1609, :1989-1992; logout buttons view.cpp:7417-7424
- @main: modalCue view.cpp:9583-9599; accept sites view.cpp:7060, :7116, :7552, :7882; AGENTS.md:266
- menus: session menu open view.cpp:10264-10291; step :10202-10249, :10308-10312; pick :10137-10147; Escape :10251-10254;
  touch account menu :10345-10378, :10394-10396, :10398-10414; ends src/session_menu.h:174-184
- @main: stepCue view.cpp:9704-9706; keyboard open :9740; click open :9954; pick :9821; Escape menu_close :9918;
  touch menu_open :10041; AGENTS.md:360-366
- rulings R022, R047, R053, R054, R175, R177, R179-R187

### 9.6 Playing a cue
- View::chirp view.h:530-532; App::play main.cpp:188; UiSounds::play src/ui_sounds.cpp:11, :42-46; clients
  main.cpp:886-887, src/main_ios.cpp:674, src/main_android.cpp:777
- UiAudio::play src/ui_audio.cpp:33-46; newest wins src/ui_audio_session.cpp:5-7; cut fade src/ui_audio.cpp:132;
  duck :134; mono :173-174; stays open :106; worker wait :103; stall src/ui_audio_session.cpp:35-65,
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
- @main NEXUS_SILENT src/ui_audio_output.h:36-43, src/ui_audio.cpp:27, main.cpp:2097
- lock view.h:529-532; hand-over main.cpp:885-887
- /quiet window.star:1269-1270, help row :418; clears draft view.cpp:6121-6124; scope frame_host.cpp:1662-1669,
  src/sound_choices.h:5-10; refusal src/ui_sounds.cpp:32; files src/ui_sounds.cpp:15-25; set before each cue :44;
  quiet closes src/ui_audio_session.cpp:9-12; no home src/ui_sounds.h:28-30

### 9.9 System notification sounds
- notification_sound frame_host.cpp:2405; when active src/notice_look.h:18-21
- macOS src/platform_mac.mm:611; iOS src/platform_ios.mm:146; Linux src/desktop_notify.cpp:414-415;
  Windows src/notice_tray.h:27-30; Android sets no host.notify (src/main_android.cpp)

### Later additions (v1.0.35, ac4191e3)
- 9.4 values: policy/rules/config.json sounds (cancel :137-144, modal_open :158-166, session_menu_open :167-172, session_close :173-, select :262-267, tab :268, session_new :241-); menu_open/menu_close slots src/window_app.cpp:788.
- 9.5 archive Enter plays select alone: window.star:311 (accept_cue "select"); src/view.cpp:9917-9941; src/frame_host.cpp:1727-1729. Load (#1045): routed through `accountSelector` (cancel on Escape src/view.cpp:10509).

## 10 Keys and behaviour

## 10 Sources (v1.0.35, ac4191e3)

Paths: window.star = policy/rules/client/window.star; conversation.star = policy/rules/server/conversation.star;
client.star = policy/rules/client.star; config.json = policy/rules/config.json; C++ under src/.

### 10.1 How keys are read
- chord parser window_app.cpp:27-54 (modifier words :27-40); Command/Option by position style.h:91-92, :99-100
- Option by position @main #941 (5ff8dba6) style::kOption
- once per press View::uiKey view.cpp:1258-1264; captureShortcuts view.cpp:7349-7350; repeating_keys window.star:1256
- mac mode edit_keys.h:64-84, editKeyTaken frame_host.cpp:2832-2863, captures first :2845-2853; _ui_keys window.star:386-398
- ui_flags.mac_mode config.json:687; ui_keys.copy/cut config.json:664-665
- refused answers window_app.cpp:920-946; hide_on_blur :937-939; defaults generated cmake/ui_defaults.cmake
- AGENTS.md:350-351 (R162, R164); :187 (R175); window.star:1081-1083 (R165, R166)

### 10.2 Keys on every tab
- window event bindings window.star:1150-1258; window_keys window.star:767-792; hide_mode_keys :233; help shortcut removed (#1046, `/help` only)
- tab_navigation :804-807; tab_reorder :808-809; reload_dashboard_keys :212, :810-812; help fallbacks :493, :501
- captured ahead view.cpp:7828-7839; move_tab model.cpp:315-321
- Command-Up/Down, Command-Option-Up/Down window.star:738-739, :570-570 (#941, #996); Command-L #986 (open)
- Alt-Shift-= arriving as "=" window.star:369-370; iOS "+" view.cpp:2230-2234, main_ios.cpp:390
- AGENTS.md:124, :129, :134, :143, :379

### 10.3 An AI tab: sessions, pickers, accounts
- AI bindings window.star:950-962, :1017-1040, :1097-1205; model_effort_keys config.json:22, window.star:228
- account_shortcuts window.star:957; account_picker_shortcuts config.json:20; account_switch_keys config.json:21
- Tab completion window.star:1158-1175; Enter on /model, /effort :1104-1105; picker drops bindings :1110-1157
- limit_choice_keys window.star:1021-1031; signed-out Escape :1034-1035
- new_session view.cpp:8576-8580, frame_host.cpp:2222-2255, sync/tab_sessions.cpp:22
- close_tab view.cpp:8533-8561; AI group not closable window.star:826-830
- archive_session @main window.star:1103-1128, :267; _SESSION_MENU_PASSES @main :753 (#944, #1003, #996)
- AGENTS.md:105, :136, :358-370 (R130, R145-R151); R152 live 2026-12-05

### 10.4 The transcript and find
- transcript_scroll_keys window.star:1186-1192 (help copy :613-615); output_selection_keys config.json:27, window.star:757,
  :1221-1223; copy_message_keys config.json:30, window.star:759
- transcript copy frame_host.cpp:2966-2974, edit_keys.h:90-94; typing drops selection frame_host.cpp:2975
- pointer frame_host.cpp:3050-3081 (drag :3050-3060, double-click :3064-3074, click :3075-3081, link :3059-3060)
- find bindings window.star:1232-1240
- AGENTS.md:379 (R167); window.star:560-561

### 10.5 The tab strip by pointer
- click and home view.cpp:7877-7880; tab cue :7882-7888; drag model.cpp:315-321; session menu click view.cpp:10263-10293;
  touch never shows it view.cpp:9301; tablet drag prax kit_choice.cpp:67, :820-823 (11.6)

### 10.6 Terminal tabs
- capture view.cpp:7828-7839; Escape to the shell view.cpp:7850-7853; Command-Escape taken :7848-7849
- terminal keys prax terminal.cpp:1054-1100, :1480-1560; AGENTS.md:128, :153

### 10.7 The sprint tab
- board keys board.cpp:1143-1188 (scroll :1149-1152, Command-Up/Down :1176-1188); page gets unbound keys
  frame_host.cpp:3087-3095; keyboard path prax html_view.cpp:1407-1425; board forward board.cpp:1197-1236

### 10.8 The overlay: keys the system sees
- overlay_hotkey config.json:111-114, window.star:557, :932; Command-Q platform_mac.mm:287-294; Alt-F4 main.cpp:1298-1304
- Command-Escape forward main.cpp:789-799, key_forward_mac.mm:10-27; Command-H release main.cpp:801-802,
  key_forward_mac.mm:32-48; app menu prax app_appkit.mm:55-68, app_appkit_menu.mm:208-238
- app switcher main.cpp:768-776, :999-1004; help Command-Q macOS only window.star:659-660

### 10.9 Phones and tablets
- touch rows touch_keys.h:24-29, view.cpp:9996-10013; phone rows window.star:910-914; _phone window.star:896-923
- hardware keyboard frame_host.cpp:2696; tap ends editing frame_host.cpp:2694-2739; no Escape hide main.cpp:1938-1939
- first frame main_ios.cpp:435-437, :665, :671; main_android.cpp:647-650, :770; mobile_tap_ends_editing config.json:681
- help close box view.cpp:10598-10620; key row remote_terminals.cpp:243-249

### 10.10 Keys still to build
- link frame_host.cpp:3059-3060; transcript control :3024-3045; Details view.cpp:2063-2071; selection start
  frame_host.cpp:3050-3081; vault reveal view.cpp:7236-7240; change server view.cpp:9389; 00 §0.2.12 list

### 10.11 Who gets a key first
- FrameHost::route frame_host.cpp:2883-3117: notices :2889-2895; lock :2898, :2649-2664, view.cpp:7419-7421; session
  menu :2653, view.cpp:10155-10260; modal Escape :2657-2669, dismissModal view.cpp:10505-10538, openModal :10493-10503;
  help :2672; Disconnected :2496-2529; picker rows :2679-2698; copy :2702-2710; picker :2723-2739
- bindings view.cpp:7325-7367, _bind window.star:822-823; overlay Escape view.cpp:7850-7865
- ui_keys config.json:667-670; dismiss fallback frame_host.cpp:2870
- session menu silent Escape @main (R187); settlements S10

### 10.12 The prompt's focus
- view.cpp:7074-7077; _phone focus_prompt window.star:902; prax ui.cpp:1255-1261

### 10.13 What passes over a modal
- no bindings view.cpp:7330-7332; over selector view.cpp:7340-7343; pointer frame_host.cpp:2987-3014;
  session menu outside session_menu.h:7-14; AGENTS.md:300

### 10.14 The overlay hides by itself
- OverlayRules::observe overlay.cpp:21-32; keyCheck :34-40; Linux switch :46-62, main.cpp:996-997; app switcher
  main.cpp:999-1004; macOS activation platform_mac.mm:187-195; Windows main.cpp:1006-1012; launcher main.cpp:777-786
- hand-off overlay.cpp:68-70, main.cpp:369-383; hide_when_apps_open config.json:83, window.star:1065

### 10.15 Slash commands
- _COMMANDS window.star:180-213; _NEXUS_COMMANDS :215; prompt_commands :943, :1086; _UNLISTED_COMMANDS :104;
  _REMOVED_COMMANDS :110; _command_problem :154-162
- server commands conversation.star:185-328 (/usage :196-232, /goal :233-239, /compact and /clear :258-261, /info :268-294,
  /model :295-328); _PURCHASE_COMMANDS :42
- /help view.cpp:6029-6045; /account window.star:1201-1204, view.cpp:8462-8502; /select removed -> `_REMOVED_COMMANDS` window.star:110 (#1060); /logout window.star:1288-1291,
  view.cpp:6054-6064; /secrets view.cpp:5982-5997; /stop window.star:1271-1272; /close :1280-1285;
  /restart :1265-1268, view.cpp:6072-6083; /quit window.star:1277-1278; /quiet :1269-1270; /clear signed out
  window.star:1286-1287, view.cpp:6046-6053; /goal cue view.cpp:6167-6176
- /account and removed @main window.star:106, :153 (#973); /name @main conversation.star:159 (#942)
- R093, R144, R153-R155, R157 (appendix-rulings)

### 10.16 How a typed line is tested
- prompt_key window.star:1259-1347; promptKey view.cpp:5976-6185 (/secrets :5982-5997, /logout :6065-6070,
  /restart :6072-6083, limit :6014-6018)

### 10.17 Window actions
- View::shortcut view.cpp:8339-8633: select_tab :8429-8437, select :2039-2052; move_tab :8439-8445; zoom :8517-8521,
  client.star:4-7; stop src/view.cpp:8572-8574, frame_host.cpp:2192-2203, view.cpp:6084-6092; close_tab src/view.cpp:8533-8561;
  open_terminal :8332-8338; hide_mode :8503-8504; help :8506-8510; reload :8511-8516; scroll :8383-8397;
  selection :8342-8356, :8323-8329; copy_message :8367-8382
- double-click frame_host.cpp:3064-3074, quoteIntoPrompt view.cpp:9732-9759; copy selectedReplyParts view.cpp:9678
- close cue @main #996 (R180)

### 10.18 Limits
- frame_host.h:264-267; reply_images.h:56; view.h:633; tab_order.h:187; terminals.cpp:213; remote_terminals.cpp:196;
  native_tabs.cpp:13; terminal_launch.h:53; voice/voice_turn.h:64-65; board.cpp:48; main.cpp:291, :298;
  sync/attention.h:45

### 10.19 Notifications
- sync/attention.h:1-12; viewing main.cpp:2117, frame_host.cpp:2362-2366; stepAttention frame_host.cpp:2361-2409
  (name :2398-2404); click main.cpp:1205-1211; noticeLook notice_look.h:18-21
- config.json:49, :82, :516, :686-689; window.star:1064
- macOS platform_mac.mm:531-626; Linux desktop_notify.cpp:402-423; Windows platform_win.cpp:215-390
- per-session click @main #968 (39209da3)

### 10.20 Launch, the hotkey, hiding and quitting
- launch main.cpp:1079-1142, restart show :1131-1139; overlay event window.star:931-932; overlayBinding
  window_app.cpp:1351-1370; re-check main.cpp:1103, :1254-1262; Wayland toggle main.cpp:1105-1117, :1197-1203
- OverlayRules::hotkey overlay.cpp:13-15; portal hotkey_portal.cpp:26, :28, :293
- failure main.cpp:1118-1141, platform_win.cpp:126, platform_linux.cpp:51, platform_mac.mm:257
- hide main.cpp:355-388; quit main.cpp:1885-1886, view.cpp:6115-6120; --windowed main.cpp:191, :1935-1939
- flags config.json:677-685; uses main.cpp:1050, :355, :757, :983, view.cpp:9539, main.cpp:1346

### Later additions (v1.0.35, ac4191e3)
- 10.2 Command-L archived_sessions: policy/rules/client/window.star:787-790, bound on an AI tab :1182-1185.
- 10.3 Command-Up/Down opening step and wrap: src/session_menu.h:196-218; load and create one at a time, pending page: src/frame_host.cpp:1742-1766; AGENTS.md "Sessions" (Command-L bullet).
- 10.11 Escape order (help, modal, archived, secret, server, ...): src/view.cpp:10493-10521 (`dismissModal`); key routing order: src/frame_host.cpp:2899-2936.
- 10.15 /load: window.star:180-215 (`_COMMANDS`), :1273-1276 (prompt_key); src/policy/host.cpp (`Delivery::Load`); src/view.cpp:6038-6045. /agents: window.star:186; policy/rules/server/conversation.star:136-193. /update (#1061/#1062): window.star:180-215, :414; conversation.star:179-195. /select removed (#1060): window.star:110. Per-session /model, /effort, /account: AGENTS.md "Sessions", #1035.
- 10.16 order: window.star:1264-1280.

## 11 Toolkit

## Sources for 11-toolkit.md

Prax paths in 11.1-11.11 are from the Prax tree (c99549fe; toolkit pin at v1.0.35 is 77764d7c in CMakeLists.txt:148).
nexus paths cite v1.0.35 (`git show v1.0.35:<path>`, ac4191e3).

11 (intro): CMakeLists.txt:112-153 (FetchContent prax, c99549fe); lib/studio/kit/src/kit.cpp:460-471 (control heights in kit px); src/view.cpp:9413 (nexus's own scale k).

11.1: lib/text_edit/src/text_edit_command.cpp:196-225 (one key map); :117-130 (Backspace by code point, emoji whole); :132-159 (word after/before); :14-47 (word = UAX 29 segment starting with letter/number/connector; Han/Hiragana runs); :208-211 (Control/Super Home/End; word delete); :215-221 (A/C/X/V with Super or Control); lib/text_edit/src/text_edit_motion.cpp:390-393, :406-407, :484-489; lib/ui/src/ui_text_edit.cpp:311-312 (Up/Down multiline only); :343-351 (password delete; Enter in area); :356-375 (copy/cut/paste; Z/Shift-Z fall to default: no-op); :480-483 (Enter inserts line feed); lib/studio/kit/src/kit_input.cpp:1021-1040 (field history Up/Down); lib/ui/src/ui.cpp:1180-1200, :1262-1265 (unclaimed Page keys scroll); lib/app/backends/appkit/src/app_appkit_window.mm:999-1002, :1053-1056 (Command chords skip interpretKeyEvents; doCommandBySelector no-op: no Emacs keys); lib/app/backends/appkit/src/app_appkit_input.mm:215-226 (Option=Alt, Command=Super); lib/app/backends/win32/src/app_win32_input.cpp:240-253 (Alt=Alt, Win=Super); src/edit_keys.h:17-18, :65-86 (mac mode rewrites); src/frame_host.cpp:2832-2868; src/view.cpp:6890-6892 (submit/queue/force_send captured ahead of the area); src/view.cpp:8357-8365, policy/rules/client/window.star:762 (find bar Enter/Escape).

11.2: lib/ui/src/ui_text_edit.cpp:377-425 (clicks 1/2/3/4, drag by unit, shift-click); lib/text_edit/src/text_edit_command.cpp:164-180 (double click = segment); lib/ui/src/ui_text_edit.cpp:609-617, :673-676 (no auto-scroll timer); lib/ui/src/ui.cpp:1554-1556 (multi-click on same node); lib/app/backends/appkit/src/app_appkit_window.mm:816; lib/app/backends/uikit/src/uikit_view.mm:496; lib/app/backends/win32/src/app_win32_input.cpp:126-129; lib/app/backends/shared/src/app_shared_linux.h:48-49; lib/app/backends/android/src/android_input.h:54-56 (click thresholds); lib/ui/src/ui_text_edit.cpp:430-445, :636-670 (composition as ordinary text, commit, focus loss); lib/ui/src/ui.cpp:1219-1223 (composing keys go to focus only); lib/studio/kit/src/kit_input.cpp:1081 (placeholder hidden); lib/app/backends/appkit/src/app_appkit_window.mm:1038-1045, :1125; src/view.cpp:7854-7867 (nexus checks composing); lib/ui/src/ui_text_edit.cpp:233-244 (paste normalisation), :356-367, :651-655; lib/ui/src/ui.cpp:2901-2909 (async paste); src/view.cpp:6893-6910 (nexus captures paste, quote copy/cut).

11.3: lib/ui/src/ui.cpp:1213-1270 (routeKey: capture, claim, Tab, Enter/Space, scroll; focus visible on non-modifier key); :1544 (pointer press hides focus ring); :1115-1148 (focusStep pre-order, focus scope); :1591-1592 (pointer activation on release inside); lib/ui/src/ui_text_edit.cpp:449-498 (keys the edit claims); lib/studio/kit/src/kit_button.cpp:225; kit_choice.cpp:782, :836; kit_menu.cpp:577; kit_input.cpp (focusable controls); lib/studio/kit/src/kit.cpp:317, :326-334 (ring: 1 px accent outline, offset 1); lib/studio/kit/src/kit_input.cpp:160-165, :407, :458-462 (field border accent when focused); src/view.cpp:7349, :7829-7838 (window shortcuts captured on outermost node); src/view.cpp:7072-7077 (prompt refocused every frame); policy/rules/client/window.star:902 (phone focus_prompt false), :1176 (Tab bound only for completions); src/view.cpp:1063, :1080, :1187 (phone rows, back chevron: Ghost buttons).

11.4: lib/studio/kit/src/kit.cpp:17-19, :47-65, :303-318, :389-397, :445-453 (looks, disabled, hand cursor, fades); lib/studio/kit/src/kit_button.cpp:19-33, :55-84, :228, :236 (sizes, padding, border, label role, nowrap, icon sizes); lib/studio/kit/include/pr/kit_theme.h:255-263 (heights; kPrKitRadius 3 unused); lib/studio/kit/src/kit_icon.cpp:31-53, :88-89; lib/studio/icons/include/pr/studio_icon.h:98-99 (24 grid, stroke 2); src/view.cpp:1063, :1080, :1139, :1187, :1820, :1944, :2055, :2232, :7417-7419; src/remote_terminals.cpp:237, :248 (variants nexus uses).

11.5: lib/studio/kit/src/kit_menu.cpp:36-46 (scrim 0.55, inset 120, width 420); :823-859 (prKitModal: Escape, outside press, focus move on open); :867-885 (prKitDialog header, close button first, body); :177-183 (dismissed: press outside portal and trigger); :291-321, :537-556, :540-545 (popover); :331-343, :380-418, :558-612 (menu, item look, arrows only with Closer); :494-510 (card style); lib/ui/src/ui.cpp:2048-2064, :2134-2160 (overlay and cover over whole root; placement); :3320-3326, :1550-1551 (pressed outside by layout ancestry); :665-667 (parentOf is layout parent); src/view.cpp:7717-7805 (account and sign-out dialogs, trigger = Part::Window), :1501-1512 (dimDialogBackdrop), :2023-2029 (typedDialogStyle: ui.dialog_width, dialog_inset, top on iPad), :7068-7077 (focus yielded to dialogs), :1962-1993 (account popover, leavesFocus), :1590-1626 (/select rows: Ghost buttons, lit row focused), :7777-7787 (nexus ellipsizes rows); src/frame_host.cpp:2943-2964 (slot picker arrows are nexus's; no window binding while an account dialog is up).

11.6: lib/studio/kit/src/kit_choice.cpp:67, :88-147, :683-765, :802-823, :834-853 (strip, tab, looks, overflow visible, shrink 0, drag threshold 4, drop caret, Left/Right); lib/studio/kit/src/kit.cpp:62-65 (tab looks); lib/ui/src/ui.cpp:1250-1254 (Escape cancels drag), :3291 (no pan while drag armed); src/view.cpp:2077-2159 (nexus restyles tabs, sets widths), :1892-1927 (mirrorMove), :2125-2126 (nexus cuts titles), :468-471 (no overflow on StripRow).

11.7: lib/app/include/pr/app_input.h:239 (line = 40); lib/app/src/app_event.cpp:54-59; lib/app/backends/appkit/src/app_appkit_window.mm:776-791; lib/app/backends/win32/src/app_win32_input.cpp:583-600; lib/app/backends/x11/src/app_x11_input.cpp:270-300, :455-461; lib/app/backends/wayland/src/app_wayland_input.cpp:229-278; lib/app/backends/android/src/android_input.cpp:315-324; lib/ui/src/ui.cpp:1081-1084 (smooth only for lines, not with reduced motion), :1166-1170, :1180-1210; lib/layout/src/layout_scroller.cpp:126-128, :170-174, :201-218, :243-247, :264, :303, :318; lib/layout/src/layout_scroller.h:38 (1500 ms); lib/app/backends/uikit/src/uikit_view.mm:338-352, :587-631 (panner, bounces NO, default deceleration); lib/layout/include/pr/layout_tree.h:116-117; lib/layout/src/layout_scrollbar.cpp:42-66; layout_scrollbar.h:16-18; layout_scrollbars.h:44-52; layout_scene.cpp:100-136; layout_style.cpp:1352-1361; lib/app/backends/appkit/src/app_appkit_window.mm:1292-1298; lib/app/backends/uikit/src/app_uikit.mm:625-626; lib/app/backends/win32/src/app_win32_window.cpp:145-151; src/scroll_glide.h:1-66; src/board.cpp:1197-1236.

11.8: lib/html/src/html_view.cpp:1167, :1174-1199 (scrollByKey), :1400-1431 (Tab, Enter, Space, smooth), :1461, :1602, :1645; lib/html/src/html_focus.cpp:48-79 (focusable elements); lib/html/src/html_style.h:80 (:focus-visible outline auto); lib/css/src/css_style.cpp:50-53 (medium = 3); lib/css/src/css_presentation.cpp:2922-2933; lib/layout/src/layout_paint.cpp:1619-1650 (outline follows radius); src/board.cpp:1197-1236 (keys passed to the page).

11.9: lib/layout/src/layout_paint.cpp:2478-2532 (highlight: square rect per fragment, glyph ink); lib/layout/include/pr/layout_tree.h:262-270; lib/layout/src/layout_paint.cpp:1047-1061 (sigma = blur/2, inset, order); lib/draw/src/draw_lower.cpp:1570-1611 (4 sigma, spread and radii); lib/path/src/path.cpp:526-542, lib/path/include/pr/path.h:65 (corner rect clockwise from top-left arc end); lib/path/src/path_stroke.cpp:623, lib/path/include/pr/path_stroke.h:53 (dash phase); src/view.cpp:903-944, :938, :5673 (nexus decreases the offset); lib/studio/kit/include/pr/kit_theme.h:262-263 (radius 3 never applied); lib/studio/kit/src/kit_panel.cpp:13-91; lib/studio/kit/src/kit_input.cpp:263-283 (area and field boxes), :407, :458-462, :546 (placeholder text4), :1072 (caret text1); lib/layout/include/pr/layout_tree.h:283 (caret 1 px); lib/text_edit/src/text_edit.cpp:1074-1082 (blink 0.5/0.5); lib/ui/src/ui_text_edit.cpp:703-715 (no blink with reduced motion); lib/studio/kit/src/kit_theme.cpp:28 (textSelection); src/view.cpp:1829-1845 (frameless), :251-259 (oneLineArea), :4163-4174 (find field Md), :7272 (secret field Lg), :6944-6953 (prompt selection).

11.10: lib/studio/kit/src/kit_theme.cpp:25-55 (Studio Dark palette), :91-119 (type scale, tones, wrap), :201-202 (SystemUi, Monospace generics); lib/studio/kit/src/kit.cpp:115-121, :398-443 (tone to slot; wrap auto resolves to role's; overflow-wrap anywhere); lib/studio/kit/src/kit_menu.cpp:40 (scrim not a slot); lib/studio/kit/src/kit.cpp:133-139 (scrollbar slots); lib/font/backends/coretext/src/font_coretext.cpp:81-84, :107-117; lib/font/backends/directwrite/src/font_directwrite.cpp:129-132; lib/font/backends/fontconfig/src/font_fontconfig.cpp:33-36; lib/font/backends/android/src/font_android.cpp:92-95; src/view.cpp:9416-9509 (windowTheme: slots nexus sets, overrides last, every role set), :172-174 (role reuse), :891-893 (textStyle wrap Auto), :901 (kStatusTone AxisZ), :5632 (+N caption), :1599 (selected Strong vs Caption); src/window_app.cpp:857-873 (ui_palette slots and #RRGGBB[AA]); policy/rules/client/window.star:1045; policy/rules/config.json:700-703 (ui_fonts empty; no ui_palette shipped).

11.11: lib/app/src/app_display.cpp:26 (default 1); lib/app/backends/appkit/src/app_appkit_display.mm:78-79; lib/app/backends/uikit/src/app_uikit.mm:95-101; lib/app/backends/win32/src/app_win32_display.cpp:200-210, app_win32.h:97; lib/app/backends/android/src/app_android.cpp:221-224; lib/app/backends/appkit/src/app_appkit_window.mm:1290; lib/app/backends/uikit/src/app_uikit.mm:623; lib/app/backends/win32/src/app_win32_window.cpp:141-143; lib/app/backends/shared/src/app_shared_linux.cpp:248, x11/src/app_x11_window.cpp:187, wayland/src/app_wayland_window.cpp:79; src/view.cpp:5824 (prUiDisplay headroom).

11.12: lib/app/include/pr/app_input.h:203-211 (four modifier flags, no Meta flag), :18-41 (PrAppKey_Meta key); lib/app/backends/win32/src/app_win32_input.cpp:89-90, :240-253; lib/app/backends/shared/src/app_shared_xkb.cpp:189-195 (AltGr = Alt key; Super = Meta key), :395-412; lib/app/backends/appkit/src/app_appkit_input.mm:24-28; lib/app/backends/appkit/src/app_appkit.mm:55-68 (main menu installed); lib/app/backends/appkit/src/app_appkit_menu.mm:91-121, :208-238 (application menu items and key equivalents); src/key_forward_mac.mm:31-49, src/main.cpp:801-802 (nexus removes Command-H); lib/app/backends/appkit/src/app_appkit.mm:480-488 (quit request); lib/app/backends/appkit/src/app_appkit_input.mm:323-345 (RegisterEventHotKey); lib/app/backends/win32/src/app_win32_input.cpp:216-236, :782-795 (scan code to layout VK; 0 = NotSupported; MOD_NOREPEAT; NotAllowed); lib/app/include/pr/app_input.h:409-413; src/style.h:89-100 (Alt = Command on PC).

11.13: lib/app/include/pr/app_window.h:30-68 (roles, decoration, backdrop); lib/app/include/pr/app_application.h:28-38 (Accessory); lib/app/backends/appkit/src/app_appkit_window.mm:456, :465-500 (overlay panel: status level, all spaces, no shadow; normal: titled, closable, resizable, miniaturizable), :1375-1400 (HUD material); lib/app/backends/appkit/src/app_appkit.mm:16-20 (accessory policy); lib/app/backends/win32/src/app_win32_window.cpp:17-19 (WS_OVERLAPPEDWINDOW), :1520-1531 (overlay topmost toolwindow noactivate), :1545, :700-725 (Acrylic, fallback opaque); lib/app/backends/win32/src/app_win32.cpp:410-425 (accessory owned by message window); lib/app/backends/x11/src/app_x11_window.cpp:160-170 (skip taskbar/pager), :187-192 (transparent needs compositor; Blur is opaque), :715-730, :790-801 (override-redirect, utility, above); lib/app/backends/wayland/src/app_wayland_window.cpp:79-84, :495-520 (layer shell or undecorated fullscreen; Blur opaque); lib/studio/app/include/pr/studio_window.h:134-138, src/studio_window.cpp:609 (decoration System by default); src/main.cpp:301-303 (overlayBackdrop), :2305-2339 (roles, transparent, Accessory); policy/rules/config.json:675-676.

11.14: lib/studio/terminal/include/pr/terminal.h:76-77 (10000), :131, :191-193; lib/vterm/include/pr/vterm.h:139; src/terminals.cpp:204-213 (nexus passes default); lib/studio/terminal/src/terminal.cpp:1045-1108 (alt sends Escape off Mac; clipboard, prompt and link modifiers), :1465-1533 (Command translations, claimKeys), :1535-1556 (Shift-Page scroll), :1765-1778 (wheel rows), :630-635 (title or name); lib/vterm/src/vterm.cpp:1381-1392 (OSC 0/2 title); lib/vterm/src/vterm_parser.h:57-59 (32 MiB string limit); lib/app/include/pr/app_input.h:24-37 (Left..Insert covers Enter, Escape, Backspace, Delete, Tab).

11.15: src/ui_audio_prax.cpp:1-31 (Prax output on Windows only, WASAPI by name); src/ui_audio.cpp:79-85 (48000/2 asked, format read back); lib/audio/backends/windows/src/audio_windows.cpp:25 (20 ms buffer), :47 (Pro Audio), :111-139 (default device, float32 at requested format, shared, event callback, AUTOCONVERTPCM), :156 (format = requested).

11.12: prax@77764d7c lib/app/backends/appkit/src/app_appkit_window.mm:968-972 (repeat only for NSEventTypeKeyDown); prax@77764d7c/lib/app/CMakeLists.txt:191-195 and lib/app/backends/appkit/tests/test_app_appkit_window.mm; CMakeLists.txt:148 (pins 77764d7c).

## Dialog, modal, and v1.0.24–v1.0.35 revisions (commit ac4191e3)

- 0.2.5, 7.1, 11.5 (R229, 3 remaining toolkit dialogs): src/view.cpp:7932-7950 (`dialogCard`, `prKitDialog`); :7717 (`accountDialog`); :7203 (`secretDialog` vault pages); :8084 (`serverDialog`); :2023-2029 (`typedDialogStyle`); Load (`archivedDialog`) moved to `accountSelector` + `selectorModalCard` (#1045)
- 0.2.5, 7.10 (rounded modal): src/view.cpp:8008-8040 (`modalCard`, `prKitModal`, `selectorModalCard`); :7246-7262 (`askCard`); policy/rules/client/window.star:296-325 (`logout`, `archive_session`)
- 0.5.3, 3.1, 4.3.4 (R220 silent refusal in v1.0.35, #1041/#1064): src/window_app.cpp:1578-1595 (stderr log only; on-screen caption and `ui_text.policy_refused` removed)
- 1.4 (`ui_scroll` live, `help_keys` removed): policy/native/src/ui_layer.rs:21-33, :53 (`CLIENT_KEYS`); src/window_app.cpp:880, :967-1005 (`ui_scroll` FingerScroll tuning)
- 2.4 (`sign_in_title` not drawn; `signing out` in sync): src/view.cpp:7717-7767 (`account_title` heading on slot picker); src/frame_host.cpp:2023; src/sync/hub.cpp:3785, :3799
- 2.6, 7.17 (Load via `accountSelector`, #1045/#1052): policy/rules/config.json:105 (`message_card.visible_rows` 10), :564 (`load_title` `"Load Session"`), :698 (`ui_flags.selector_wrap` true); policy/rules/client/window.star:1106-1145; src/view.cpp:1519-1560, :8055-8068; src/frame_host.cpp:1732-1766, :3189-3213
- 2.10 (server transcript lines): src/server/supervisor.cpp:899, :905, :913
- 2.21, 7.14 (help shortcut removed, #1046): policy/rules/client/window.star:412 (Essentials lists `/help`), :426 (Conversation lists `/stop`); docs/ui-configuration.md:608; tests/window/test_help_overlay.cpp:1070-1120
- 4.3 (markdown gaps on v1.0.35): src/chat_markdown.cpp:75-78 (`PrMarkdownNodeKind_ThematicBreak` emits literal `"────"`), :175-188 (`parseChatMarkdown` lacks inline/block `$...$` / `$$...$$` math)
- 4.3.x (`afterTranscript` keeps pending/notices clear of knight rider bar, #1055): src/view.cpp:5493-5558, :5791-5792
- 5.6, 5.7, 10.x (`Command-Enter` queue/full_send #1063, `PromptCommands` #1056, `paste_link_plain` #1048): policy/rules/client/window.star:1313-1348 (`take_queue`, `full_send`); src/view.cpp:5953-5957 (`PromptCommands`), :9761-9775 (`plainPastedLink`); policy/rules/config.json:697 (`ui_flags.paste_link_plain` true)
- 6.x, 7.x (`joined_shape` unified menus #1025+, `sessionMenu` `Command-Enter`/`Command-Escape` #1049, first-frame `switchSession` #1047, `Command-N` `"Let's begin"` #1011): src/joined_shape.h; policy/rules/client/window.star:254-260; src/view.cpp:10045-10290, :1413; src/frame_host.cpp:2423-2438; policy/rules/config.json:562
- 7.3 (dismissal): src/view.cpp:10505-10522 (`dismissModal` kinds)
- 7.8 (vault pages): src/view.cpp:7181-7238 (`dialogCard` :7203; name buttons :7226; reveal button :7236-7237)
- 7.9 (server dialog): src/view.cpp:8070-8127
- 7.11, 7.19 (selection dialog, wheel/cap): src/view.cpp:1519-1560 (`selectorModalCard`, `accountSelector`)
- 7.12 (accounts list): src/view.cpp:7716-7799 (`prKitMenu` :7774, `dialog_text_em` :7784, accept cue :7796)
- 7.15 (`dialog_text_em` readers): src/view.cpp:7784
- 7.16 (`session_menu_passes`): policy/rules/client/window.star:803, :1257
- 10.15 (`/select` removed #1060, `/update` added #1061/#1062): policy/rules/client/window.star:110, :180-215, :414; policy/rules/server/conversation.star:179-195
- 11 (toolkit pin): CMakeLists.txt:144-148 (`prax` `77764d7c`)
- 11.4 (buttons in modals): src/view.cpp:7226, :7236 (vault buttons)

## R240–R247 revisions (v1.0.38 & v2 adoption)

- 7.7, 7.8, 10.12 (R240/R241 secrets dialog & AI vault prompt): `app/window/secret_dialog.{h,cpp}`, `app/window/widget_renderer.{h,cpp}`, `app/window/window_shell.{h,cpp}` (`2a302bb5`, PR #1108)
- 3.7, 7.16, 10.17 (R242 `nexus_session_open` background visible secondary session): `app/window/chrome.{h,cpp}`, `app/window/window_shell.{h,cpp}` (`2a302bb5`, PR #1108)
- 4.3.1, 10.15 (R243 slash command seals visible `growing` text first): `docs/ui-spec/04-transcript.md`, `docs/ui-spec/10-keys-behaviour-b.md`
- 2.9, 4.5.2, 10.15 (R244 Antigravity `/usage` Cloud Code / G1 quota + `SessionMeter`): `app/drivers/meter.{h,cpp}`, `drivers/rpc/nexus_rpc/antigravity_account.py`
- 2.9, 3.13, 5.2, 6.2, 6.4, 6.10, 10.15 (R245/R246 Knight Rider `<= 2/3` (`66.666667%`) width matching AI text + grey `+N` `CaptionBubble` overflow pill + `> 50%` person-bubble non-overlap): `policy/rules/config.json`, `src/view.cpp`, `docs/ui-spec/06-knight-rider-bar.md`, `scripts/views/ui_dsl.star`, `scripts/sprint/dashboard.star`
- 0.2.4, 4.3.9, 6.3 (R247 immediate `"Out of credits"` clearance & blue Knight Rider recovery on live `Text`/`Tool`/`ChildAgents` turn progress): `src/server/supervisor.cpp`, `models/OutOfCredits.tla`, `tests/server/credits_walk.cpp`, `drivers/rpc/nexus_rpc/backends.py`

## R248–R251 revisions (v1.0.38–v1.0.39 & v2 adoption)

- 5.3, 5.4, 5.7, 7.3, 7.16 (R248 prompt caret & selection suppressed under menus/popups): `src/view.cpp`, `tests/window/test_popups.cpp`, `app/window/`, `scripts/views/`
- 4.3.1 (R249 silent empty-output Antigravity turns & whitespace-only reply filtering): `drivers/rpc/nexus_rpc/backends.py`, `driver.py`, `src/server/supervisor.cpp`, `app/drivers/`, `app/window/`
- 5.8 (R250 FIFO Antigravity `session/prompt` steer serialization): `drivers/rpc/nexus_rpc/driver.py`, `backends.py`, `models/TurnStop.tla`, `app/drivers/`
- 6.4 (R251 Antigravity sub-agent `conversationId`, `Action="kill"`, `Action="list"`, and `send_message` tracking): `drivers/rpc/nexus_rpc/backends.py`, `models/RpcChildAgents.tla`, `app/drivers/adapters.{h,cpp}`, `app/drivers/models/AppDrivers.tla`

## R252–R256 & v1.0.39–v1.0.42 revisions (`297041ab`)

- 5.8 (R252 Antigravity parent tool steer hold, subagent MCP preempt isolation, and steered image attachments): `drivers/rpc/nexus_rpc/driver.py`, `drivers/rpc/nexus_rpc/backends.py`, `models/TurnStop.tla`, `models/witnesses/WTurnSteerDuringTool.cfg` (`24b480cb`)
- 4.3.9, 6.3 (R253 Antigravity AI overage credits in ACP mode & clearing stale `Out` verdicts): `drivers/rpc/nexus_rpc/antigravity_account.py`, `src/sync/hub.cpp`, `tests/sync/credit_checks_test.cpp` (`63e052dd`)
- 0.2.3, 4.6, 4.7, 4.11 (R254 `hide_mode.peer_talk` default `"show"` keeping AI prose visible in peer turns under Command-H): `policy/rules/config.json`, `src/window_app.h`, `src/peer_talk.h`, `src/sync/hub.cpp`, `src/sync/sessions.h`, `drivers/rpc/nexus_rpc/tools.json`, `docs/peer-talk.md`, `app/window/transcript.{h,cpp}`, `scripts/views/` (`8e89e925`)
- 4.3.1 (R255 `text-end` at Grok and Antigravity ACP step boundaries): `drivers/rpc/nexus_rpc/backends.py`, `drivers/rpc/nexus_rpc/driver.py`, `drivers/rpc/test_driver.py` (`7d701c36`)
- 6.4, 10.15 (R256 Muse `subagent_spawn` default `muse-spark-1.3` `medium` / `wonder` `muse-wonder-1.0` `high`, plus `kMaxChildAgents = 4096` Knight Rider ceiling): `drivers/rpc/nexus_rpc/muse_account.py`, `app/sync/session_cursor.{h,cpp}`, `app/window/transcript.{h,cpp}`, `scripts/views/ui_dsl.star`, `scripts/sprint/dashboard.star` (`d52bf581`, `1af57706`)

## R257–R259 & v1.0.43 revisions (`1709b11f`)

- 0.2.4, 4.3.9, 6.3, 6.11, 7.3 (R257 Frame-1 blue working cursor on prompt from Out of credits, `CursorState::CreditsCheck` retirement, & sibling-session recovery): `src/cursor.{h,cpp}`, `src/frame_host.cpp`, `src/view.cpp`, `src/sync/client.{h,cpp}`, `src/sync/hub.{h,cpp}`, `src/server/credits.h`, `src/server/supervisor.{h,cpp}`, `src/server/drivers.{h,cpp}`, `src/server/server.cpp`, `models/OutOfCredits.tla`, `models/witnesses/WCreditsTrying.tla`, `tests/window/test_frame_host.cpp`, `app/window/`, `scripts/views/` (`7bbd9d29`)
- 4.3.1, 4.6, 8.8 (R258 adjacent AI reply spacing in both hide modes & cross-mode height backfill for `0.00 px` Command-H stability): `src/view.{h,cpp}`, `docs/policy.md`, `tests/window/test_input.cpp`, `app/window/transcript.{h,cpp}`, `scripts/views/ui_dsl.star` (`bf4c8464`)
- 6.4, 10.15 (R259 settle unfinished Muse `recoveryPending` sub-agents via `.session.lock` + `subagent.control.status_updated` before `session/resume`, `re-f1cfac82`): `drivers/rpc/nexus_rpc/muse_account.py`, `drivers/rpc/nexus_rpc/backends.py`, `drivers/rpc/nexus_rpc/driver.py`, `drivers/rpc/test_muse_account.py`, `docs/rough-edges-fixed.txt` (`b5fd88ea`)

## R260–R263 & v1.0.44 revisions (`82daf295`)

- 6.4, 10.15 (R260 `kDefaultMaxSubagents = 1024`, `MUSE_MOST_CAPACITY = 64` clamp, `scannerFit` `100` / `1025` checks): `src/accounts/registry.{h,cpp}`, `src/sync/friend_notes.h`, `src/server/home.{h,cpp}`, `drivers/claude/src/subagents.ts`, `drivers/rpc/nexus_rpc/{driver.py,subagent_limit.py}`, `tests/window/scanner_glow_test.cpp`, `docs/{accounts,driver-protocol}.md`, `AGENTS.md`, `app/sync/session_cursor.h`, `scripts/views/ui_dsl.star`, `scripts/sprint/dashboard.star` (`d25197c2`, `3a58c5ee`, `d0cbabd9`)
- 0.2.4, 4.3.9, 6.3, 6.11 (R261 passive waits `Hub::setWaiting` / `waiting_` vs `supActivity`, `Supervisor::activity` `!credits_.out()` hold guard, `Hub::setActivity` `Idle` agent normalization): `src/sync/hub.{h,cpp}`, `src/server/supervisor.cpp`, `src/server/drivers.cpp`, `tests/server/{notes_test,supervisor_test}.cpp`, `tests/sync/credit_checks_test.cpp`, `app/sync/{session_cursor.{h,cpp},models/AppSyncCursor.tla,models/AppSyncCursorTrace.tla,models/witnesses/WAppSyncCursorPassiveOutStaysBlue.cfg}`, `app/window/window_shell.{h,cpp}`, `scripts/views/ui_dsl.star` (`453d6804`, `3a58c5ee`, `ce269fe7`, `d0cbabd9`)
- 4.5.4, 6.4, 10.15 (R262 Antigravity & Muse `/agents` child `(model, effort)` reporting, ACP/Muse `default_efforts` catalog persistence, `Hub::applyMessage` resolution, `childCounts_[id]` & `kMaxChildLabels = 1024`): `drivers/rpc/nexus_rpc/{backends.py,catalog.py,driver.py,muse_account.py,refresh_catalog.py}`, `drivers/claude/src/driver.ts`, `src/driver/protocol.h`, `src/sync/hub.{h,cpp}`, `docs/{driver-protocol,policy}.md`, `app/sync/session_cursor.{h,cpp}`, `app/window/{transcript.{h,cpp},window_shell.{h,cpp}}`, `scripts/views/ui_dsl.star` (`78d29433`, `3a58c5ee`, `ce269fe7`, `d0cbabd9`)
- 4.3.9, 4.5.4, 6.3, 6.4 (R263 `CreditsBook` `<dir>/credits` carry-over across `Drivers::adopt`, `Supervisor::adopt`, & `/clear` cold starts; `AntigravityAgents.park()` & `muse_prompt` `parent_model` fallback): `src/server/{drivers.cpp,supervisor.cpp}`, `drivers/rpc/nexus_rpc/{backends.py,driver.py}`, `tests/server/notes_test.cpp`, `drivers/rpc/test_driver.py`, `app/sync/session_cursor.{h,cpp}`, `app/window/window_shell.{h,cpp}` (`3255fe7d`, `3a58c5ee`, `ce269fe7`)
- 0.2.4, 6.3 (R261, R263 passive waits yield to Out of credits; credits book on cold start and swap adoption): `src/sync/hub.{h,cpp}`, `src/server/drivers.cpp`, `src/server/supervisor.cpp` (`453d6804`, `3255fe7d`, PR #1126); v2 `app/sync/session_cursor.{h,cpp}`, `app/drivers/sessions.cpp` (`apply_credits_book_if_idle`), `app/sync/models/AppSyncCursor.tla`, `scripts/views/ui_dsl.star`
- 4.5.4, 6.4 (R260, R262 1024 sub-agents and child labels, `/agents` models and efforts for Antigravity and Muse): `src/accounts/registry.h`, `src/driver/protocol.h`, `src/sync/hub.cpp`, `drivers/rpc/nexus_rpc/{backends,catalog,subagent_limit}.py` (`d25197c2`, `78d29433`, PR #1126); v2 `app/drivers/wall_spec.{h,cpp}`, `app/drivers/adapters.cpp`, `app/drivers/protocol.h`, `app/sync/session_cursor.h`, `app/window/transcript.h`, `scripts/views/ui_dsl.star`

## R264–R267 & v1.0.46–v1.0.52 revisions (`5d4ac122`)

- 2.9 (R264 Antigravity low AI credit balance sentence): `drivers/rpc/nexus_rpc/backends.py`, `drivers/rpc/test_quota_cases.py`, `tests/driver/quota_cases.json` (`c54443d1`, `a7842d5d`, PR #1130)
- 2.9, 5.8 (R265 delivery notices and correction order at turn boundaries): `src/server/supervisor.{h,cpp}`, `src/server/drivers.cpp`, `src/server/swap_record.cpp`, `src/driver/protocol.{h,cpp}`, `drivers/rpc/nexus_rpc/{driver,backends}.py`, `drivers/claude/src/driver.ts`, `models/TurnStop.tla`, `models/TakeQueue.tla` (`754a0274`, `2cec4c79`, `50e97a04`, PR #1131)
- 2.12, 7.8 (R266 API key trim): `src/frame_host.cpp` (`e102779c`, PR #1132)
- 3.7, 7.16, 10.10, 10.17 (R267 only the person creates sessions): `drivers/claude/src/driver.ts`, `drivers/rpc/nexus_rpc/{driver,project_tools}.py`, `src/driver/protocol.{h,cpp}`, `src/server/drivers.{h,cpp}`, `src/sync/hub.{h,cpp}` (`27dbf9ef`, `a5fdaf04`, PR #1136)

