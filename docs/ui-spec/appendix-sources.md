# Appendix: sources

Sections later revised cite v1.0.23 (tag v1.0.23, commit db859191) in the "v1.0.23" block at the end of their part; the rest cite v1.0.19 (tag v1.0.19, commit 8ed00239). Evidence for each section of the body, keyed by section number. Paths are relative to the repository unless they name prax (the toolkit, pinned at c99549fe in v1.0.19 and 77764d7c in v1.0.23).

## 00 Principles

## Sources for 00-principles.md

nexus paths are v1.0.19 (`git show v1.0.19:<path>`) unless marked `@main` (origin/main). Prax paths are the Prax tree
v1.0.19 links (c99549fe).

### 0.1 Purpose
- policy/rules/config.json, policy/rules/client.star, policy/rules/client/window.star, policy/rules/client/accounts.star (the shipped policy)

### 0.2.1 Input reacts in the same frame and never waits
- prax lib/studio/app/src/studio_window.cpp:479 (up to 4 rounds a frame), :561-565 (FrameHost::event first)
- prax lib/ui/src/ui.cpp:2360-2362, :2943-2972 (a routed key sets `transitioned`; settle round); lib/ui/include/pr/ui.h:125-131
- src/frame_host.cpp:2467-2570 (`FrameHost::event`: modal Escape, session menu, holds)
- src/view.cpp:5737-5935 (`promptKey`); :5771 (`policy::messagePlan`); :5782 (`sounds.nudge`); :5885 (`sounds.hold`); :5897 (`sounds.send`)
- src/frame_host.cpp:1044-1054 (`FrameHost::cursorShown`, pressed look); :676-688 (sending gives way silently)
- src/frame_host.cpp:100 (`keepComposers`, writer thread)
- src/window_app.cpp:1270-1276; policy/rules/client/window.star:948 (`draft_commands_only`); docs/policy.md:239-243
- src/frame_host.cpp:1919-1934; src/sync/tab_sessions.cpp:19 (Command-N waits for the server's state)
- @main: `Mirror::awaitNewShown`, `FrameHost::sendAfterCreate` (#996)

### 0.2.2 Nothing the person made is lost
- src/tab_order.h:343-380 (`ComposerKeeper`, `loadKeptDrafts`); src/frame_host.cpp:100
- src/sync/mirror.h:121 (`Mirror::drafts_`); src/sync/mirror.cpp:94-101 (`swapDraft`), :193 (held stays on session switch)
- AGENTS.md:20 (design principle 6, one chance); AGENTS.md:201 (Enter under Disconnected)

### 0.2.3 Quiet by default
- src/sync/hub.cpp:1761 (goal not set), :2998, :3084 (could not sign in), :4357 (server started again)
- src/sync/hub.cpp:2038 (`Responder::settingChanged`, `/model` to the log)
- src/server/supervisor.cpp:555-557 (broken session shows Busy while recovery is owed)
- src/frame_host.cpp:2525-2535 (the next key clears `View::problem`)
- AGENTS.md@main:141 (`noAttentionDotOnTabs`)

### 0.2.4 Grey means stopped
- src/cursor.cpp:8-9 (`cursorLook`: Idle alone is the grey cell)
- src/view.cpp:810 (`scannerLamp` off = `prompt_style.fill`); :925-942 (Lost outline); src/cursor.h:36 (`kLostOutlinePoints`)
- src/view.cpp:763-771 (cursor colours: working, lost, down breathing); :7288-7289 (session menu light: tab ink, cursor colours)

### 0.2.5 Every modal is one rounded thing, centred on the whole window
- src/view.cpp:8081 (`centreOverWholeWindow`); :1397-1435 (`modalOutline`); :551-556 (`message_card.radius`)
- src/view.h:355-357 (`kPopupKinds`); :1038-1039 (`kModalKinds`); view.h@main:1077-1078 (`modal`)
- src/view.cpp:9595, :9599-9622 (`dismissModal`, `sounds.cancel`); src/frame_host.cpp:2542-2559
- src/view.cpp:1955-1961 (`typedDialogStyle`, no corner); :7412-7425 (logout confirm, own C++)
- prax lib/studio/kit/src/kit_menu.cpp:850-855, :879-882 (focus to the header close button; Enter closes)
- @main: window.star `_modals`, `_MODAL_DEFAULTS`, `modalCard`, `dialogCard`, `roundPopups` (#996)

### 0.2.6 No square edges
- src/view.cpp:565-569 (`transcript_style.radius`), :609-615 (`prompt_style.radius`), :793, :836, :6094 (`caret_radius`), :2038 (`tab_style.selected_radius`), :1545 (`message_card.selected_radius`), :7194 (`account_menu.radius`), :3493 (`code_radius`), :3506 (quote bar), :1626 (`attachmentCorner`)
- src/view.cpp:7200-7222 (`placeRow`, no corner); :7253-7261, :7341-7352 (menus); :7253-7255 (menu separate from tab)
- src/view.cpp:541, :5176-5180 (panel corners squared on overflow); :3826-3840 (table cells); :1875-1885 (`accountDropdown`)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (`kPrKitRadius` unused); lib/studio/kit/src/kit.cpp:326-334
- prax lib/layout/src/layout_paint.cpp:2478-2484 (highlights square); src/view.cpp:3998-4000, :6436-6439

### 0.2.7 Launch shows nothing until the hotkey
- models/Overlay.tla:55 (`Init`, hidden); src/main.cpp:2255 (fonts load while nothing shows)
- AGENTS.md:86-87, :92-96
- policy/rules/config.json:108-111 (`overlay_hotkey`)

### 0.2.8 No focus steal
- src/main.cpp:966 (`protectOverlayFocus`); policy/rules/config.json:613 (`ui_flags.protect_overlay_focus`)
- AGENTS.md:88

### 0.2.9 Sounds only on real events
- src/view.cpp:5782, :5885, :5897 (`view.chirp` on the key's path)
- src/frame_host.cpp:2549-2550 (Escape repeats play nothing)
- src/session_menu.h:151-154 (clamp); src/view.cpp:9344-9347 (step cue every step; cancel on Escape)

### 0.2.10 A held key that creates never repeats
- policy/rules/client/window.star:1085-1086 (`repeating_keys`); src/view.cpp:7091
- tests/window/test_input.cpp:1028-1031

### 0.2.11 Never ship half a feature
- policy/rules/client/window.star:655-665 (`_WINDOW_KEYS`), :662 (Command-N)
- src/view.cpp:9351-9373 (session menu opens by click only)
- AGENTS.md:109, :111 (Command-T, Command-W)

### 0.2.12 Everything keyboard navigable, first
- src/style.h:92-101; src/window_app.cpp:27-51 (Command / Alt chords)
- policy/rules/client/window.star:288-298 (`_ui_keys`, mac mode copy/paste); src/edit_keys.h:64-94 (mac mode rewrites, Control dropped, copy selection)
- prax lib/text_edit/src/text_edit_command.cpp:205-224 (Control+letter as Command on macOS)
- prax terminal.cpp:1054-1100, :1537-1560 (terminal clipboard, scrollback, prompt keys)
- policy/rules/client/window.star:1014-1020, window.star@main:568-570 (Control-Up/Down)
- policy/rules/client/window.star:986-990 (model/effort repeat steps); src/view.cpp:9664-9669 (help key while open)
- policy/rules/client/window.star:645 (`output_selection_keys`); AGENTS.md:106, :249
- src/chat_selection.cpp:254-287 (drag select, link click); src/view.cpp:1986-2006 (Details); :3852 (table cell quote); :8796-8801 (iOS Change server); :1745-1758, :1112-1116 (microphones)
- src/view.cpp, src/account_picker.h (no list filter)

### 0.2.13 Escape backs out one context
- src/frame_host.cpp:2542-2550 (`dismissModal`); AGENTS.md:89, :118, :332

### 0.2.14 Short fixed text, nothing around the prompt
- policy/rules/config.json (`ui_text`, `words`, `driver_messages`; `close_session.ask`)
- AGENTS.md:121, :410, :434

### 0.2.15 The form factor decides, never the operating system
- src/device_facts.h:16 (`DeviceFacts`, `systemShowsClock`); src/view.h:472 (`View::idiom`)

### 0.2.16 The server decides; the window is a portal
- AGENTS.md:57-58, :102, :196 (`View::serverCursor`)

### 0.3 The AI vs human colour scheme
- policy/rules/config.json:95, :97-98 (`message_card.email_ink`, `.fill`); window.star:917 (fallback)
- policy/rules/config.json:237, :291-312 (`command_ink`, `tool_inks`); :255-256 (`message_inks`); :443-448 (`cursor_working_*`, `cursor_idle_*`)
- src/view.cpp:811 (`scanner_ink` falls back to `tab_style.selected_fill`); :913 (held outline); :1413 (modal outline lamp); :938 (Lost stroke)
- src/cursor.h:15 (stale "steady dark blue")
- commit cbae2329 (app icon)

### 0.4 Why Starlark for the UI
- docs/ui-configuration.md:7-28, :38-64; docs/policy.md:4, :14-16, :239-243, :500
- AGENTS.md:30-33, :37, :173

### 0.5.1 Everything is data; code holds only the default
- cmake/ui_defaults.cmake (generated fallbacks); docs/roadmap.sexp:752, :1049 (`look-settings-sweep`)

### 0.5.2 A change is live at once, by asking an AI
- policy/native/src/lib.rs:392-428, :549-577, :584-594 (reader thread, compile, `refresh`)
- src/view.cpp:7787; src/window_app.cpp:1281 (`host.refresh()` in the build)
- docs/ui-configuration.md:30-32 (launch-only settings), :66-69 (`nexus_ui` MCP tool to build)

### 0.5.3 The person's layer sits over the shipped defaults
- policy/native/src/ui_layer.rs:5-6; AGENTS.md:14-15; AGENTS.md@main:51-55 (#998)

### 0.5.4 What is locked, and what is only a default
- policy/native/src/ui_layer.rs:39-56 (`LOCKED`); AGENTS.md:141, :178; commit 4753809c

### 0.5.5 All UI is declared in Starlark over standard C++ builders
- policy/rules/client/window.star:167 (`_COMMANDS`), :467-566 (help rows)

### v1.0.23 (tag v1.0.23, commit db859191)
- 0.2.17, 4.2 (output state per session, R216/R224, #1029): src/view.h:915-926 (`SessionOutput`, `sessionOutputs`, `outputSession`); src/view.cpp:2313-2358 (`Builder::followSession`), :5289 (called per frame)
- 0.2.17, 5.5 (held and sending bubbles per session, #1029): src/sync/mirror.cpp:141-173 (`swapHeld`, `heldOf`, `restoreHeld`); src/sync/mirror.h:188, :231, :253; src/view.h:584-598 (`OutgoingBubble::session`, `showsOutgoing`); src/view.cpp:5292, :5571; src/frame_host.cpp:603, :620, :1032 (a send that did not go back into its session's held bubble)

## 01 Customizing

## 01 Sources (v1.0.19 unless marked @main)

### 1.0 Introduction
- docs/ui-configuration.md:4-5 (no settings screen; ask your AI)
- policy/native/src/ui_layer.rs:5-6 (customize by talking to AIs, live)

### 1.1 The layers
- policy/native/src/lib.rs:24 (SHIPPED_CONFIG, packaged rules), build.rs (embedded modules)
- policy/native/src/ui_layer.rs:14-16 (LAYER_FILE, HISTORY_FILE, LAYER_VERSION), :104-110 (layer format)
- policy/native/src/ui_layer.rs:113-127 (merge)
- policy/native/src/lib.rs:468-494 (compile_inputs: bundle, nova-friends.json into config.nova_ais, layer merge)
- src/main.cpp:1826 (bundle path); src/main_ios.cpp:542; src/main_android.cpp:721
- src/client_home.h:1-4 (client home)
- docs/policy.md:47-48, :57-69 (bundle stays across builds)
- docs/roadmap.sexp:1048 (layer in git: to build)

### 1.2 Which path
- AGENTS.md:44-49 (owner's requests are vanilla changes, by pull request)
- docs/policy.md "Customizing nexus in your fork"
- src/window_app.cpp:68-160 (window commands)
- src/ui_tool.cpp:28-29 (whose words count)

### 1.3 The tools
- docs/ui-configuration.md:45-46, :68-71; docs/roadmap.sexp:1047-1048 (t-nexus-ui-tool, :todo)
- src/launch_mode.cpp:53-54; src/nexus_main.cpp:45-50; src/launch_mode.h:17-19; docs/builds.md:29-38
- src/ui_tool.cpp:20-56 (help), :82-83 (value parse), :95-106 (UTC time), :108-111, :115-154 (verbs), :150-153 (exits)
- policy/native/src/ui_layer.rs:57-71 (key form, 8 parts), :133-152 (unset), :181-193, :216-265 (plan), :250-259 (history entry), :269-297 (show)
- policy/native/src/lib.rs:734-777 (set/unset/undo flow)
- src/ui_layer.cpp:23-31 (validator check); src/window_app.cpp:1431-1458 (windowPolicyProblem, three cases :1436-1440)
- policy/native/Cargo.toml:18 (sorted JSON keys)
- policy/native/src/main.rs:10-67, :69-123 (nexus-policy verbs and checks); policy/native/src/lib.rs:21, :247-315
- docs/policy.md:20-21 (nexus-policy built beside the window)
- docs/policy.md:370-374; src/policy/host.cpp wallFloor (walled AI cannot write ~/.nexus)

### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-34 (CLIENT_KEYS), :393-414 (unit test keeps it whole), :63-69 (server key refusal)
- origin/main:policy/native/src/ui_layer.rs:25,29 @main (modals, session_menu_passes)
- policy/rules/client/window.star:677 (window_keys default), :655-665 (_WINDOW_KEYS)
- docs/policy.md:31-36 (server policy)

### 1.5 What is refused
- policy/native/src/ui_layer.rs:59-62, :63-69, :203-209, :230, :237
- src/ui_layer.cpp:27-29; policy/native/src/lib.rs:760-762 (wrapper)
- src/window_app.cpp:27-51 (chords), :68-160 (commands), :358-372 (transcript_style), :614-634 (sounds), :660-695, :695-711 (ui_palette), :820-836 (cross-checks), :841-861, :870-893 (prompt_style), :965-1000, :981 (caret_motion), :986 (generic reason)
- cmake/ui_defaults.cmake; nexus_ui_defaults.inc (generated key list)
- policy/rules/client/window.star:667-681 (unknown window_keys action dropped)
- policy/native/src/lib.rs:488-491 (layer merged with no check)

### 1.6 Going live, and refusals
- policy/native/src/lib.rs:549-577 (reader, 250 ms at :551), :392-428 (no recompile), :584-594 (refresh); src/window_app.cpp:1281; src/view.cpp:7787
- src/main.cpp:2279-2299; docs/ui-configuration.md:32-35 (read at launch)
- src/window_app.cpp:1350-1358 (refusal log line), :1379-1418 (packaged fallback); src/window_app.h:326-329
- policy/native/src/lib.rs:543, :569-573 (compile log lines); src/main.cpp:1827-1831 (bundle differs)
- src/platform.h:27-31 (Windows log)
- @main: policy/rules/config.json:574 (ui_text.policy_refused); policy/native/src/main.rs:116-142 (verdict wait); PR #998 28b59f37

### 1.7 Undo and history
- policy/native/src/ui_layer.rs:181-193, :236-245
- docs/policy.md:44-45, :53-54 (bundle rollback)

### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:36-54 (LOCKED), :74-88, :226-228, :356-359
- AGENTS.md:77-79, :141-175, :190

### 1.9 Worked examples
- policy/rules/config.json:127 (prompt_style.fill); policy/rules/client/window.star:26-42, :925; src/window_app.cpp:872
- src/view.cpp:810, :939, :1724, :7040-7052 (prompt fill reuse)
- policy/rules/client/window.star:464, :655-673, :677, :1056; src/window_app.cpp:31, :123-126 (replace_draft)
- src/view.cpp:7546-7548 (sounds.tab); policy/rules/config.json:134, :207-212; window.star:81, :905, :1098-1099
- src/ui_audio.cpp:27; src/ui_audio_cue.h:5; src/window_app.cpp:626 (gain range)

### 1.10 Fixed values
- see 01-fixed.tsv

### v1.0.23 (tag v1.0.23, commit db859191)
#### 1.1 The layers
- src/server/server.cpp:780-794 (nexus_ui place: $HOME/.nexus/client and the host name)
- docs/ui-configuration.md:82-84 (relay to another machine: still to build)
#### 1.2 Which path
- policy/native/src/ui_layer.rs:18-34 (CLIENT_KEYS: server keys not here), :63-69 (refusal text)
- AGENTS.md:42-49 (vanilla changes by pull request; nexus-policy apply previews)
#### 1.3 The tools
- drivers/rpc/nexus_rpc/tools.json:1119-1152 (nexus_ui description and schema: action enum, key 256, value 16384, who 256)
- drivers/claude/src/house.ts:17-21 (limits), :335-351 (uiFields: unknown field, unknown action), :355-360 (receipt or error as the tool answer), :375-394 (offered when the server names "ui")
- drivers/claude/src/driver.ts:851-859 (no ui offered; not live)
- drivers/rpc/nexus_rpc/house_tool.py:310-326 (same shape checks); drivers/rpc/nexus_rpc/driver.py:1471 (features "ui")
- src/server/drivers.cpp:2426-2437 (house line action "ui"; the server names the AI)
- src/server/ui_call.h:1-8, :29-34; src/server/ui_call.cpp:45-103 (server refusals, request, receipt "The window on <machine> (<dir>): ", refusal "nexus_ui refused on ...")
- src/nexus_main.cpp:24-27; src/launch_mode.h:41-47 (only a program with the window answers; no command)
- policy/native/src/lib.rs:809-858 (ui_call: show, history, set/unset/undo, validate, write layer then history), :863-885 (answer JSON or {"ok":false,"why"})
- src/ui_layer.cpp:23-38 (window validator check; "the policy did not compile")
- policy/native/src/ui_layer.rs:203-213 (who required, "the shipped default"), :216-265 (plan, entry, text), :267-297 (show)
- policy/native/Cargo.toml:18 (serde_json without preserve_order: sorted keys)
- AGENTS.md:56-69 (the way in; recovery by undo or deleting the layer file)
#### 1.4 What the layer can hold
- policy/native/src/ui_layer.rs:21-34 (CLIENT_KEYS incl. modals :25, session_menu_passes :29)
- policy/rules/client/window.star, client.star, client/accounts.star: config.get defaults for the 26 whole-map keys (modals, session_menu_passes added)
#### 1.6 Going live, and refusals
- src/window_app.cpp:1538-1563 (verdict, refusal, log line); src/view.cpp:8258-8263 (on-screen line, v1.0.23 only); src/window_app.h:395-399
- policy/native/src/main.rs:117-140 (nexus-policy apply verdict texts)
- policy/rules/config.json:584 (ui_text.policy_refused)
#### 1.7 Undo and history
- policy/native/src/ui_layer.rs:180-193 (in_effect stack), :236-245 (undo; locked check :240-242)
#### 1.8 The owner's rules
- policy/native/src/ui_layer.rs:39-54 (LOCKED, 14 keys and rule texts), :74-88 (locked and parent refusal texts), :226-228, :240-242
- AGENTS.md:98 (owner's decisions heading), :170 ("Prompts and sending (LOCKED ...)")
#### 1.9 Worked examples
- policy/rules/config.json: prompt_style.fill "#272728"; sounds.tab "select"; sounds.select {from_hz 710, to_hz 510, duration_ms 42, gain 0.07}
- policy/rules/client/window.star:766-790 (_WINDOW_KEYS, 20 entries), :805-811 (window_keys actions), :1160-1161 (archived_sessions)
- src/window_app.cpp:738-746 (a cue named by string; an object replaces it), :373-380 (missing fields keep defaults); src/ui_audio_cue.h:25-26 (Chirp defaults 440 Hz, 50 ms, gain 0)
- src/view.cpp:7805 (tab switch plays sounds.tab)
- src/window_app.cpp:1145, :1150 (caret_motion reason; the generic reason)
#### 1.10 Fixed values
- drivers/claude/src/house.ts:19-21 (field limits)
- src/server/server.cpp:783-785 (place)

## 02 Words

## Sources for 02-words.md (v1.0.19 unless marked origin/main)

### 2.1 How words reach the window
- policy/rules/client/window.star:909 (ui_text passed through); src/window_app.cpp:714 (window reads it)
- src/ui_settings.h:30 (struct UiText, compiled fallback); cmake/ui_defaults.cmake (generated from config.json)
- src/ui_settings.h:69 (uiFormat, one pass); window.star:921 and src/window_app.cpp:973 (account_auto_label)
- src/frame_host.cpp:2525-2535 (problem line cleared by the next key)

### 2.2 Sign-in
- src/view.cpp:7390 (sign_in_title); :1588, :1598 (sign_in_action, sign_in_hint)
- src/frame_host.cpp:429-458 (why a page did not open, in order); :841-842 (code ask card)
- src/frame_host.cpp:259, :263-267, :289, :303, :480-483, :520, :565, :666-670, :1083-1123, :1270-1313, :1398
- src/signin_gate.cpp:43, :97, :112, :187, :195, :206, :234
- origin/main src/frame_host.cpp:1507 (Retry /account)

### 2.3 Lock
- src/client_lock.cpp:60 (title), :69-73 (detail), :78-85 (line by reason)
- src/lock_mac.mm:49, :58, :67; src/lock_win.cpp:56, :64, :73, :85, :94; src/lock_linux.cpp:14, :18; src/lock_ios.mm:38-40, :51, :60

### 2.4 Accounts
- src/view.cpp:7323-7370, :7390, :7431-7441 (dialog rows, title, lines); :9241-9254 (problem lines); :7954, :7959 (/select)
- accounts.star:36 (signed-out card's first row); src/account_menu.h:33, :65, :102; src/account_picker.h:49
- src/frame_host.cpp:1614-1628 (caption); src/view.cpp:2050 (caption only with centered_account_menu false)
- src/view.cpp:7412-7426 (logout dialog); :5810, :5817, :9262 (connect_sign_out, enable_sign_out)
- src/frame_host.cpp:1432-1449, :1734-1758
- origin/main window.star `_modals` (logout title from sign_out_title; archive_session); origin/main config.json (log out words)
- window.star:872-894 (limit panel)

### 2.5 Model and effort
- src/view.cpp:9288-9293 (touch menu rows); window.star:974-979 (picker words)

### 2.6 Sessions
- src/sync/tab_sessions.cpp:17-21, :34-52, :58; src/sync/hub.h:174; src/frame_host.cpp:1940
- window.star:1104-1110 (/close), :216-218 (_CLOSE_SESSION copy)
- origin/main config.json session_unnamed, session_new_prompt; origin/main src/frame_host.cpp:1120-1123, :1637; src/view.cpp:8253
- origin/main window.star:73 (/name row); conversation.star:94 (/name on main)

### 2.7 Prompt and sending
- src/view.cpp:5773, :5838, :5881, :9013, :9028, :9055; src/view.h:1051
- src/frame_host.cpp:614-620, :1017, :1660, :1709, :1780; src/sync/client.cpp:76

### 2.8 Attachments
- src/view.cpp:1729, :1735; src/main.cpp:467, :473, :536-641, :648
- src/frame_host.cpp:1770, :1808, :1854, :1862, :1873, :2156, :2163, :2167, :2200, :2723-2724

### 2.9 Transcript notices and answers
- src/view.cpp:2000-2005 (Details), :3892 (bus_label), :5405-5415 (credits bubble); src/window_app.h:258-259 (compaction defaults), :223 (tool preview map empty)
- src/model.h:27 ("Switched to "); src/sync/mirror.cpp:28, :238
- policy/rules/server/conversation.star:171-173 (driver_messages)
- src/view.cpp:2972-3011, :4669; src/reply_images.h:56; src/reply_images.cpp:46-60; src/frame_host.cpp:2783; src/chat_markdown.cpp:152
- src/view.cpp:71-107, :4534, :4554 (usage card)
- src/view.cpp:6822-6827 (prompt refocused each frame); prax lib/studio/kit/src/kit_button.cpp:225

### 2.10 Server lines
- src/sync/hub.cpp:505, :1209, :1648, :1746, :1761, :1809, :1841, :2236, :2998, :3084, :4357
- src/server/drivers.cpp:491, :1112, :1166; src/server/server.cpp:2465; src/server/supervisor.cpp:762, :768, :776, :1113
- AGENTS.md@main:279 (R095 rule text and its kept list)

### 2.11 Find bar
- src/view.cpp:4051-4064

### 2.12 Secrets and vault
- src/frame_host.cpp:788-831 (vault lines by state); src/view.cpp:5752, :5756, :6946, :6974, :6981-6984, :7010, :9563-9564

### 2.13 Server and connection
- src/view.cpp:6007, :8179, :7600-7621, :8799; src/frame_host.cpp:201-205, :765
- src/sync/client.cpp:20-26; src/sync/formats.cpp:22, :30
- src/main_ios.cpp:192; src/main_android.cpp:495; src/server_choice.cpp:35-90

### 2.14 Service tabs
- src/view.cpp:8034, :8762; window.star:859; src/frame_host.cpp:1707-1721

### 2.15 Dashboard
- window.star:741; src/view.cpp:2402-2409; src/board.cpp:537, :1024-1029

### 2.16 Terminals
- src/view.cpp:2370-2373; src/remote_terminals.cpp:128-129, :227, :248, :285, :294; src/sync/terminal_state.h:76; src/terminals.cpp:240; src/terminal_launch.cpp:156-189

### 2.17 Phone and voice
- window.star:772-774; src/view.cpp:1024, :1104, :1111
- src/voice/voice_turn.cpp:97-164; src/voice/voice_host.cpp:13, :66; src/voice/speech_apple.mm:58-330; cmake/ios_info.plist.in:92-98

### 2.18 Notifications
- src/frame_host.cpp:2066-2078; src/desktop_notify.cpp:404, :410; src/platform_win.cpp:282, :300; src/platform_mac.mm:563; src/platform_ios.mm:144

### 2.19 Launch errors and window names
- src/main.cpp:1036-1039, :2035, :2278; src/platform_win.cpp:129-131; src/platform_linux.cpp:52; src/platform_mac.mm:256; src/platform_ios.mm:22; src/main_ios.cpp:850; src/main_android.cpp:875; src/hotkey_portal.cpp:25

### 2.20 Window commands and problem lines
- src/view.cpp:5830, :5867, :9546; src/ui_sounds.cpp:31
- window.star:99, :127, :131-149, :1097, :1116; origin/main window.star _REMOVED_COMMANDS, :144

### 2.21 Help sheet
- window.star:65-86 (_COMMAND_HELP), :94, :103, :303, :311-326, :371-377, :438-552, :562, :614-635
- origin/main window.star:73 and the /account row; key rows session_step, session_archive, prompt_history

### 2.22 Clock and tab names
- config.json clock; window.star:10-11, :19, :741; src/ui_settings.h:62 (UiClockNames)

### v1.0.23 (tag v1.0.23, commit db859191)
- 2.6 archive question words "Archive {session}?": policy/rules/client/window.star:309; the name filled from the session menu's label, else session_unnamed: src/view.cpp:8565-8571; ui_text.session_unnamed policy/rules/config.json:564.
- 2.6 Load words: "Archived sessions" src/view.cpp:7992; row "archived {weekday} {day} {month}, {hour12}:{minute} {ampm}" and " · " src/view.cpp:8018-8024; "Loading archived sessions…", "No archived sessions." src/view.cpp:8003-8006; "Loading more…" src/view.cpp:8034; "The server sent no archived sessions." src/frame_host.cpp:3142; "This window has no server to ask for archived sessions." src/frame_host.cpp:1678; "The primary conversation is one session: it has no archived sessions." src/view.cpp:909.
- 2.7 refused settings (R220; v1.0.23 still shows it): policy/rules/config.json:584; src/window_app.h:395-399; src/view.cpp:8262.
- 2.9 /agents words and table: policy/rules/server/conversation.star:109-115 (_AGENTS_WORDS), :116 (_EFFORT_ORDER), :118-128 (_short_model), :136-186 (_agents_table), :188-189 (answer as one notice); chip colour policy/rules/config.json:500-502 (cursor_busy_bright_*), table_highlight_ink in ui_colors.
- 2.20 /load problem line: policy/rules/client/window.star:148.
- 2.21 help rows: /load "Load session" window.star:77; /agents "Show agents" window.star:88; groups window.star:424, :426; key row session_load "Load session" window.star:604.

## 03 Chrome

## 03 Sources (v1.0.19)

### 3.1 How a value reaches the window
- window.star:905-931 (describe copies groups); window.star:5-24 (`_clock`); window.star:740-741, :950-951 (`_titles`, `tab_titles`)
- src/window_app.cpp:721-785 (unknown keys refused), :764 (`hide_on_blur` allowed), :794 (0 to 4096), :822-839 (narrower ranges)
- cmake/ui_defaults.cmake; src/ui_settings.h:15-56 (generated fallbacks)
- src/window_app.h:51-58 (`TabStyle`); src/style.h:86 (`kOverlayOpacity`); `UiClockNames`
- src/main.cpp:2276-2300 (read once at launch)

### 3.2 The whole window, per platform
- src/view.cpp:2116, :2124-2126 (header height); :336-341 (panel top margin, flush top); :1962-1964 (`boardExtent`)
- window.star:687-691 (`_BUILTINS` group order)
- src/view.cpp:2200-2202, :2227 (no tabs: filler and divider); :2165-2166 (flex); :2183-2193 (notch lane scroll)
- src/accounts/registry.cpp:327-335 (`accounts::isName`); src/window_app.cpp:916-922 (512-byte title)
- src/view.cpp:2262-2267 (untitled terminal); :1168-1206 (phone title cut)
- src/view.cpp:1016-1206 (phone list and back bar); :1039, :1056, :1163 (Ghost Lg rows, chevron); window.star:763 (focus_prompt false)
- prax lib/ui/src/ui.cpp:1255-1267 (Tab traversal, Enter/Space activate); prax lib/studio/kit/src/kit_choice.cpp:88-103, :121-131 (overflow)

### 3.3 The overlay window
- src/main.cpp:2277-2286 (title, role, transparent, hidden, HDR intent); :300-302 (backdrop); :2299-2300 (accessory); :1655-1664 (`--print-window-config`)
- src/view.cpp:527 (canvas alpha); :8837 (`bg0`); :531-532 (`opaque_history_backdrop`); :547-548 (strip fill)
- src/main.cpp:1004-1013, :361 (`coverScreen`); :355-359 (Wayland); :361-363 (work-area fallback)
- src/platform_mac.mm:452-470 (macOS frame); src/platform.h:67-77 (`prepareOverlayPanel`); src/platform_win.cpp:191; src/platform_linux.cpp:64
- src/main.cpp:368-371, :1262-1276 (show in one step, v1.0.19)
- AGENTS.md:82 (v1.0.19) (R002); config.json `overlay_opacity` (R001)

### 3.4 The normal window (`--windowed`)
- src/main.cpp:1516 (`--windowed`); :2280-2284 (role, opaque, centred); :1883 (`view.hide` overlay only); :2299 (accessory overlay only); :2264 (screenshot literal)
- src/window_app.cpp:835 (window_width/height at least 100)
- src/main.cpp:2277-2295 (no `minExtent`); prax lib/studio/app/include/pr/studio_window.h:126-128; prax app_appkit_window.mm:93-96; app_win32_window.cpp:1071-1080; app_x11_window.cpp:79-82; app_wayland_window.cpp:54-57
- src/view.cpp:5561-5563 (at least one lamp)

### 3.5 The phone and tablet window
- src/main_ios.cpp:851-853, src/main_android.cpp:876-878 (extent, role, backdrop); src/platform.h:46-50 (scene fills)
- src/main_ios.cpp:445 (safe area); :760 (UIKit idiom); src/idiom.h:1-5, :17, :19-22; src/main_android.cpp:627
- src/device_facts.h:26-31 (`systemShowsClock`); window.star:757-762 (`_phone`)
- src/view.cpp:9727-9735 (tablet edge on prompt); :2054-2055 (first tab margin); src/window_app.cpp:836 (at most 200); AGENTS.md:277 (R016)
- src/main_ios.cpp:450-452, src/main_android.cpp:629 (`fullWidthMessages`); src/view.cpp:8930-8936 (R073)
- src/main_ios.cpp:407 (new terminal button iOS only)

### 3.6 Canvas, theme and palette
- src/view.cpp:8826-8917 (`windowTheme`); :8831 (Dark); src/terminals.cpp:221 (terminal Dark)
- src/view.cpp:8837-8852 (slot wiring); :8854-8888 (`ui_palette` applied); src/window_app.cpp:694-712 (allowed slots)
- prax lib/studio/kit/src/kit_theme.cpp:25-55 (unset slots; body 11.10)
- src/view.cpp:536-539 (output border); :577-597 (credits and switch bubbles)

### 3.7 The tab strip
- src/view.cpp:2101-2246 (`strips`); :2110 (`show_tabs`); window.star:922-923 (fallbacks)
- src/window_app.cpp:657-673 (tab_style ranges); :661 (divider read); :670-672 (tab_height, gap, leading); src/window_app.h:52-55
- src/view.cpp:470-473, :547-548 (strip row); :2154-2168 (groups); :2164 (group caption); :2009-2098 (`strip`)
- src/view.cpp:2078-2085 (tab roles, inks); :2051 (tab height); :1934-1950, :2066-2075 (reserve width); :2054-2055 (margins)
- src/view.cpp:2169-2174 (the "+"); :464-468, :544-545, :2227-2244 (divider and top rule); :7538 (terminal room)
- prax lib/studio/kit/src/kit_choice.cpp:105-120 (tab padding, border); kit.cpp:62-65 (hover/press square); kit.cpp:326-334, ui.cpp:1214-1218 (focus ring)

#### 3.7.2 Tab states
- src/view.cpp:2027-2045 (pill); :1279-1300, :2032-2038 (breath); :7915, src/frame_host.cpp:2524-2525 (key selection); src/view.cpp:2248-2262 (`keepFocusOnTheActiveTab`); :2011-2021, :7522-7529 (drag); :1967-1968, :2092-2097 (press)
- src/view.cpp:7546-7551 (`sounds.tab`); :7541-7544 (dashboard home)

#### 3.7.3 Keys of the tab strip
- src/view.cpp:1978-1982 (dashboard number home); src/style.h:98-101 (Command is Alt on a PC); src/view.cpp:9351-9385 (session menu by click)

#### 3.7.4 Notch lanes
- src/platform_mac.mm:419-442 (`displayNotch`); src/main.cpp:912; src/view.cpp:7644-7650 (`ui.notch`); :2116-2152, :2194-2199 (lanes); :2127-2131 (below the notch); :2183-2193 (scroll into view)

#### 3.7.5 Tab labels
- src/view.cpp:7663-7672 (kind, label sent); window.star:740-741 (`_titles`), :950-951; src/view.cpp:2056-2057; :2262-2267; src/model.h:104-113
- src/view.cpp:175-176, :2058-2065; src/frame_host.cpp:1495-1507 (session suffix, v1.0.19)
- AGENTS.md@main:358 (R142)

### 3.8 The clock
- src/main.cpp:982 (tick); :1084-1087, :907; src/window_clock.h:11-24
- src/view.cpp:7651-7661 (`ui.clock`); window.star:5-24 (`_clock`); src/window_app.cpp:841-868 (names and `clock_text` limits)
- src/view.cpp:2200-2224 (look); :2203 (Meta); AGENTS.md:275 (R014)

### 3.9 Corners
- src/view.cpp:2038 (pill radius); :540-541 (panel radius, square when flush); :470-473, :547-548 (strip row); :464-468, :2226-2244 (divider)
- prax lib/studio/kit/include/pr/kit_theme.h:262-263 (unused radius); kit.cpp:50-65 (square looks); src/platform_mac.mm:469

### 3.10 Text scale
- src/ui_settings.h:17-20; src/main.cpp:1919; src/main_ios.cpp:602; src/tab_order.h:155; src/window_app.cpp:825-839; src/view.cpp:9001

### 3.11 Faces and text roles
- src/main.cpp:2254 (default family); src/view.cpp:8832-8833, :9000 (ui_fonts)
- src/view.cpp:8890-8916 (roles); :170-172 (reused slots); :3567-3568, :3859-3860 (code strong); :6484, :6730 (bold_weight); :8912 (Strong weight); :896-899 (tones)
- prax kit_theme.cpp:91-119, :201-202; font_coretext.cpp:81-84, :107-117; font_directwrite.cpp:129-132; font_fontconfig.cpp:33-36; font_android.cpp:92-95
- Role per element: src/view.cpp:2078, :2164, :2203, :1886, :1518, :1531, :1586, :1730, :1733, :1044, :1086, :1144, :2374, :2415, :6008, :4624, :4950, :4987, :5072, :5410, :4060, :6681, :7008, :7154, :7301, :7449, :8176, :8794; src/chat_markdown.cpp:48

### 3.12 Type metrics and other ui_style keys
- config.json ui_style; src/window_app.cpp:824 (at least 1); src/view.cpp:6006-6020 (connecting line); :1016-1206 (phone geometry uses `kLinePitch`)
- src/view.cpp:339, :453 (footer_padding); :391-394 (action_width); :536-539 (output border); :8950, src/window_app.cpp:822 (dashboard retry)
- src/style.h:18-45 (built-in constants); src/terminals.cpp:450, src/remote_terminals.cpp:59 (terminal base cell); src/style.h:91-110 (Command key)

### 3.13 Glyphs and icons
- src/chat_markdown.cpp:45, :77, :93-101, :133, :138-153; src/view.cpp:4603-4609 (bar stand-in); :4695, :4871 (quote marks)
- src/account_menu.h:170-190 (`ellipsize`); src/view.cpp:5119 (tool cut); :6576-6611 (goal cut); :1204 (phone title); :1093-1100 (voice tail); :4054 (find "+"); :2171 (new terminal); :6984 (secret mask)
- Icons: src/view.cpp:1105, :1113, :1162, :1692, :1750, :1887, :1916, :5061, :7456; prax kit_icon.cpp:31-53, kit_button.cpp:19, :236

## 04 Transcript

## Part 04 sources (v1.0.19)

### 4.1 Entries, items and values
- Entry kinds, items: src/view.cpp:2439-2560 (itemsOf)
- `_transcript_style`: policy/rules/client/window.star:44-58
- readTranscriptStyle: src/window_app.cpp:351; refusal of a malformed object :608-611; `person_ink` fallback :606-607
- TranscriptStyle defaults: src/window_app.h:152-266
- quote hooks: policy/rules/client/window.star:786-789; src/view.cpp:3363-3389; width range :3385-3386
- Server lines written today: src/sync/hub.cpp:1761, :2998, :3084, :4357 (removed on main by PR #1005 c5f51233, a61c0a16)
- R095 AGENTS.md@main:279; S9 settlements

### 4.2 The column
- Panel: src/view.cpp:333-347, 525-541; flush top :340-342, :541, :5170-5181
- Padding: src/view.cpp:367-371, 276-283; panel off :349-358
- Entry gap, flex end: src/view.cpp:646-652; alignment :672-680; person right margin :377-381
- Order: src/view.cpp:5165-5698; bar out of flow :5517-5545
- Following: src/view.cpp:5195-5199, 2274-2287; virtualisation :5206-5215; pieces src/view.h:242
- Tones: src/view.cpp:896-899; selection opacity :4510; highlights prax lib/layout/src/layout_paint.cpp:2478-2484

### 4.3 Bubble kinds
- Bubble and caption geometry: src/view.cpp:433-449, 563-576

### 4.3.1 The AI's reply
- No decoration, width: src/view.cpp:360-366
- Measure: src/view.cpp:3029-3051; character estimate src/window_app.h:268-272
- seatReply: src/view.cpp:4325-4351
- Orphans: src/reply_orphan.h:82-123 (share :118, spare :122); src/view.cpp:4180, 4757-4779
- Arriving: src/view.cpp:5352-5368; link hold src/chat_markdown.cpp:385-399 (bound :387)
- Joined: src/view.cpp:2483-2495, 5345-5348, 5014-5021; hide-mode continuation :385-389, 2497-2500, 5356-5368
- Empty block: src/view.cpp:4597-4600; long word :5207-5209
- R040 AGENTS.md@main:263; R073 AGENTS.md@main:503; edge rule commit 55d9f86a

### 4.3.2 The person's message
- src/view.cpp:433-441, 5040-5043, 3279-3289; message_inks :4466-4472; sent outline :570-575; pictures :5036-5045
- message_inks stray key: policy/rules/config.json:255-257 (emptied on main by PR #1005 7bb1eccb)

### 4.3.3 Notice
- src/view.cpp:442-449, 563-576, 4463-4465
- Details: src/view.cpp:1986-2008 (button :1987, :1999-2006, open state :1996)
- Focus returns to the prompt: src/view.cpp:6822-6827; prax lib/studio/kit/src/kit_button.cpp:225
- Email notice: src/view.cpp:4901-4911

### 4.3.4 Problem line
- src/view.cpp:5389-5391, 5937-5944; ends src/frame_host.cpp:2526-2535
- policy_refused: PR #998 (7b8bae13); archive line: PR #944

### 4.3.5 Sign-in caption
- src/view.cpp:5392-5395; ends src/frame_host.cpp:2533; progress captions removed by PR #1005 (7bb1eccb)

### 4.3.6 Cut line
- src/view.cpp:5398-5400, 9012-9048 (separator :9018, cutLine :9027); limit src/view.h:1051; scroll :5191-5203

### 4.3.7 Account-switch bubble
- src/view.cpp:588-597, 4989-4992; switchLine src/model.h:53-58; always shown :3884; run :2527-2545

### 4.3.8 Compaction bubble
- src/view.cpp:598-607, 4980-4988, 5379-5387; validation src/window_app.cpp:461-485; run :2537-2545
- hideModeKeeps src/view.h:295-297; defaults src/window_app.h:254-262

### 4.3.9 Out-of-credits bubble
- src/view.cpp:5401-5415, 577-587; src/credits_bubble.h:1-26, 45-52

### 4.3.10 Message from another AI
- src/view.cpp:433-441, 4941-4958 (label role :4950), 4798-4801

### 4.3.11 Tool lines and the work group
- Group: src/view.cpp:2504-2511; geometry :480-491, 563-576, 703-708
- work_lines clamp :5091-5094; cut :5074-5085, 5112-5121 (slack :5078, no ellipsis :5119)
- Labels :5096-5108, 156-167; colour :5124-5127; links :5133-5162; chevron :487-489, 5058-5071
- Double-click quotes the group :5052-5055

### 4.3.12 Goal overlay
- src/view.cpp:6497-6605 (place :6516-6522, fill :6540-6556, outline :6538-6552, radius :6553, text :6563-6577, cut :6580-6605, ellipsis :6601)

### 4.4 Markdown
- Parse: src/chat_markdown.cpp:162-172, 122-124; one label src/view.cpp:4524-4527, 4575-4580
- Block gaps: src/view.cpp:717-721, 4641-4654; src/chat_markdown.cpp:300-320
- Headings :48-49; emphasis src/view.cpp:4812-4816; thematic break src/chat_markdown.cpp:77
- Inline code: src/view.cpp:3464-3497, 4799
- Code blocks: src/view.cpp:4825-4886; hanging indent :895
- Quotes: src/view.cpp:3399-3408, 3503-3561, 4695-4704, 4803-4808, 4868
- Lists: src/chat_markdown.cpp:91-103; src/view.cpp:4713-4727, 4893-4895
- Tables: src/view.cpp:3565-3596, 3741-3865 (rules :3771-3773, 3835-3845; header :3838, 3858-3860; cell quote :3850-3853); mobile :4582-4596; alignment src/chat_markdown.cpp:114-118
- Links: src/chat_markdown.cpp:127-136, 234-239; open src/chat_selection.cpp:259, 282-288
- Reply images: src/chat_markdown.cpp:137-153; src/view.cpp:2963-2994, 3014-3027, 1624-1628, 3290-3300, 4665-4672; src/reply_images.h:56
- Sent pictures: src/view.cpp:3325-3362, 1622, 9750-9754; src/view.h:557

### 4.5 Data cards
- Recognition: src/view.cpp:62-72, 4451-4462, 4529-4574; usage box :4597-4600
- Cost report: src/view.cpp:74-118 (words :76, :85, :100-102, :107, :111)
- Grid: src/view.cpp:4529-4563 (footers :4534-4535, title :4554)
- /info: src/chat_markdown.cpp:322-351; src/view.cpp:4353-4444
- /agents: R093 (relayed 2026-12-05); no code in v1.0.19 or origin/main
- /name: R143, R144; origin/main policy/rules/server/conversation.star:94; none in v1.0.19

### 4.6 Visibility and hide mode
- Always out: src/view.cpp:3884-3886; src/window_app.h:188-193; limits src/window_app.cpp:387-395
- Hide mode: src/view.cpp:2303-2333; file src/tab_order.cpp:616-663 (header :193, default :645)
- Kinds: src/window_app.h:200-213; src/view.h:295-297
- Peer talk: src/view.cpp:2469-2482, 5360-5364; src/peer_talk.h:1-29; question src/sync/attention.h:50-52

### 4.7 Find: what matches
- Opens on AI tabs: src/view.cpp:4084-4095
- Units: src/view.cpp:3900-3928 (peer ignored :3900-3903, tool raw :3913-3916)
- Matching: src/transcript_find.cpp:9, 25-46, 139-167; limits src/transcript_find.h:40-41
- Frames: src/view.cpp:4067-4080; src/view.h:287
- Showing: src/view.cpp:3973-4013, 5296-5324 (fraction :5320)
- Rule: AGENTS.md:130; docs/policy.md:742

### 4.8 Whole-window lone lines
- src/view.cpp:8143-8166, 981-984, 2371-2416, 5183-5189; second line :8153
- Quiet-link status: src/sync/client.h:28-33; removed by PR #1005 (7bb1eccb)

### 4.9 Platforms
- src/view.cpp:8929-8938; src/main_ios.cpp:452; src/main_android.cpp:629; src/chat_selection.h:75

### 4.10 Keys
- policy/rules/client/window.star:205, 798-799, 1014-1020, 1051-1055; policy/rules/config.json:25-28
- Selection steps AI blocks only: src/view.cpp:7827, 7835-7837
- Double-click quote: src/chat_selection.cpp:260-282
- Top/bottom keys on main: window.star@main:568-570 (PR #941)

### 4.11 Values
- policy/rules/config.json:29, 230-352 (transcript_style), 353-  (ui_style)
- C++ defaults: src/window_app.h:152-266 (reply_width :228, markdown :263, conversation_panel :264, link/read_path/code ink :158, sent_outline_ink :185, goal_fill :179)
- reply_measure: policy/rules/client/window.star:56
- Retired keys: src/window_app.cpp:374-381, 537-539

### v1.0.23 (tag v1.0.23, commit db859191)
- 4.3.2, 5.4 person headings (R226, #1032): src/chat_markdown.cpp:190 (`chatAsPrompt`); src/window_app.cpp:506-512 (parse, refusal of a bad value), :1306; src/window_app.h:272; src/view.cpp:4672; policy/rules/config.json:332 (`person_headings` "as_prompt"); docs/policy.md:812
- 4.3.3 Details open state per session: src/view.h:922 (`details` in `SessionOutput`); src/view.cpp:2313-2358
- 4.3.9 Grok out of credits (R225, #1037): drivers/rpc/nexus_rpc/driver.py:752 (`ask_reset`), :770-787 (`grok_refused`), :1114; drivers/rpc/nexus_rpc/backends.py:423-444 (`grok_quota`: `creditUsagePercent`, `on_demand_enabled`)
- 4.4.6 table corners and highlighted cell (R223, #1033): src/view.cpp:3913-3919 (corner cells), :3944-3960 (chip); src/chat_markdown.h:20-32 (`ChatCell::highlight`); policy/rules/config.json:465-467 (`table_corner_radius` 8, `table_highlight_radius` 6, `table_highlight_padding` 6), :540 (`table_highlight_ink`), :500-502 (`cursor_busy_bright_*`); docs/ui-configuration.md:304-305, :375
- 4.5.4 /agents (R223, #1033): policy/rules/server/conversation.star:109-189 (`_AGENTS_WORDS`, `_EFFORT_ORDER`, `_short_model`, `_agents_table`, the command); drivers/rpc/nexus_rpc/backends.py:507, :539 (Codex model and effort), :747-768 (Grok `subagent_spawned`); drivers/claude/src/driver.ts (Agent call `model`); AGENTS.md:225 (per-harness table); docs/driver-protocol.md (`child-agents` `models`, `efforts`)

## 05 Prompt entry

### 5.1 What it feels like
- Cue on the press, sending shown at once: src/frame_host.cpp:1818-1836; pressed look src/frame_host.cpp:1044-1054
- Enter follows the end: src/view.cpp:5739, :5197-5205
- Large paste off the frame thread: src/frame_host.cpp:2719-2725
- Once per press: src/view.cpp:1234-1240
- A cut send or failed upload returns to the held bubble: src/frame_host.cpp:586-596, :604-610
- Held bubble motion: src/view.cpp:5659-5676

### 5.2 Layout and balance
- Footer padding (`Part::Footer`): src/view.cpp:451-454
- Panel and prompt widths: src/view.cpp:336-344, :455-463; tray :1677
- Panel padding (`Part::Conversation`): src/view.cpp:367-370; `leftEdgeInset` :276-278; `caretInset` :280-283
- Person entry right inset (`Part::Entry`): src/view.cpp:376-381
- Caret drawn moved down by caret_offset_y: src/view.cpp:6083-6084
- Pinned state row: src/view.cpp:5511-5545 (above :5511, :5514; below :5512, :5539)
- Person bubble width budget uses the room below: src/view.cpp:3076
- Bubble order at the foot: src/view.cpp:5679-5698; column gap `Part::Column` :646-652
- Transcript flex-grow: src/view.cpp:635-641
- Desktop widths: src/view.cpp:8925-8939; tablet `promptWidthFor` src/view.cpp:9731-9735; src/main_ios.cpp:452; src/main_android.cpp:629
- Phone focus: policy/rules/client/window.star:763; microphone `promptMic` src/view.cpp:1745-1760; no key bound window.star:743-766
- No minimum window size: src/main.cpp:2277-2295
- Prompt height default: src/style.h:18, :31; src/window_app.h:66; read src/window_app.cpp:877; caret_height, caret_offset_y policy/rules/config.json:120, :123

### 5.3 The prompt box
- Decoration (`Part::Prompt`): src/view.cpp:609-616; flex :685-690; padding :459-460
- Frameless text area: src/view.cpp:1765-1777
- `oneLineArea`, `promptPadY`: src/view.cpp:253-261
- Wrapping: src/view.cpp:5207-5209; `promptRows` :5723-5735; `quoteAreaHeight` :5705-5716
- `kPromptBytes`: src/view.h:1051; server limit src/frame_host.cpp:31; cut src/view.cpp:9046-9049, src/frame_host.cpp:2727-2737
- Combined limit: src/view.cpp:5879-5883
- Focus: src/view.cpp:6822-6827; `focus_prompt` window.star:763
- Values: policy/rules/config.json:114-131, :391; src/style.h:31-35; text_peak use src/view.cpp:6785, :6880

### 5.4 Typing
- No undo: prax lib/ui/src/ui_text_edit.cpp:369-374 (see 11-sources 11.1)
- Faces: src/view.cpp:6130-6133, :6678-6685; restyle round `promptRestyleRound` :6273-6278
- Styled span cap `kPromptStyledSpans`: src/view.cpp:6162-6181; Markdown off `promptMarkdown` :6374-6420; code highlight past the cap :6411-6413
- Hidden markers `hiddenLook`: src/view.cpp:3447-3458; just-typed exception `view.promptSettled` :6197-6206
- Caret `promptCaret`: src/view.cpp:6027-6107 (shown :6028-6031; hidden marker edge :6044-6062; thin caret :6071-6082); `segmentSize` src/window_app.h:72-75; left edge :263-266; caret_height cap src/window_app.cpp:883
- Caret light `promptLamp`: src/view.cpp:5993-6000; `PipPulse::opposite` src/scanner_glow.h:232-235; `scannerClock` src/view.cpp:5972-5977; animation off src/view.cpp:1272-1277
- Prompt pulse `promptPulseGain`: src/view.cpp:5947-5962; users :6700, :6024; `_prompt_style` window.star:26-42
- Selection: src/view.cpp:6697-6703; `prompt_style.selection` users :2968, :4357, :8852; `snapPromptOffset` :6862-6873; `prompt_selection_shortcuts` window.star:813-815
- Quotes: `quoteIntoPrompt` src/view.cpp:9140; `promptQuoteBars` :6301; copy as Markdown :6655-6670
- Paste: `readClipboard` src/main.cpp:678-684; src/frame_host.cpp:2719-2737; `pastePreviewBytes` src/frame_host.h:273
- Attachments sent: src/frame_host.cpp:1790-1800; remove newest src/view.cpp:6631-6637
- Draft keeping: caret to end src/view.cpp:6902-6913; `Mirror::swapDraft` src/sync/mirror.cpp:94-101; held stays `Mirror::restart` :85-91, :193; `ComposerKeeper` src/tab_order.h:343-380; writer src/frame_host.cpp:100; `kKeptJoin` src/tab_order.h:235, src/tab_order.cpp:1007-1012

### 5.5 The bubbles above the prompt
- Shape `Part::PendingBubble`, `Part::PersonBubble`: src/view.cpp:433-439, :563-575
- Held outline `paintBubbleOutline`: src/view.cpp:901-920; march :914, :5673; breath :5663-5665
- Held join `Model::hold_draft`: src/model.cpp:135-142; restore `Model::restore_held` :150-154
- Pending values: src/window_app.h:166-167; policy/rules/config.json:276, :404-405
- Sending: src/frame_host.cpp:692-696, :1836-1839; no sending bubble for commands :1820-1830
- Sent and unread mirror: src/sync/mirror.cpp:285-307; drawn src/view.cpp:5677-5688
- Silent echo `blipped_`: src/frame_host.cpp:676-688
- Person flash: src/view.cpp:5903, :5933-5935
- Refusals `sendRefused`: src/frame_host.cpp:1023-1039; caption src/view.cpp:5387-5389; cleared at next key src/frame_host.cpp:2526-2535; sentences built at :1786, :1917

### 5.6 Balancing a person's bubble
- `balanceSentBubble`: src/view.cpp:3279-3288, called :5043, :5667, :5686, :5695
- `balancedSentMaxWidth`, `measureBalancedWidth`: src/view.cpp:3092-3277; `personRoom` :3073-3078
- Constants: long run :3208; narrowest :3247; stride :3249; tries :3250; allowance :3262; weight :3263; step :3269; spare :3274; cache :3116

### 5.7 Keys in the prompt
- Policy `prompt_key`: policy/rules/client/window.star:1088-1168 (window commands :1092-1124; cosmetic and real nudge :1138-1143; hold rules :1144-1164; hold_on_enter off :1165-1168)
- C++ `promptKey`: src/view.cpp:5737-5935 (nudge :5775-5784, :5839-5849; hold :5884-5887; release :5888-5911; full send :5913-5914; commands :5915-5931; working state :5766-5769; held counts attachments :5770)
- Keys routed: src/view.cpp:6638-6642, :6894-6900; IME :6894, :7518-7528
- `clear_composer`: window.star:1056-1058; src/view.cpp:7882-7896
- Command-Escape: window.star:664; src/view.cpp:8039-8041; src/frame_host.cpp:1895-1903
- Tab completion: window.star:995-1012
- Escape: src/frame_host.cpp:2547-2559; src/view.cpp:9599-9622, :7514-7529
- Session menu keys: src/frame_host.cpp:2538-2540; src/view.cpp:9323-9347
- Disconnected: src/frame_host.cpp:2561-2564
- Same frame: prax lib/ui/src/ui.cpp:2943-2972, :2360-2362; lib/studio/app/src/studio_window.cpp:479
- No Starlark on typing: src/window_app.cpp:1270-1276
- hold_on_enter help rows: window.star:457-463, :609-616
- Prompt history (main): origin/main window.star:591-593; config.json@main:661-662, :684-685; `routePromptHistory` src/view.cpp@main
- Values: policy/rules/config.json:91, :597-604

### 5.8 Queue and steering
- Queue action with hold_on_enter: src/view.cpp:5900; src/frame_host.cpp:1792-1796
- Server queue: src/sync/hub.cpp:1692-1693, :1767-1768; src/server/drivers.cpp:1169; idle start src/sync/hub.h:224-226
- Steer: src/server/drivers.cpp:1115-1119; take_queue policy/rules/server.star:53-61
- `take_queue.join`: policy/rules/config.json:79

### 5.9 Sounds
- `sounds.hold` src/view.cpp:5885; `sounds.send` :5897-5898, :5916-5921; `sounds.nudge` :5781-5782; `sounds.discard` :7890-7891; copy cue :6664
- No cue: src/view.cpp:5916-5921; src/frame_host.cpp:676-688

### v1.0.23 (tag v1.0.23, commit db859191)
- 5.4 drafts kept (memory only for sessions not shown): src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360
- 5.4 paste as quote (R218, #1039): src/frame_host.cpp:3073-3084 (large paste first, then `pasteAsQuote`); src/frame_host.h:277 (`pastePreviewBytes` 4096); src/view.cpp:9702-9711 (`pasteAsQuote`: AI tab, flag, leading `>`, blank), :9673-9700 (`quoteIntoPrompt`, cut to room), :9274-9275 (text drop); src/main.cpp:876-880 (`dropText`); policy/rules/config.json:696 (`paste_as_quote` true); docs/ui-configuration.md (ui_flags)

## 06 Knight rider bar

### 6.1 What it feels like
- src/scanner_glow.h:33-36, :141-145, :173-174, :232-234 (ease, phantom flashes, nudge, caret)
- src/cursor.h:35 (Lost outline)

### 6.2 Where the bar stands
- src/view.cpp:276-278 (`leftEdgeInset`)
- src/view.cpp:280-283 (`caretInset`), :5511-5516 (`above`, the row's top), :5512, :5539 (`below`, the pinned row's bottom)
- src/view.cpp:6083-6084 (caret moved down by `caret_offset_y`)
- src/window_app.h:72-75 (`segmentSize`); src/view.cpp:492-496 (cell size)
- src/view.cpp:497-503 (red cell by `cursor_gap`)
- src/view.cpp:5518-5545 (pinned row beside the person's bubbles), :5525 (glow room), :5532-5541 (left edge out by the glow room)
- src/style.h:18, :31; src/window_app.h:66; src/window_app.cpp:877 (`prompt_style.height` 81.2)
- config.json:120, :123 (`caret_height`, `caret_offset_y`); config.json:371 (`cursor_gap`)

### 6.3 The states
- src/sync/client.cpp:39-66 (`cursorFrom`, `withCredits`); src/sync/client.cpp:31-33 (`linkLost`); src/sync/client.h:29 (`kQuietMs`)
- src/frame_host.cpp:1044-1054 (`cursorShown`, the pressed look); :1919-1935 (Command-N)
- src/cursor.cpp:5-17 (`cursorLook`); src/cursor.h:36 (`kLostOutlinePoints`)
- src/server/supervisor.cpp:552-557 (`Supervisor::activity`), :580-593 (`shownActivity`); src/server/supervisor.h:508 (`activeAgents`)
- src/view.cpp:5473 (count at least 1); :811 (`scanner_ink` fallback); :816 (activity 0 is the prompt fill)
- src/view.cpp:5633-5638 (red cell and glow); :927-943 (`paintLostOutline`), :5583-5604; :5458-5466 (Lost resets the row)
- src/view.cpp:752-785 (`cursorFill`), :767-773 (credits-check breath)
- src/window_app.h:230 (`scannerInk`)
- config.json:412-413, :449-451 (cursor glow, Down colour)
- models/PressedLook.tla (`PressedIsNeverGrey`, `PendingIsActive` on main); models/Supervisor.tla (`BrokenNeverBusy` on main)

### 6.4 The sweep
- src/view.cpp:5559-5563 (lamp count, `/ 2 + 1` in v1.0.19), :5632 (`+N` caption)
- src/scanner_glow.h:50-52 (`motionStep`), :66-99 (`spanFromNextCycle`, `ScannerSweep::span`), :102-106 (`head`), :109-135 (`lights`, afterglow), :112-115 (Gaussian), :119, :121 (step, horizon)
- src/scanner_glow.h:146-170 (`ScannerCount`); src/view.cpp:5564-5568 (spans per cycle)
- src/scanner_glow.h:228-235 (`PipPulse::light`, `opposite`); src/view.cpp:5611-5613
- src/view.h:783-797 (`View::scanners`); src/view.cpp:5427-5454 (tabs not shown followed)
- src/window_app.cpp:293-309 (`readCurve`), :383-384 (motion names), :560-576 (`transcript_style` ranges)
- src/window_app.h:234-236 (C++ defaults); window.star:44-57 (`_transcript_style`, curve and motion)
- config.json:285, :407-408 (`scanner_count_hold`, `scanner_spread`, `scanner_decay_seconds`)
- docs/policy.md:1317-1318 (a curve with a hold)
- prax-resolutions 06 item 4 (caption tone, for the v1.0.19 difference)

### 6.5 The lamp: glow and bloom
- src/view.cpp:809-823 (`scannerLamp`), :813-814 (curves), :815-820 (linear light)
- src/view.cpp:853-863 (`lampGlow`), :859 (rim)
- src/view.cpp:1305-1311 (`glowShadows`), :1306 (quantum), :1308-1309 (halo, bloom)
- src/view.cpp:5546, :5617 (HDR peak), :5630 (stacking level)
- config.json:406, :409-411 (dim gain, glow radius and strength, core)
- prax app_appkit_display.mm:78-79, app_uikit.mm:95-101, app_win32_display.cpp:200-210, app_display.cpp:26, app_android.cpp:221 (headroom per platform)
- prax layout_paint.cpp:1058, draw_lower.cpp:1570-1601 (shadow sigma, reach, corners)

### 6.6 Transitions
- src/view.cpp:5425-5640 (the scanner block), :5467 (no touch under red), :5470-5476, :5485-5504 (start, spread, fold, snap), :5551-5555 (frozen sweep and nudge origin), :5575 (activity fade)
- src/scanner_glow.h:170-240 (`ScannerNudge::origin`)
- src/view.h:799-804 (`nudgeScanner` clears the spans)
- src/view.cpp:5972-5977 (`scannerClock`, the caret's clock)

### 6.7 The nudge
- window.star:1138-1160 (`prompt_key` plans)
- src/view.cpp:5764-5769 (`serverCursor`, working for the keys), :5776-5784 (sound and `nudgeScanner` on the press)
- src/scanner_glow.h:181-207 (`ScannerNudge`), :189-191 (fade curve), :211-216 (`nudgedLights`)
- src/view.cpp:5551-5555, :5615 (nudge applied), :5981-5985 (`scannerNudge` from the settings)
- src/view.cpp:1234-1240 (`uiKey`, repeats dropped)
- config.json:282-284 (nudge values)

### 6.8 Feedback without poking
- src/view.cpp:5776-5784, :5895-5897, :5918-5924 (sounds on the press)
- src/frame_host.cpp:1905-1917 (`takeQueue`, `blipped_`, `takes_`)
- src/sync/hub.cpp:368-380 (`Hub::takeQueueAction`)
- src/view.cpp:5764-5766 (`serverCursor`); :6638-6642 (repeats dropped)
- src/frame_host.cpp:1044-1054 (pressed look)

### 6.9 Reduced motion
- src/view.cpp:1272-1277 (`idleAnimation`), :5557, :5574 (still head), :5981-5985 (no flash under reduced motion), :5993-5996 (caret held lit)

### 6.10 Many agents, narrow windows, platforms
- src/view.cpp:5559-5563 (room and pitch)
- config.json:131, :361, :379 (`prompt_style.width`, `bubble_padding_x`, `tablet_edge`)

### 6.11 Session lights
- src/view.cpp:7243-7291 (`sessionDropMenu`), :7244-7245 (size, column), :7288-7289 (colour at the top breath), :763, :765 (working, lost colours)
- src/frame_host.cpp:1480-1495 (`sessionList`, the shown row takes the tab's cursor)
- src/cursor.h:40 (`kBreathLevels`)
- config.json:437-454 (cursor colours)
- window.star:906, :918; cmake/ui_defaults.cmake; src/ui_settings.h:14-16; src/window_app.cpp:832-834 (how the values reach the window)

### 6.12 Keys
- src/view.cpp:6638-6642 (repeats); window.star:1138-1160

### v1.0.23 (tag v1.0.23, commit db859191)
- 6.2, 6.4 bar per session (R216, #1029): src/view.h:885-913 (`kSessionScanner`, `scanners`, `tabSession`, `sessionScanners`, `scannerKey`, `scannerOf`); src/view.cpp:5600-5665 (following every live session, Command-N's page strip taken on, archived dropped); AGENTS.md:227
- 6.4 full-width row, no caption (#1026): src/scanner_glow.h:248 (`scannerFit`); src/view.cpp:5718-5730

## 07 Cards, menus and bars

## 07 Sources (v1.0.19 unless marked @main)

Paths: view.cpp = src/view.cpp; frame_host.cpp = src/frame_host.cpp; window.star = policy/rules/client/window.star;
accounts.star = policy/rules/client/accounts.star; config.json = policy/rules/config.json.

### 7.1 Where a card stands
- centreOverWholeWindow view.cpp:8081; popupLayer view.cpp:8115-8127; popupShown view.cpp:8131
- typedDialogStyle view.cpp:1955; ui_flags.mobile_top_dialogs read at src/main_ios.cpp:453, src/main_android.cpp:630
- kPopupKinds src/view.h:355-357; kModalKinds src/view.h:1038-1039; "modal" kind view.h@main:1077-1078
- policy modal modalCard src/view.cpp@main; _modals window.star@main:235-278

### 7.2 Look, dim and outline
- card look view.cpp:417-425, :550-554; Display role view.cpp:8903 (also :1518, :1586, :7154, :8176)
- dim view.cpp:8115-8127; dimDialogBackdrop view.cpp:1454-1465; help.dim view.cpp:8571-8579
- modalOutline view.cpp:1402-1435 (colour source :1407-1415)
- Prax dialog square: prax kit_theme.h:262-263; kit_menu.cpp:494-510, :867-885 (11.4, 11.5)

### 7.3 Escape, and what a card lets through
- FrameHost::route frame_host.cpp:2523; lock frame_host.cpp:2290-2305, :2538; session menu :2541; dismissModal
  frame_host.cpp:2546-2556, view.cpp:9599-9622 (cue :9603); openModal order view.cpp:9589-9596
- Disconnected pass-through frame_host.cpp:2384-2404, :2389; nothing open view.cpp:7522-7526
- selector input view.cpp:7083-7086, frame_host.cpp:2611-2626; ask/vault frame_host.cpp:2604-2610, view.cpp:7072-7075;
  Prax dialogs frame_host.cpp:2587-2588
- Prax press outside: prax kit_menu.cpp:177-183, :826-831; ui.cpp:1550-1551

### 7.4 Shared values
- readMessageCard src/window_app.cpp:327; C++ struct src/window_app.h:138-150; window.star:917; accounts.star:8-18
- config.json message_card, ui_style, transcript_style blocks

### 7.5 Disconnected card
- disconnectedCard view.cpp:8170-8176; disconnectedHolds src/view.h:1011
- linkLost src/sync/client.cpp:31-33; kQuietMs src/sync/client.h:29; status line client.h:28-33
- kDisconnectedGraceMs src/sync/disconnected.h:23 (DisconnectNotice :5-23; disconnected.cpp:6-20); heardOnce
  frame_host.cpp:1971; Enter under the card frame_host.cpp:2561-2564

### 7.6 Lock card
- lockScreen view.cpp:7122, keys :7162-7164; lockScreenTakes frame_host.cpp:2290-2305 (:2299-2301)
- iOS triggers src/main_ios.cpp:22-26; --locked src/main.cpp:21, :247; words src/client_lock.h:98-111; kLockInput
  client_lock.h:99-103
- lock_idle_minutes window.star:795; kLockIdleMinutesDefault src/window_app.h:86

### 7.7 Ask card
- askCard view.cpp:6997; secretDialog view.cpp:6923; selectors go view.cpp:1567-1574; selectorModalCard view.cpp:1472
- askLine view.cpp:9562-9565; askPill view.cpp:7041-7062; paste gives view.cpp:7030-7036; askValue view.cpp:9567-9576
- give cue modalCue view.cpp@main (#996)

### 7.8 Vault pages
- secretDialog view.cpp:6923-6985 (title :6948; keys :6968-6969; mask/reveal :6981-6985); /secrets not in help
  window.star:94

### 7.9 Server dialog
- serverDialog view.cpp:7584-7632 (square :7601); AskedServer src/main_ios.cpp:160, src/main_android.cpp:463;
  change_server view.cpp:8799; field cut kFieldChrome @main (#979)

### 7.10 Policy modals
- window.star@main:235-278 (_MODAL_DEFAULTS, _modals), :1103-1109 (Command-W), :1018; config.json@main ui_flags
  archive_clean_session_without_asking; sounds.modal_open, session_close config.json@main:156-185
- v1.0.19 /logout dialog accountDialog view.cpp:7412-7426 (buttons :7417-7419); /logout window.star:1113-1115,
  view.cpp:5803-5807

### 7.11 Account picker
- accountSelector view.cpp:1488-1561 (height cap :1494-1504; rows :1514-1561; roles :1531; focus :1553-1559);
  Part::SelectorCard view.cpp:417-430; SelectorBackground :409-416
- accounts.star:25-44 (signed-out), :63-66 (keys, reveal); window.star:902-903, :1030-1035
- picks frame_host.cpp:1556-1566 (sign_in_on_select), view.cpp:1368, :1376-1378; arrows frame_host.cpp:2567-2586
- /account <name> view.cpp:7942-7966; /select rename window.star@main:79-106, :1085-1089, :1122-1126
- accountPanel view.cpp:1567-1601 (not vanilla)

### 7.12 Accounts dialog
- accountDialog view.cpp:7372-7467 (rows :7444-7462; cut :7447-7451; switch cue :7467); accountMenuRows
  src/account_menu.h:59; kCardChrome @main (#976)

### 7.13 Limit offer
- limitPanel view.cpp:1208-1228; window.star:866-896

### 7.14 Help sheet
- helpSheet view.cpp:8563-8664 (layer :8571-8579; card :8584-8603; rule :8438; close gap :8638; version size :8664);
  fit view.cpp:8277-8286; helpInput view.cpp:9645-9712 (keys :9661-9678)
- _help_sheet window.star:302-384, :569, :607-634; rows :105-135, :438-567; _pc_keys :274
- help_sheet.cpp:120 (read), :275 (helpType), :298-305, :312, :346, :375-381, :437; fallbacks help_sheet.h:49-67

### 7.15 The drop menus' shared look
- layoutAccountMenu src/account_menu.h:152-170 (gap :156); kMinRowHeight account_menu.h:131; AccountMenuStyle
  :116-128; placeFixed view.cpp:7180; placeRow view.cpp:7200-7222; text inset view.cpp:7250-7252; role view.cpp:171,
  :7301-7302; ellipsize account_menu.h:172

### 7.16 Session menu
- sessionDropMenu view.cpp:7230-7291 (light :7244-7245, :7288-7289; closes :7236-7240); routeSessionMenu
  view.cpp:9299-9349 (keys :9317-9349); opening view.cpp:9351-9389; pointer :9408; frame_host.cpp:2538-2541
- sessionRows src/sync/tab_sessions.h:41-52 (kSessionLabelChars :51)
- @main: window.star@main:720-760, :1181; view.cpp@main:9679, :9845, :9881 (cues)

### 7.17 Load
- R152 only; PR #986 unmerged

### 7.18 Account menu (touch)
- accountDropMenu view.cpp:7326-7363; routeAccountMenu view.cpp:9433-9508 (double tap :9449; open cue :9473; switch
  :9508); addKeyRows view.cpp:9280; kTouchMenuKeys src/touch_keys.h:25-33; phone anchor view.cpp:1153
- accountDropdown view.cpp:1874-1903 (not vanilla)

### 7.19 Model and effort pickers
- window.star:966-990; selectorAction view.cpp:1341-1378

### 7.20 Phone list and back bar
- phoneMenu view.cpp:990-1072 (gap :1016, padding :1017, rows :1041, :1058, none :1023-1025); phoneBack
  view.cpp:1122-1170 (room :1123-1124); _phone window.star:752-766; FingerScroll frame_host.cpp:2422; kLinePitch
  src/style.h:25; tab cue view.cpp:7548

### 7.21 Find bar
- findBar view.cpp:4020-4094 (gap :4024, padding :4025, field :4034, refreshFind :4072); window.star:1063-1071;
  kMaxMatches src/transcript_find.h:41; wrap transcript_find.cpp:157-167; closes view.cpp:7768-7769

### 7.22 Terminal key row
- src/remote_terminals.cpp:223-247; RemoteTerminals src/main_ios.cpp:403

### 7.23 Attachment tray
- attachmentStrip view.cpp:1653-1726 (corners :1670, glyph :1721-1726); remove view.cpp:6635

### 7.24 Voice
- menuTalk view.cpp:1077-1118 (padding :1082, kTail :1095); promptMic view.cpp:1745-1758; VoiceWindow
  src/main_ios.cpp:765; docs/voice.md

### v1.0.23 (tag v1.0.23, commit db859191)
- 7.1 popup and modal kinds incl. "archived": src/view.h:397-399, :1180-1181.
- 7.10 modal defaults and declarations: policy/rules/client/window.star:270-311; no buttons (refused): src/window_app.cpp:252-254; card drawn with title and lines only: src/view.cpp:7955-7970; Enter answers (plain Enter, press only): src/frame_host.cpp:2839-2850; Escape and press outside back out: src/view.cpp:10422-10437; cues: src/view.cpp:9846-9870 (modalCue, answerModal); archive's close-cue path: src/frame_host.cpp:1654-1670.
- 7.11, 7.19 choices are the session's own (R224): AGENTS.md "Sessions" (v1.0.23), #1035; FrameHost::setAccount, Hub::set (tests/sync/sync_test.cpp settings_are_the_sessions_own).
- 7.16 opening step and wrap: src/session_menu.h:196-218 (command), :292-298 (wrap), :222-250 (tabStep lights the shown row); ui_flags.session_menu_wrap_sessions true policy/rules/config.json:690; window.star:772-784.
- 7.17 Load: one path for Command-L and /load src/view.cpp:903-919 (openArchivedSessions), :5953-5960 (/load delivery), :8522-8524 (Command-L); the list src/view.cpp:7976-8041 (archivedDialog; kShown 8 src/view.h:348); keys, wheel src/frame_host.cpp:2852-2884; pages src/frame_host.cpp:3134-3157 (stepArchived), :1671-1680 (askArchived); load src/frame_host.cpp:1681-1705 (loadSession); Escape plays cancel src/view.cpp:10422-10437; bound on an AI tab only window.star:789, :1158-1161.

## 08 Indicators, motion, scroll

## 08 Sources (v1.0.19 unless marked)

### 8.1 Rules every animation shares
- idleAnimation: src/view.cpp:1272-1277
- saving power (low power, battery): src/main.cpp:743, :1091
- idle_animations, battery_animation_idle_seconds: policy/rules/config.json:337-338; fallbacks src/window_app.h:172-173; range src/window_app.cpp:535
- glyph birth and person flash read only Reduce Motion: src/view.cpp:2915, :2942, :5001, :5934
- HDR gain clamp and rounding: src/view.cpp:2921, :5008, :5960
- Reduce Motion per platform: prax c99549fe app_win32_window.cpp:141-143 (Windows), app_shared_linux.cpp:248 (Linux), app_android.cpp:223-224 (Android)
- Dashboard key scrolls ignore Reduce Motion: prax html_view.cpp:1428-1431, :1645; nexus glide reads none: src/scroll_glide.cpp (no Reduce Motion reference)

### 8.2 The connecting pulse
- phase Connecting: src/frame_host.cpp:764; starts Connecting src/frame_host.cpp:1703
- placement by panels: window.star:722-738; Status panel src/view.cpp:8789-8792; Dashboard line src/view.cpp:2405-2407
- connectingMessage: src/view.cpp:6006-6022; gain promptPulseGain(true, 1) src/view.cpp:5947-5961, used at :6024
- caret_* keys drive promptPulseGain only (selection fill :6700, Connecting :6024); caret light PipPulse::opposite src/view.cpp:5993-5996 (settlements S2)

### 8.3 Glyph birth
- lightNewText, glyphLight: src/view.cpp:2911-2955; off at peak 1 src/view.cpp:2942-2943
- runs per packet: src/view.cpp:2945-2948; birth spacing and stagger cap :2950-2951; gain :2917-2921; expire :2957-2961
- quoted text not lit: src/view.cpp:4821
- keys: policy/rules/config.json:246-248, :426; ranges src/window_app.cpp:554-556

### 8.4 The person flash
- flash record and gain: src/view.cpp:4999-5010; press sites src/view.cpp:5901-5904, :5932-5935
- keys: policy/rules/config.json:278-279; ranges src/window_app.cpp:558-559

### 8.5 The overlay's show and hide
- carryOut: src/main.cpp:314-381; trace src/main.cpp:1262-1285
- veil and unpaced frame: src/main.cpp:363-372; reveal and open cue src/main.cpp:1268-1279
- opacity in one step: src/main.cpp:370, :1272; ordered out at once src/main.cpp:337; hide path src/main.cpp:323-348
- hotkey during a veiled show hides: src/main.cpp:1157
- AppKit animation off: src/platform_mac.mm:448
- key check 0.5 s: src/main.cpp:293 (kKeyCheckSeconds)
- target (origin/main, #996 21ec30c5): src/toggle_motion.h (kLead :93), src/toggle_motion.cpp:27-30 (ease), src/platform_mac.mm scaleOverlay, policy/rules/config.json:509-511, range src/window_app.cpp:954-955; AGENTS.md@main:94 (R006)

### 8.6 macOS transition activity
- prioritizeOverlayTransition: src/platform_mac.mm:258-270 (floor :265, reason and options :261-262); called src/main.cpp:322

### 8.7 How scrolling feels
- touch drag scrolls: AGENTS.md "Phones and tablets" (R015)
- toolkit wheel/trackpad: 11-sources 11.7

### 8.8 The transcript
- no scrollbars, overflow: src/view.cpp:246-248, :330-347
- follow end: src/view.cpp:5198-5199; anchoring src/view.cpp:344-347
- prompt key to end: src/view.cpp:5737-5739, :5197-5205; cutFollow src/view.cpp:9059
- keepScroll, leaveTranscript: src/view.cpp:2270-2298
- hide mode anchor: src/view.cpp:2300-2320, :5240-5270
- keys: window.star:1014-1020; ScrollTranscript src/view.cpp:7867-7881
- scroll_page_fraction: policy/rules/config.json:417

### 8.9 Reveal
- output selection: src/view.cpp:5272-5292, :5368-5372
- find: src/view.cpp:5294-5325 (third :5321), :4013-4015
- picker row: src/view.cpp:1926; selected tab src/view.cpp:2183-2189

### 8.10 The help sheet
- helpInput: src/view.cpp:9644-9684 (keys :9672-9678, page step :9653, notch :9682)
- scrollHelp: src/view.cpp:9627-9641; opens at top src/view.cpp:9552

### 8.11 The Dashboard glide
- GlideScroller: src/scroll_glide.h, src/scroll_glide.cpp (hold :177-195, hide :226-241, pan :249-306, rest :310-340)
- values per frame: src/view.cpp:8948; src/board.cpp:370-377, :581
- scrollEvent: src/board.cpp:1192-1235 (interrupt :1227-1232)
- keyDirection: src/board.cpp:1143-1154; Command-Up/Down as Home/End src/board.cpp:1176-1188
- ui_scroll: policy/rules/config.json:632-641; window.star:913; src/window_app.cpp:718 (decay range :821); UiScroll{} src/ui_settings.h:54-59 via cmake/ui_defaults.cmake; constants src/scroll_glide.h:52-66

### 8.12 The phone's list of AIs
- FingerScroll: src/finger_scroll.h (constants :29-35), src/finger_scroll.cpp (compiled ui_scroll :53-54, :194; stop :185)
- wiring: src/frame_host.cpp:2422-2464; drawn src/view.cpp:990-1020; list window.star:757-783

### 8.13 A finger on Android (TouchPan)
- src/touch_pan.h, src/touch_pan.cpp:13, :101, :134, :153; used src/main_android.cpp:664-669; touchPans src/view.h:926

### 8.14 Tap slop
- watchTap: src/frame_host.cpp:2335-2366; kTapSlop src/frame_host.cpp:2325
- PromptTap::kSlop: src/soft_keyboard.h:48

## 09 Sound

## 09 Sources (v1.0.19 unless marked @main)

Paths: view.cpp = src/view.cpp; view.h = src/view.h; frame_host.cpp = src/frame_host.cpp; main.cpp = src/main.cpp;
window_app.* = src/window_app.*; window.star = policy/rules/client/window.star; config.json = policy/rules/config.json.

### 9.0 What nexus sounds like
- slot values config.json:134-213; copy default window_app.h:106
- cue on the press: AGENTS.md@main:180-181 (LOCKED rules 3-5); cut fade and duck src/ui_audio.cpp:112-127
- cancel character AGENTS.md@main:99; close cue AGENTS.md@main:97

### 9.1 How a cue's value reaches the window
- `"sounds": config.get("sounds", {})` window.star:905
- readSurface window_app.cpp:614-634 (reset :615, slots :628-634); invalid answer window_app.cpp:985-986
- field defaults src/ui_audio_cue.h:17-21; policy read before the window runs main.cpp:1840
- @main: readSurface slots and parts window_app.cpp@main:710-765; copyChirp window_app.h@main:138

### 9.2 The cue format
- Chirp defaults src/ui_audio_cue.h:18-20; kChirpMostNotes :23; ranges window_app.cpp:621-626
- gain 0 opens nothing src/ui_audio.cpp:27; packing src/ui_audio_cue.cpp:9-20; length :26
- @main: shape fields and ranges window_app.cpp@main:715-729; parts window_app.cpp@main:733-757;
  kChirpMostParts src/ui_audio_cue.h@main:35; packShape src/ui_audio_cue.cpp@main:24-30; docs/policy.md@main:1391

### 9.3 The synth
- strike src/ui_audio_cue.cpp:37; notes :39-46; partials :49; swell :51-52
- @main: shaped envelope, sweep, noise, end fade src/ui_audio_cue.cpp@main:68-96

### 9.4 The slots
- slots window_app.cpp:628-634; values config.json:134-213 (cancel :135-140, close :141-146, confirm :147-152,
  dialog :153-158, discard :159-164, hold :165-167, nudge :168-175, open :176-181, ready :182-187, send :188-193,
  startup :194-200, step :201-206, tab :207-212); copy window_app.h:106
- @main: config.json@main:134-260 (cancel :135, chick :143, modal_open :156, session_menu_open :165,
  session_close :171, session_new :239, step :254); window_app.h@main:138-144
- rulings R178, R180-R184; tests/window/test_ui_audio_cue.cpp@main cancelLetsGo (cancel length halved, comment :297-298)

### 9.5 The event-to-cue map
- overlay: launch main.cpp:1034-1045; show main.cpp:1277; hide main.cpp:334; windowed main.cpp:995-996;
  @main reversed hide main.cpp@main:411, shown-only close :367
- prompt: nudge view.cpp:5776-5785; hold :5884-5886; send :5888-5897, :5913-5926; echo frame_host.cpp:674-690,
  count :1794, take :1914-1915; window commands view.cpp:5870-5873
- tabs: tab cue view.cpp:7545-7550 (@main :7545-7556 skips a gone tab); discard view.cpp:7882-7892;
  ready frame_host.cpp:659-662; Command-W view.cpp:8001-8030; Command-N view.cpp:8043-8047
- @main: chirpClosed view.h@main:504, view.cpp@main:8190, frame_host.cpp@main:1640, :1652; chirpNewSession
  view.h@main:507, frame_host.cpp@main:2097; openModalCard/open_cue view.cpp@main:9516-9521; _modals
  window.star@main:246-278
- copy: frame_host.cpp:2589-2597, :2658-2663; view.cpp:6657-6662, :7851-7864, :945-948
- modals: dismissModal view.cpp:9599-9603; frame_host.cpp:2545-2556; view.cpp:1344-1346, :9667-9668, :9704-9705;
  picker confirm view.cpp:1367-1368; popover confirm frame_host.cpp:1557-1558; account dialog view.cpp:7465-7468;
  dialog cue view.cpp:7560-7564; step view.cpp:1536-1541, :1921-1924; logout buttons view.cpp:7417-7424
- @main: modalCue view.cpp@main:9524-9540; accept sites view.cpp@main:6977, :7033, :7469, :7799; AGENTS.md@main:258
- menus: session menu open view.cpp:9352-9387; step :9340-9345, :9404-9408; pick :9307-9315; Escape :9346-9347;
  touch account menu :9441-9474, :9490-9492, :9494-9510; ends src/session_menu.h:144-155
- @main: stepCue view.cpp@main:9645-9647; keyboard open :9681; click open :9883; pick :9750; Escape menu_close :9847;
  touch menu_open :9970; AGENTS.md@main:352-358
- rulings R022, R047, R053, R054, R175, R177, R179-R187

### 9.6 Playing a cue
- View::chirp view.h:488-490; App::play main.cpp:186; UiSounds::play src/ui_sounds.cpp:11, :41-45; clients
  main.cpp:819-820, src/main_ios.cpp:764, src/main_android.cpp:811
- UiAudio::play src/ui_audio.cpp:26-33; newest wins src/ui_audio_session.cpp:5-7; cut fade src/ui_audio.cpp:119;
  duck :121; mono :148-149; stays open :93; worker wait :90; stall src/ui_audio_session.cpp:35-65,
  src/ui_audio_session.h:28-29; refusal log src/ui_audio.cpp:37-52; playback only src/ui_audio_output.h:1-10
- requested format src/ui_audio.cpp:65; returned format :68-70

### 9.7 Platforms
- macOS src/ui_audio_queue.cpp:10-11, src/ui_audio_output.h:3-7; iOS src/platform_ios.mm:31-36, src/main_ios.cpp:763
- Windows src/ui_audio_prax.cpp:1-25; prax audio_windows.cpp:25, :47, :121-133, :156 (11.15)
- Linux src/ui_audio_pcm.h:48-52, src/ui_audio_pcm.cpp:136, :166, src/ui_audio_linux.cpp:26-32
- Android src/ui_audio_aaudio.cpp:47-56, src/ui_audio_aaudio.h:9-13
- output log lines src/ui_audio_queue.cpp:64, src/ui_audio_prax.cpp:25, src/ui_audio_linux.cpp:13,
  src/ui_audio_android.cpp:72; launch on Linux main.cpp:1020-1045

### 9.8 Mute and quiet
- @main NEXUS_SILENT src/ui_audio_output.h@main:36-43, src/ui_audio.cpp@main:27, main.cpp@main:2094
- lock view.h:487-490; hand-over main.cpp:818-820
- /quiet window.star:1098-1099, help row :317; clears draft view.cpp:5870-5873; scope frame_host.cpp:1457-1464,
  src/sound_choices.h:5-10; refusal src/ui_sounds.cpp:31; files src/ui_sounds.cpp:15-24; set before each cue :43;
  quiet closes src/ui_audio_session.cpp:9-12; no home src/ui_sounds.h:27-29

### 9.9 System notification sounds
- notification_sound frame_host.cpp:2079; when active src/notice_look.h:18-21
- macOS src/platform_mac.mm:565; iOS src/platform_ios.mm:146; Linux src/desktop_notify.cpp:413-414;
  Windows src/notice_tray.h:27-30; Android sets no host.notify (src/main_android.cpp)

### v1.0.23 (tag v1.0.23, commit db859191)
- 9.4 values: policy/rules/config.json sounds (cancel :137-144, modal_open :158-166, session_menu_open :167-172, session_close :173-, select :262-267, tab :268, session_new :241-); menu_open/menu_close slots src/window_app.cpp:777.
- 9.5 archive Enter plays select alone: window.star:309 (accept_cue "select"); src/view.cpp:9846-9870; src/frame_host.cpp:1666-1668. Load: no open, move or load cue (src/frame_host.cpp:2852-2884; src/view.cpp:8522-8524), cancel on Escape (src/view.cpp:10427).

## 10 Keys and behaviour

## 10 Sources (v1.0.19 unless marked @main)

Paths: window.star = policy/rules/client/window.star; conversation.star = policy/rules/server/conversation.star;
client.star = policy/rules/client.star; config.json = policy/rules/config.json; C++ under src/.

### 10.1 How keys are read
- chord parser window_app.cpp:27-51 (modifier words :27-37); Command/Option by position style.h:92-93, :100-101
- Option by position @main #941 (5ff8dba6) style::kOption
- once per press View::uiKey view.cpp:1234-1240; captureShortcuts view.cpp:7092-7093; repeating_keys window.star:1086
- mac mode edit_keys.h:64-84, editKeyTaken frame_host.cpp:2472-2503, captures first :2485-2493; _ui_keys window.star:287-299
- ui_flags.mac_mode config.json:623; ui_keys.copy/cut config.json:602-603
- refused answers window_app.cpp:748-768; hide_on_blur :762-764; defaults generated cmake/ui_defaults.cmake
- AGENTS.md@main:342-343 (R162, R164); :180 (R175); window.star:1082-1084 (R165, R166)

### 10.2 Keys on every tab
- window event bindings window.star:796-812; window_keys window.star:655-665; hide_mode_keys :205; help_keys :239
- tab_navigation :804-807; tab_reorder :808-809; reload_dashboard_keys :212, :810-812; help fallbacks :493, :501
- captured ahead view.cpp:7493-7504; move_tab model.cpp:315-321
- Command-Up/Down, Command-Option-Up/Down window.star@main:737-738, :568-570 (#941, #996); Command-L #986 (open)
- Alt-Shift-= arriving as "=" window.star:270-271; iOS "+" view.cpp:2169-2173, main_ios.cpp:407
- AGENTS.md@main:117, :122, :127, :136, :371

### 10.3 An AI tab: sessions, pickers, accounts
- AI bindings window.star:813-825, :880-903, :959-1036; model_effort_keys config.json:20, window.star:200
- account_shortcuts window.star:820; account_picker_shortcuts config.json:18; account_switch_keys config.json:19
- Tab completion window.star:995-1012; Enter on /model, /effort :966-967; picker drops bindings :968-994
- limit_choice_keys window.star:884-894; signed-out Escape :897-898
- new_session view.cpp:8043-8047, frame_host.cpp:1919-1934, sync/tab_sessions.cpp:19
- close_tab view.cpp:8001-8028; AI group not closable window.star:687-691
- archive_session @main window.star:1104-1109, :265; _SESSION_MENU_PASSES @main :752 (#944, #1003, #996)
- AGENTS.md@main:98, :129, :350-362 (R130, R145-R151); R152 live 2026-12-05

### 10.4 The transcript and find
- transcript_scroll_keys window.star:1014-1020 (help copy :509-511); output_selection_keys config.json:25, window.star:645,
  :1052-1054; copy_message_keys config.json:28, window.star:647
- transcript copy frame_host.cpp:2590-2598, edit_keys.h:90-94; typing drops selection frame_host.cpp:2599
- pointer frame_host.cpp:2656-2687 (drag :2656-2666, double-click :2670-2680, click :2681-2687, link :2665-2666)
- find bindings window.star:1063-1071
- AGENTS.md@main:371 (R167); window.star:558-559

### 10.5 The tab strip by pointer
- click and home view.cpp:7541-7544; tab cue :7546-7548; drag model.cpp:315-321; session menu click view.cpp:9351-9389;
  touch never shows it view.cpp:9301; tablet drag prax kit_choice.cpp:67, :820-823 (11.6)

### 10.6 Terminal tabs
- capture view.cpp:7493-7504; Escape to the shell view.cpp:7514-7517; Command-Escape taken :7512-7513
- terminal keys prax terminal.cpp:1054-1100, :1480-1560; AGENTS.md:96, :120

### 10.7 The sprint tab
- board keys board.cpp:1143-1188 (scroll :1149-1152, Command-Up/Down :1176-1188); page gets unbound keys
  frame_host.cpp:2690-2698; keyboard path prax html_view.cpp:1407-1425; board forward board.cpp:1197-1236

### 10.8 The overlay: keys the system sees
- overlay_hotkey config.json:108-111, window.star:455, :793; Command-Q platform_mac.mm:286-293; Alt-F4 main.cpp:1212-1218
- Command-Escape forward main.cpp:727-737, key_forward_mac.mm:10-27; Command-H release main.cpp:739-740,
  key_forward_mac.mm:32-48; app menu prax app_appkit.mm:55-68, app_appkit_menu.mm:208-238
- app switcher main.cpp:706-714, :927-932; help Command-Q macOS only window.star:550-551

### 10.9 Phones and tablets
- touch rows touch_keys.h:24-29, view.cpp:9280-9297; phone rows window.star:771-775; _phone window.star:757-784
- hardware keyboard frame_host.cpp:2337; tap ends editing frame_host.cpp:2335-2380; no Escape hide main.cpp:1882-1883
- first frame main_ios.cpp:452-454, :755, :761; main_android.cpp:628-631, :804; mobile_tap_ends_editing config.json:617
- help close box view.cpp:9686-9708; key row remote_terminals.cpp:243-249

### 10.10 Keys still to build
- link frame_host.cpp:2665-2666; transcript control :2630-2651; Details view.cpp:1995-2003; selection start
  frame_host.cpp:2656-2687; vault reveal view.cpp:6981-6985; change server view.cpp:8799; 00 §0.2.12 list

### 10.11 Who gets a key first
- FrameHost::route frame_host.cpp:2523-2720: notices :2529-2535; lock :2538, :2290-2305, view.cpp:7162-7164; session
  menu :2541, view.cpp:9317-9348; modal Escape :2545-2557, dismissModal view.cpp:9599-9626, openModal :9589-9597;
  help :2560; Disconnected :2384-2417; picker rows :2567-2586; copy :2590-2598; picker :2611-2627
- bindings view.cpp:7069-7110, _bind window.star:683-684; overlay Escape view.cpp:7514-7529
- ui_keys config.json:605-608; dismiss fallback frame_host.cpp:2510
- session menu silent Escape @main (R187); settlements S10

### 10.12 The prompt's focus
- view.cpp:6824-6827; _phone focus_prompt window.star:763; prax ui.cpp:1255-1261

### 10.13 What passes over a modal
- no bindings view.cpp:7074-7076; over selector view.cpp:7083-7086; pointer frame_host.cpp:2611-2620;
  session menu outside session_menu.h:7-14; AGENTS.md:259

### 10.14 The overlay hides by itself
- OverlayRules::observe overlay.cpp:21-32; keyCheck :34-40; Linux switch :46-62, main.cpp:924-925; app switcher
  main.cpp:927-932; macOS activation platform_mac.mm:186-194; Windows main.cpp:934-940; launcher main.cpp:715-724
- hand-off overlay.cpp:68-70, main.cpp:336-340; hide_when_apps_open config.json:81, window.star:928

### 10.15 Slash commands
- _COMMANDS window.star:167-194; _NEXUS_COMMANDS :196; prompt_commands :943, :948; _UNLISTED_COMMANDS :94;
  _REMOVED_COMMANDS :99; _command_problem :141-149
- server commands conversation.star:50-164 (/usage :55-86, /goal :87-93, /compact and /clear :94-97, /info :104-130,
  /model :131-164); _PURCHASE_COMMANDS :42
- /help view.cpp:5786-5794; /account, /select window.star:1028-1035, view.cpp:7942-7971; /logout window.star:1113-1116,
  view.cpp:5803-5813; /secrets view.cpp:5743-5758; /stop window.star:1100-1101; /close :1105-1110;
  /restart :1094-1097, view.cpp:5821-5832; /quit window.star:1102-1103; /quiet :1098-1099; /clear signed out
  window.star:1111-1112, view.cpp:5795-5802; /goal cue view.cpp:5918-5926
- /account and removed @main window.star:105, :152 (#973); /name @main conversation.star:159 (#942)
- R093, R144, R153-R155, R157 (appendix-rulings)

### 10.16 How a typed line is tested
- prompt_key window.star:1088-1168; promptKey view.cpp:5737-5935 (/secrets :5743-5758, /logout :5814-5819,
  /restart :5821-5832, limit :5771-5775)

### 10.17 Window actions
- View::shortcut view.cpp:7823-8048: select_tab :7913-7917, select :1971-1984; move_tab :7919-7925; zoom :7985-7989,
  client.star:4-7; stop :8039-8041, frame_host.cpp:1891-1902, view.cpp:5833-5841; close_tab :8001-8028;
  open_terminal :7816-7822; hide_mode :7972-7973; help :7975-7978; reload :7979-7984; scroll :7867-7881;
  selection :7826-7840, :7807-7813; copy_message :7851-7866
- double-click frame_host.cpp:2670-2680, quoteIntoPrompt view.cpp:9140-9167; copy selectedReplyParts view.cpp:9086
- close cue @main #996 (R180)

### 10.18 Limits
- frame_host.h:259-262; reply_images.h:56; view.h:557; tab_order.h:187; terminals.cpp:211; remote_terminals.cpp:197;
  native_tabs.cpp:13; terminal_launch.h:53; voice/voice_turn.h:64-65; board.cpp:48; main.cpp:290, :297;
  sync/attention.h:45

### 10.19 Notifications
- sync/attention.h:1-12; viewing main.cpp:2112, frame_host.cpp:2036-2040; stepAttention frame_host.cpp:2035-2083
  (name :2072-2078); click main.cpp:1121-1127; noticeLook notice_look.h:18-21
- config.json:47, :80, :455, :622-625; window.star:927
- macOS platform_mac.mm:485-580; Linux desktop_notify.cpp:401-422; Windows platform_win.cpp:215-390
- per-session click @main #968 (39209da3)

### 10.20 Launch, the hotkey, hiding and quitting
- launch main.cpp:995-1058, restart show :1047-1055; overlay event window.star:792-793; overlayBinding
  window_app.cpp:1127-1146; re-check main.cpp:1019, :1168-1176; Wayland toggle main.cpp:1021-1033, :1113-1119
- OverlayRules::hotkey overlay.cpp:13-15; portal hotkey_portal.cpp:25, :27, :292
- failure main.cpp:1034-1057, platform_win.cpp:126, platform_linux.cpp:51, platform_mac.mm:256
- hide main.cpp:322-345; quit main.cpp:1820-1821, view.cpp:5864-5869; --windowed main.cpp:189, :1879-1883
- flags config.json:613-621; uses main.cpp:966, :322, :695, :911, view.cpp:8949, main.cpp:1259

### v1.0.23 (tag v1.0.23, commit db859191)
- 10.2 Command-L archived_sessions: policy/rules/client/window.star:786-789, bound on an AI tab :1158-1161.
- 10.3 Command-Up/Down opening step and wrap: src/session_menu.h:196-218; load and create one at a time, pending page: src/frame_host.cpp:1681-1705; AGENTS.md "Sessions" (Command-L bullet).
- 10.11 Escape order (help, modal, archived, secret, server, ...): src/view.cpp:10411-10420; key routing order: src/frame_host.cpp:2814-2884.
- 10.15 /load: window.star:206 (_COMMANDS), :1249-1252 (prompt_key); src/policy/host.cpp (Delivery::Load); src/view.cpp:5953-5960. /agents: window.star:184; policy/rules/server/conversation.star:136-189. Per-session /model, /effort, /account: AGENTS.md "Sessions" (v1.0.23), #1035.
- 10.16 order: window.star:1240-1256.

## 11 Toolkit

## Sources for 11-toolkit.md

Prax paths are relative to the Prax tree v1.0.19 links (c99549fe, read at /Volumes/nova/ai/rowan/working/prax-c99549fe).
nexus paths are v1.0.19 (`git show v1.0.19:<path>`), except where marked origin/main.

11 (intro): CMakeLists.txt:112-150 (FetchContent prax, c99549fe); lib/studio/kit/src/kit.cpp:460-471 (control heights in kit px); src/view.cpp:8823 (nexus's own scale k).

11.1: lib/text_edit/src/text_edit_command.cpp:196-225 (one key map); :117-130 (Backspace by code point, emoji whole); :132-159 (word after/before); :14-47 (word = UAX 29 segment starting with letter/number/connector; Han/Hiragana runs); :208-211 (Control/Super Home/End; word delete); :215-221 (A/C/X/V with Super or Control); lib/text_edit/src/text_edit_motion.cpp:390-393, :406-407, :484-489; lib/ui/src/ui_text_edit.cpp:311-312 (Up/Down multiline only); :343-351 (password delete; Enter in area); :356-375 (copy/cut/paste; Z/Shift-Z fall to default: no-op); :480-483 (Enter inserts line feed); lib/studio/kit/src/kit_input.cpp:1021-1040 (field history Up/Down); lib/ui/src/ui.cpp:1180-1200, :1262-1265 (unclaimed Page keys scroll); lib/app/backends/appkit/src/app_appkit_window.mm:999-1002, :1053-1056 (Command chords skip interpretKeyEvents; doCommandBySelector no-op: no Emacs keys); lib/app/backends/appkit/src/app_appkit_input.mm:215-226 (Option=Alt, Command=Super); lib/app/backends/win32/src/app_win32_input.cpp:240-253 (Alt=Alt, Win=Super); src/edit_keys.h:17-18, :65-86 (mac mode rewrites); src/frame_host.cpp:2472-2508; src/view.cpp:6640-6642 (submit/queue/force_send captured ahead of the area); src/view.cpp:7841-7849, policy/rules/client/window.star:650 (find bar Enter/Escape).

11.2: lib/ui/src/ui_text_edit.cpp:377-425 (clicks 1/2/3/4, drag by unit, shift-click); lib/text_edit/src/text_edit_command.cpp:164-180 (double click = segment); lib/ui/src/ui_text_edit.cpp:609-617, :673-676 (no auto-scroll timer); lib/ui/src/ui.cpp:1554-1556 (multi-click on same node); lib/app/backends/appkit/src/app_appkit_window.mm:816; lib/app/backends/uikit/src/uikit_view.mm:496; lib/app/backends/win32/src/app_win32_input.cpp:126-129; lib/app/backends/shared/src/app_shared_linux.h:48-49; lib/app/backends/android/src/android_input.h:54-56 (click thresholds); lib/ui/src/ui_text_edit.cpp:430-445, :636-670 (composition as ordinary text, commit, focus loss); lib/ui/src/ui.cpp:1219-1223 (composing keys go to focus only); lib/studio/kit/src/kit_input.cpp:1081 (placeholder hidden); lib/app/backends/appkit/src/app_appkit_window.mm:1038-1045, :1125; src/view.cpp:7518-7531 (nexus checks composing); lib/ui/src/ui_text_edit.cpp:233-244 (paste normalisation), :356-367, :651-655; lib/ui/src/ui.cpp:2901-2909 (async paste); src/view.cpp:6643-6660 (nexus captures paste, quote copy/cut).

11.3: lib/ui/src/ui.cpp:1213-1270 (routeKey: capture, claim, Tab, Enter/Space, scroll; focus visible on non-modifier key); :1544 (pointer press hides focus ring); :1115-1148 (focusStep pre-order, focus scope); :1591-1592 (pointer activation on release inside); lib/ui/src/ui_text_edit.cpp:449-498 (keys the edit claims); lib/studio/kit/src/kit_button.cpp:225; kit_choice.cpp:782, :836; kit_menu.cpp:577; kit_input.cpp (focusable controls); lib/studio/kit/src/kit.cpp:317, :326-334 (ring: 1 px accent outline, offset 1); lib/studio/kit/src/kit_input.cpp:160-165, :407, :458-462 (field border accent when focused); src/view.cpp:7092, :7494-7503 (window shortcuts captured on outermost node); src/view.cpp:6822-6827 (prompt refocused every frame); policy/rules/client/window.star:763 (phone focus_prompt false), :1013 (Tab bound only for completions); src/view.cpp:1039, :1056, :1163 (phone rows, back chevron: Ghost buttons).

11.4: lib/studio/kit/src/kit.cpp:17-19, :47-65, :303-318, :389-397, :445-453 (looks, disabled, hand cursor, fades); lib/studio/kit/src/kit_button.cpp:19-33, :55-84, :228, :236 (sizes, padding, border, label role, nowrap, icon sizes); lib/studio/kit/include/pr/kit_theme.h:255-263 (heights; kPrKitRadius 3 unused); lib/studio/kit/src/kit_icon.cpp:31-53, :88-89; lib/studio/icons/include/pr/studio_icon.h:98-99 (24 grid, stroke 2); src/view.cpp:1039, :1056, :1115, :1163, :1752, :1876, :1987, :2171, :7417-7419; src/remote_terminals.cpp:237, :248 (variants nexus uses).

11.5: lib/studio/kit/src/kit_menu.cpp:36-46 (scrim 0.55, inset 120, width 420); :823-859 (prKitModal: Escape, outside press, focus move on open); :867-885 (prKitDialog header, close button first, body); :177-183 (dismissed: press outside portal and trigger); :291-321, :537-556, :540-545 (popover); :331-343, :380-418, :558-612 (menu, item look, arrows only with Closer); :494-510 (card style); lib/ui/src/ui.cpp:2048-2064, :2134-2160 (overlay and cover over whole root; placement); :3320-3326, :1550-1551 (pressed outside by layout ancestry); :665-667 (parentOf is layout parent); src/view.cpp:7372-7470 (account and sign-out dialogs, trigger = Part::Window), :1454-1465 (dimDialogBackdrop), :1955-1961 (typedDialogStyle: ui.dialog_width, dialog_inset, top on iPad), :6818-6827 (focus yielded to dialogs), :1894-1925 (account popover, leavesFocus), :1522-1558 (/select rows: Ghost buttons, lit row focused), :7447-7452 (nexus ellipsizes rows); src/frame_host.cpp:2567-2588 (slot picker arrows are nexus's; no window binding while an account dialog is up).

11.6: lib/studio/kit/src/kit_choice.cpp:67, :88-147, :683-765, :802-823, :834-853 (strip, tab, looks, overflow visible, shrink 0, drag threshold 4, drop caret, Left/Right); lib/studio/kit/src/kit.cpp:62-65 (tab looks); lib/ui/src/ui.cpp:1250-1254 (Escape cancels drag), :3291 (no pan while drag armed); src/view.cpp:2009-2098 (nexus restyles tabs, sets widths), :1824-1859 (mirrorMove), :2056-2061 (nexus cuts titles), :470-473 (no overflow on StripRow).

11.7: lib/app/include/pr/app_input.h:239 (line = 40); lib/app/src/app_event.cpp:54-59; lib/app/backends/appkit/src/app_appkit_window.mm:776-791; lib/app/backends/win32/src/app_win32_input.cpp:583-600; lib/app/backends/x11/src/app_x11_input.cpp:270-300, :455-461; lib/app/backends/wayland/src/app_wayland_input.cpp:229-278; lib/app/backends/android/src/android_input.cpp:315-324; lib/ui/src/ui.cpp:1081-1084 (smooth only for lines, not with reduced motion), :1166-1170, :1180-1210; lib/layout/src/layout_scroller.cpp:126-128, :170-174, :201-218, :243-247, :264, :303, :318; lib/layout/src/layout_scroller.h:38 (1500 ms); lib/app/backends/uikit/src/uikit_view.mm:338-352, :587-631 (panner, bounces NO, default deceleration); lib/layout/include/pr/layout_tree.h:116-117; lib/layout/src/layout_scrollbar.cpp:42-66; layout_scrollbar.h:16-18; layout_scrollbars.h:44-52; layout_scene.cpp:100-136; layout_style.cpp:1352-1361; lib/app/backends/appkit/src/app_appkit_window.mm:1292-1298; lib/app/backends/uikit/src/app_uikit.mm:625-626; lib/app/backends/win32/src/app_win32_window.cpp:145-151; src/scroll_glide.h:1-66; src/board.cpp:1197-1236.

11.8: lib/html/src/html_view.cpp:1167, :1174-1199 (scrollByKey), :1400-1431 (Tab, Enter, Space, smooth), :1461, :1602, :1645; lib/html/src/html_focus.cpp:48-79 (focusable elements); lib/html/src/html_style.h:80 (:focus-visible outline auto); lib/css/src/css_style.cpp:50-53 (medium = 3); lib/css/src/css_presentation.cpp:2922-2933; lib/layout/src/layout_paint.cpp:1619-1650 (outline follows radius); src/board.cpp:1197-1236 (keys passed to the page).

11.9: lib/layout/src/layout_paint.cpp:2478-2532 (highlight: square rect per fragment, glyph ink); lib/layout/include/pr/layout_tree.h:262-270; lib/layout/src/layout_paint.cpp:1047-1061 (sigma = blur/2, inset, order); lib/draw/src/draw_lower.cpp:1570-1611 (4 sigma, spread and radii); lib/path/src/path.cpp:526-542, lib/path/include/pr/path.h:65 (corner rect clockwise from top-left arc end); lib/path/src/path_stroke.cpp:623, lib/path/include/pr/path_stroke.h:53 (dash phase); src/view.cpp:901-920, :914, :5673 (nexus decreases the offset); lib/studio/kit/include/pr/kit_theme.h:262-263 (radius 3 never applied); lib/studio/kit/src/kit_panel.cpp:13-91; lib/studio/kit/src/kit_input.cpp:263-283 (area and field boxes), :407, :458-462, :546 (placeholder text4), :1072 (caret text1); lib/layout/include/pr/layout_tree.h:283 (caret 1 px); lib/text_edit/src/text_edit.cpp:1074-1082 (blink 0.5/0.5); lib/ui/src/ui_text_edit.cpp:703-715 (no blink with reduced motion); lib/studio/kit/src/kit_theme.cpp:28 (textSelection); src/view.cpp:1761-1777 (frameless), :253-261 (oneLineArea), :4028-4039 (find field Md), :7017 (secret field Lg), :6694-6703 (prompt selection).

11.10: lib/studio/kit/src/kit_theme.cpp:25-55 (Studio Dark palette), :91-119 (type scale, tones, wrap), :201-202 (SystemUi, Monospace generics); lib/studio/kit/src/kit.cpp:115-121, :398-443 (tone to slot; wrap auto resolves to role's; overflow-wrap anywhere); lib/studio/kit/src/kit_menu.cpp:40 (scrim not a slot); lib/studio/kit/src/kit.cpp:133-139 (scrollbar slots); lib/font/backends/coretext/src/font_coretext.cpp:81-84, :107-117; lib/font/backends/directwrite/src/font_directwrite.cpp:129-132; lib/font/backends/fontconfig/src/font_fontconfig.cpp:33-36; lib/font/backends/android/src/font_android.cpp:92-95; src/view.cpp:8826-8919 (windowTheme: slots nexus sets, overrides last, every role set), :170-172 (role reuse), :889-891 (textStyle wrap Auto), :899 (kStatusTone AxisZ), :5632 (+N caption), :1531 (selected Strong vs Caption); src/window_app.cpp:695-711 (ui_palette slots and #RRGGBB[AA]); policy/rules/client/window.star:908; policy/rules/config.json:627-630 (ui_fonts empty; no ui_palette shipped).

11.11: lib/app/src/app_display.cpp:26 (default 1); lib/app/backends/appkit/src/app_appkit_display.mm:78-79; lib/app/backends/uikit/src/app_uikit.mm:95-101; lib/app/backends/win32/src/app_win32_display.cpp:200-210, app_win32.h:97; lib/app/backends/android/src/app_android.cpp:221-224; lib/app/backends/appkit/src/app_appkit_window.mm:1290; lib/app/backends/uikit/src/app_uikit.mm:623; lib/app/backends/win32/src/app_win32_window.cpp:141-143; lib/app/backends/shared/src/app_shared_linux.cpp:248, x11/src/app_x11_window.cpp:187, wayland/src/app_wayland_window.cpp:79; src/view.cpp:5546 (prUiDisplay headroom).

11.12: lib/app/include/pr/app_input.h:203-211 (four modifier flags, no Meta flag), :18-41 (PrAppKey_Meta key); lib/app/backends/win32/src/app_win32_input.cpp:89-90, :240-253; lib/app/backends/shared/src/app_shared_xkb.cpp:189-195 (AltGr = Alt key; Super = Meta key), :395-412; lib/app/backends/appkit/src/app_appkit_input.mm:24-28; lib/app/backends/appkit/src/app_appkit.mm:55-68 (main menu installed); lib/app/backends/appkit/src/app_appkit_menu.mm:91-121, :208-238 (application menu items and key equivalents); src/key_forward_mac.mm:31-49, src/main.cpp:739-740 (nexus removes Command-H); lib/app/backends/appkit/src/app_appkit.mm:480-488 (quit request); lib/app/backends/appkit/src/app_appkit_input.mm:323-345 (RegisterEventHotKey); lib/app/backends/win32/src/app_win32_input.cpp:216-236, :782-795 (scan code to layout VK; 0 = NotSupported; MOD_NOREPEAT; NotAllowed); lib/app/include/pr/app_input.h:409-413; src/style.h:90-101 (Alt = Command on PC).

11.13: lib/app/include/pr/app_window.h:30-68 (roles, decoration, backdrop); lib/app/include/pr/app_application.h:28-38 (Accessory); lib/app/backends/appkit/src/app_appkit_window.mm:456, :465-500 (overlay panel: status level, all spaces, no shadow; normal: titled, closable, resizable, miniaturizable), :1375-1400 (HUD material); lib/app/backends/appkit/src/app_appkit.mm:16-20 (accessory policy); lib/app/backends/win32/src/app_win32_window.cpp:17-19 (WS_OVERLAPPEDWINDOW), :1520-1531 (overlay topmost toolwindow noactivate), :1545, :700-725 (Acrylic, fallback opaque); lib/app/backends/win32/src/app_win32.cpp:410-425 (accessory owned by message window); lib/app/backends/x11/src/app_x11_window.cpp:160-170 (skip taskbar/pager), :187-192 (transparent needs compositor; Blur is opaque), :715-730, :790-801 (override-redirect, utility, above); lib/app/backends/wayland/src/app_wayland_window.cpp:79-84, :495-520 (layer shell or undecorated fullscreen; Blur opaque); lib/studio/app/include/pr/studio_window.h:134-138, src/studio_window.cpp:609 (decoration System by default); src/main.cpp:300-302 (overlayBackdrop), :2276-2310 (roles, transparent, Accessory); policy/rules/config.json:611-612.

11.14: lib/studio/terminal/include/pr/terminal.h:76-77 (10000), :131, :191-193; lib/vterm/include/pr/vterm.h:139; src/terminals.cpp:202-211 (nexus passes default); lib/studio/terminal/src/terminal.cpp:1045-1108 (alt sends Escape off Mac; clipboard, prompt and link modifiers), :1465-1533 (Command translations, claimKeys), :1535-1556 (Shift-Page scroll), :1765-1778 (wheel rows), :630-635 (title or name); lib/vterm/src/vterm.cpp:1381-1392 (OSC 0/2 title); lib/vterm/src/vterm_parser.h:57-59 (32 MiB string limit); lib/app/include/pr/app_input.h:24-37 (Left..Insert covers Enter, Escape, Backspace, Delete, Tab).

11.15: src/ui_audio_prax.cpp:1-31 (Prax output on Windows only, WASAPI by name); src/ui_audio.cpp:66-72 (48000/2 asked, format read back); lib/audio/backends/windows/src/audio_windows.cpp:25 (20 ms buffer), :47 (Pro Audio), :111-139 (default device, float32 at requested format, shared, event callback, AUTOCONVERTPCM), :156 (format = requested).

11.12 (main, see differs): prax@77764d7c lib/app/backends/appkit/src/app_appkit_window.mm:968-972 vs prax@c99549fe same file :968-971 (repeat only for NSEventTypeKeyDown); prax-77764d7c/lib/app/CMakeLists.txt:191-195 and lib/app/backends/appkit/tests/test_app_appkit_window.mm (new test); origin/main CMakeLists.txt:148 (pins 77764d7c). `diff -rq` of the two trees shows no other difference.

## Later revisions, v1.0.23 (R220, R228, R229)

## w5-E sources (v1.0.23 file:line, by section)

- 0.2.5, 7.1, 11.5 (R229, toolkit dialogs in use): src/view.cpp:7849-7867 (dialogCard, prKitDialog); :7990-7993 (archivedDialog, prKitDialog "Archived sessions"); :7659 (accountDialog); :7120 (secretDialog vault pages); :8055 (serverDialog); :1982-1988 (typedDialogStyle); no guard test: tests/ has no prKitDialog or dialogCard
- 0.2.5, 7.10 (rounded modal): src/view.cpp:7925-7956 (modalCard, prKitModal, selectorModalCard); :7170-7179 (askCard); policy/rules/client/window.star:296, :311 (logout modal)
- 0.5.3, 3.1, 4.3.4 (R220, still shown): src/view.cpp:8258-8263; src/window_app.cpp:1545-1559; policy/rules/config.json:584
- 1.4 (help_keys a layer key): policy/native/src/ui_layer.rs:24
- 2.4 (sign_in_title not drawn): src/view.cpp:7653-7655, :7678 (heading account_title on the slot picker)
- 2.4 ("signing out" still in v1.0.23): src/frame_host.cpp:1962; src/sync/hub.cpp:3631, :3645
- 2.10 (server transcript lines still in v1.0.23): src/server/supervisor.cpp:797, :803, :811
- 2.21, 7.14 (help keys): policy/rules/client/window.star:334-337 (_HELP_KEYS), :410 (Essentials holds "help"), :568-569 (help row), :938-939 (window event binds help_keys); docs/ui-configuration.md:606-607, :631; docs/policy.md:239; tests/window/test_help_overlay.cpp:352, :809, :1373
- 7.3 (dismissal): src/view.cpp:10423-10440 (dismissModal kinds)
- 7.8 (vault pages): src/view.cpp:7098-7155 (dialogCard :7120; name buttons :7143, keys.previous/next wrap :7140-7141; reveal button :7153-7154)
- 7.9 (server dialog): src/view.cpp:8041-8098
- 7.11, 7.19 (selection dialog, no scroll): src/view.cpp:1499-1513 (selectorModalCard), :1515-1532 (accountSelector, height cap only, no scroll), :1540-1560 (rows)
- 7.12 (accounts list): src/view.cpp:7633-7716 (prKitMenu :7691, dialog_text_em :7701, accept cue :7713)
- 7.15 (dialog_text_em readers): src/view.cpp:7701, :8013
- 7.16 (session_menu_passes): policy/rules/client/window.star:801-802, :1233
- 7.17 (Load): src/view.cpp:7975-8040 (archivedDialog; Primary/Ghost buttons :8026-8030; dismissal :7994-7998); src/frame_host.cpp:1671-1679 (request per AI), :2852-2891 (keys; ends :2878-2883; wheel :2864-2874); src/view.h:342-348 (kShown 8)
- 11 (toolkit pin): CMakeLists.txt:144-148 (prax 77764d7c)
- 11.4 (no "Cancel" / "Sign out" buttons in v1.0.23): src/view.cpp (no such literal); buttons in modals :7143, :7153, :8026
