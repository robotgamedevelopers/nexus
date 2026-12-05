# Appendix: where v1.0.19 differs

Line numbers are v1.0.19 (tag v1.0.19, commit 8ed00239) throughout. The body of the spec describes what to build: the owner's newest ruling where one exists, otherwise the live v1.0.19 behaviour. Each line here is one place where the live build, or a stale copy of a value in it, differs from that target. Lines marked "(main)" concern origin/main only.

## 00 Principles

- 0.2.1: Command-N sends a create and shows the new session only once the server's state holds it; a second press while it waits prints "A new session with <AI> is being made." (src/frame_host.cpp:1919-1934; src/sync/tab_sessions.cpp:19)
- 0.2.1: Command-W on a just-made session's page does not close it at once (v1.0.19 lacks `commandWClosesTheNewPageAtOnce`, #996)
- 0.2.2: only the shown session's draft and the tab's held bubble are saved (`composers.txt`); the drafts of a tab's other sessions live in memory only (`Mirror::drafts_`) and a quit or crash loses them (src/tab_order.h:343-380; src/sync/mirror.h:121)
- 0.2.3: the server still writes the goal-not-set, sign-in failure, server-restarted and reply-cut-short lines into the transcript (src/sync/hub.cpp:1761, :2998, :3084, :4357)
- 0.2.3: a broken session shows Busy while its recovery is owed, not red (src/server/supervisor.cpp:555-557)
- 0.2.3: v1.0.19 has no `/name` and no `/agents` command
- 0.2.4: the session menu's light while the harness waits on tools is `ui_style.cursor_working_*` (an orange, config.json:443-445), not the AI's blue (src/view.cpp:763, :7288-7289)
- 0.2.4: the session menu's light for a lost link is a solid grey dot from `ui_style.cursor_lost_*`, not a hollow outline (src/view.cpp:765, :7288-7289)
- 0.2.4: the session menu's stopped light is `tab_style.ink`, a second grey beside the idle cell's `prompt_style.fill` (src/view.cpp:7288-7289, :810)
- 0.2.5: the toolkit's typed dialogs (secret, server, account, logout) are square: `typedDialogStyle` sets no corner, and the modal outline copies the square corners (src/view.cpp:1955-1961, :1435)
- 0.2.5: there is no one Starlark-declared modal; each modal is built in its own C++, the logout confirm with its own buttons (src/view.cpp:7412-7425)
- 0.2.5: Enter on opening the logout dialog activates the header's close button (closes, no sign-out) rather than meaning yes (prax lib/studio/kit/src/kit_menu.cpp:850-855, :879-882; src/view.cpp:7415-7419)
- 0.2.6: a menu's lit row has no corner, so a lit first or last row squares the menu's rounded corners (src/view.cpp:7200-7222)
- 0.2.6: the session menu is a separate box under its tab, with no rounded join (src/view.cpp:7253-7255); not built on main either
- 0.2.6: the transcript panel's two upper corners go square whenever the transcript overflows (src/view.cpp:541, :5176-5180)
- 0.2.6: Markdown table cells, header fill and grid are square (src/view.cpp:3826-3840)
- 0.2.6: the toolkit's buttons, fields and menu items are square (`kPrKitRadius` unused; prax lib/studio/kit/include/pr/kit_theme.h:262-263), including the account control under an AI's title (src/view.cpp:1875-1885)
- 0.2.6: text highlights (selection, find matches) are square (prax lib/layout/src/layout_paint.cpp:2478-2484; src/view.cpp:3998-4000, :6436-6439)
- 0.2.7: a person's layer cannot change the hotkey; it is refused as locked (policy/native/src/ui_layer.rs:39-56)
- 0.2.9: in the session menu, Up at the top row and Down at the bottom row play the step cue though the light does not move (src/session_menu.h:151-154; src/view.cpp:9344-9345)
- 0.2.9: Escape out of the session menu plays `sounds.cancel` (src/view.cpp:9346-9347)
- 0.2.11: no key opens the session menu (click only, src/view.cpp:9351-9373); Command-Up/Down scroll the transcript instead
- 0.2.11: Command-W on an AI tab does nothing; a session made by key closes only by `/close` and its confirm (policy/rules/client/window.star:663; AGENTS.md:111)
- 0.2.12: no keyboard path opens a transcript link (src/chat_selection.cpp:286-287), the Details toggle (src/view.cpp:1986-2006; Tab from the prompt is refocused each frame, src/view.cpp:6822-6827), a partial-message selection (src/chat_selection.cpp:254-283), a table-cell quote (src/view.cpp:3852), iOS "Change server" (src/view.cpp:8796-8801) or the phone's microphones (src/view.cpp:1745-1758, :1112-1116)
- 0.2.12: no list filters as the person types (none in src/view.cpp or src/account_picker.h)
- 0.2.12: Shift-Up/Down select messages only once a click has made a selection, so the double-click quote has no complete keyboard path (policy/rules/client/window.star:645)
- 0.2.12: Alt-Shift-= does not zoom on Linux: the key arrives as "=" (policy/rules/client/window.star:270-271)
- 0.3: `ui_style.cursor_idle_*` (config.json:446-448, a blue) draws nothing, and src/cursor.h:15 still calls Idle "steady dark blue"
- 0.3: `ui_style.cursor_lost_*` colours only the session menu's lost light (src/view.cpp:765)
- 0.3: stale copy: docs/ui-configuration.md:100 says file tools use `#aa79dd` and shell lines orange `#dc7334`; the shipped `transcript_style.tool_inks.*` and `command_ink` are the AI's light blue (config.json:237, :291-312), which wins
- 0.3: `transcript_style.message_inks` ships one entry keyed by a whole personal message text, coloured light blue (config.json:255-256)
- 0.3: stale copy: AGENTS.md:249-250 says the sign-in card is white with black text; shipped `message_card.fill` is dark grey with white ink (config.json:97-98; window.star:917), which wins
- 0.3: `message_card.email_ink` ships a mid blue, not the AI's light blue (config.json:95)
- 0.5.2: an AI changes the window only through `nexus ui` verbs on the window's machine; the server's `nexus_ui` MCP tool does not exist (docs/ui-configuration.md:66-69)
- 0.5.3: a refused live edit is not shown on screen and its reason is not returned to the applier (v1.0.19 lacks `ui_text.policy_refused`, #998)
- 0.5.4: the person's layer refuses 14 settings as locked: the hotkey, the Accessory app, Escape, Enter and Command-Enter, holding on Enter, Command-M and Command-E, Command-H, the tab groups and reordering, the text scale's steps and floor, and scrolling (policy/native/src/ui_layer.rs:39-56)
- 0.5.5: no generic builder exists; every modal, menu and bubble is built per feature in src/view.cpp

## 01 Customizing

- 1 (R213): the person configures by typing `nexus ui ...` on the window's machine (from a line the AI gives), not by asking the AI. Build this: through the AI (the `nexus_ui` tool, 1.3).
- 1 (R213): the person applies a policy edit by typing `nexus-policy apply client <dir>`. Build this: through the AI.
- 1 (R213): on a phone, "Change server" reopens the Server dialog to change the kept server address, a configuration by UI (7.9). Build this: through the AI. The first entry, before any server and so any AI is reachable, stays a dialog.
- 1.3: no `nexus_ui` MCP tool is served and nothing relays a change from an AI's session to the person's window; the person must run `nexus ui` on the window's machine (drivers/claude/src, drivers/rpc/tool_schemas.py, src/server: no nexus_ui; docs/roadmap.sexp:1047-1048 :todo)
- 1.3: the `nexus ui` help says the AI "uses the nexus_ui MCP tool, served by the nexus server", which does not exist (src/ui_tool.cpp:2-3, :25-26)
- 1.3: no Starlark rule can be edited in the layer (docs/ui-configuration.md:68-71)
- 1.4: `CLIENT_KEYS` lacks `modals` and `session_menu_passes`; main adds them (policy/native/src/ui_layer.rs:21-34; @main :25,29)
- 1.4: `show` does not print the default of a key only window.star holds (policy/native/src/ui_layer.rs:269-297)
- 1.5: docs say the validator refuses "an unknown key" and gives "the reason"; code accepts unknown fields in prompt_style, sounds, tab_style, account_menu, message_card and unknown window_keys actions, and gives one generic reason that names neither key nor value (docs/ui-configuration.md:23-25, :59-60; src/window_app.cpp:986; window.star:667-681)
- 1.6: a refused live edit is said only in the client log: no on-screen line, no policy.verdict.json, and `nexus-policy apply client` prints "Applied client policy to <path>" and exits 0 for a bundle the window refuses (src/window_app.cpp:1350-1358; policy/native/src/main.rs:106-122); fixed by PR #998 on main, not in v1.0.19
- 1.6: `ui_text.policy_refused` is absent from config.json (added @main policy/rules/config.json:574)
- 1.8: `nexus ui` refuses set/unset/undo on 14 locked keys and on parents holding one ("<key> is locked: <rule>. Only the owner changes a locked rule."; "<key> holds <locked>, which is locked ..."), against R018/R209 (policy/native/src/ui_layer.rs:36-54, :74-88, :226-228)
- 1.8: the lock is applied only by `nexus ui`; the window merges a hand-edited layer and takes a bundle with no lock check (policy/native/src/lib.rs:488-491)
- 1.8: the LOCKED list does not cover AGENTS.md's locked "Prompts and sending" table (ui_keys.force_send, sounds.hold/send/nudge, transcript_style.scanner_*, Command-Escape in window_keys) (policy/native/src/ui_layer.rs:39-54; AGENTS.md:141, :190)
- 1.8: stale copy: the `nexus ui` help's locked list omits ui_flags.overlay_accessory and hold_on_enter, which LOCKED and docs/ui-configuration.md:61-63 hold (src/ui_tool.cpp:51-53)
- 1.8: stale copy: ui_layer.rs names AGENTS.md's section "How nexus behaves (locked: the owner's decisions)"; AGENTS.md:77 has no "locked" (policy/native/src/ui_layer.rs:36)
- 1.1: the client home's file list omits policy.bundle.json, ui-layer.json and ui-layer-history.jsonl (src/client_home.h:5-15)
- 1.1: no iOS or Android path writes the layer (no `nexus ui` there, no relay) (src/main_ios.cpp:542; src/main_android.cpp:721)

## 02 Words

# 02 Words: where v1.0.19 differs

- 2.2: shows sign-in progress lines the target drops (R123): "Code submitted. Waiting for <provider> to finish signing in…" (src/frame_host.cpp:303), "Switching accounts. Your draft is kept." (:1083), "Waiting for the server to open sign-in…" (:1117), "Signing in to <label or name>…" (:1123, :1313).
- 2.2: "The sign-in to <account> did not finish. Retry /select for this account." says /select, not /account (src/frame_host.cpp:1398).
- 2.2: the code-unfinished line names Antigravity and a Google page for every provider but Claude (src/frame_host.cpp:666-670).
- 2.2: stale copies of `ui_text.sign_in_other_window` ("This sign-in is open in another nexus window.") and `ui_text.sign_in_other_tab` ("Continue this sign-in in the tab that started it.") as C++ literals; a reworded key does not reach them; config.json supplies the value (src/frame_host.cpp:1104, :1303, :1108).
- 2.2: `ui_text.sign_in_server_machine` and `ui_text.sign_in_bad_address` have longer hand-written C++ forms naming the account (src/frame_host.cpp:520, :565, :1099, :1298).
- 2.3: the system unlock reason is "unlock nexus" on macOS and Windows and "Unlock nexus" on iOS (src/lock_mac.mm:67, src/lock_win.cpp:73, src/lock_ios.mm:60).
- 2.4: /logout opens a dialog with title "Log out", question `ui_text.logout_confirmation` "Sign {ai} out of {account}? This deletes its saved login.", small line `ui_text.logout_needs_sign_in` "{ai} will ask you to sign in.", and buttons `ui_text.cancel` "Cancel" and "Log out", in place of the modal "Log out of {account}?" (src/view.cpp:7412-7426); Enter on opening activates the header's close button, so the dialog closes with no logout (prax kit_menu.cpp:850-882).
- 2.4: says "sign out" where the target says "log out": `ui_text.connect_sign_out` "Connect to the nexus server to sign out.", `ui_text.logout_failed` "Could not sign out. Your account is unchanged." (config.json); "Reconnect to the nexus server before signing out." (src/frame_host.cpp:1432, :1734); "The selection changed. Open /logout in the conversation you want to sign out." (:1449); "Finish selecting the account before signing out." (:1744); "Use Enter in the AI prompt to sign out." (:1758).
- 2.4: the account command is /select: `/select <email>` switches, `ui_text.select_usage`'s {command} is "/select" (src/view.cpp:7954), and `/account` opens the dialog only (window.star:94).
- 2.4: `src/account_menu.h:33` `kSignInAnotherRow` copies `ui_text.sign_in_another` ("Log in to a new account…") and `account_menu.h:65` builds a row from the copy; the drawn rows read the key (src/view.cpp:7323-7370).
- 2.6: lacks `ui_text.session_unnamed` (the label "new session" is a C++ literal, src/sync/tab_sessions.cpp:58) and `ui_text.session_new_prompt` "Let's begin" (R147).
- 2.6: a second Command-N while a session is being made shows "A new session with <ai> is being made." (src/sync/tab_sessions.cpp:19).
- 2.6: lacks the lines "Left the new session before it was made: what you entered is held, unsent.", "Closed the new session before it was made: …" and "The new session was not made: …" (origin/main src/frame_host.cpp:1120-1123).
- 2.6: lacks Command-W's "Archive session?" modal and "This tab shows no session that can be archived." (R148).
- 2.6: lacks Command-L Load (R152).
- 2.6: lacks /name; a `/name` line goes to the AI as a prompt (window.star:167-194, conversation.star:50). Main (#942) sets silently with `/name <words>` and clears with bare `/name`, unlike R144.
- 2.6: `close_session` copied as `_CLOSE_SESSION` in window.star (same words; config.json supplies the value) (window.star:216-218).
- 2.7: `cutLine` reads the compiled `UiText{}.cut_prompt`, not the live key (src/view.cpp:9028; the window uses the live key at :9055).
- 2.7: "32 KB" in `ui_text.combined_message_limit` and `cut_prompt` against "32 KiB" (src/frame_host.cpp:1709) and "KiB" (src/sync/client.cpp:76); the text does not follow the prompt limit (src/view.h:1051).
- 2.7: `ui_text.cut_prompt` has no singular: "1 of 1 bytes were left out" (config.json).
- 2.7: lacks `ui_text.policy_refused` "Settings edit refused: {why}. The last good settings stay." (merged on main, #998).
- 2.8: a file over 32 MiB is refused with "Attachments support 32 MiB per file." (src/frame_host.cpp:2200) or `<clipboard_file_failed>` + " Attachments support 32 MiB per file." (src/main.cpp:467) in place of `ui_text.clipboard_size`.
- 2.9: `ui_text.image_named` "{alt} ({path})" is hand-built a second time for non-AI messages (src/view.cpp:4669).
- 2.9: lacks /agents (R093).
- 2.9: the Details button has no lasting keyboard path on desktop (src/view.cpp:6822-6827).
- 2.10: the server writes its own lines into the transcript (R095): "Session <id> was closed. Its transcript is kept on the server; its place is free for a new session." (src/sync/hub.cpp:505); "Context compacted for the next turn." (:1648); "The goal was not set: it did not reach <ai> (the notice above says why)." (:1761); "The old text reminder ended. To set this goal in Codex, enter /goal <goal>" (:1809); "The goal command was not taken by <ai>'s harness: <cause> / it gave no reason" (:1841); "<ai> was taken out of ais.json (<cause>), so nexus-server stopped any work running in this session and ended its driver. This session, its transcript and its queued prompts are kept, and the queued prompts go on if <ai> is added to ais.json again." (:2236); "Could not sign in to <account>: <refused>." (:2998, :3084); "The nexus server started again at …" (:4357); the reply-cut-short line; the friend notes as a bus entry from "friends" (:1209, :1746); "nexus ended the background work <ai>'s driver had started, with the driver (<what>); <ai> is told at its next prompt." (src/server/drivers.cpp:491); "This Codex driver is still running an older build. Retry /goal once its replacement starts." (:1112); "The native goal was not queued: this driver is still running an older build. Retry /goal once its replacement starts." (:1166); "The renewal of <account>'s login has not reached Anthropic for <n> minutes; nexus keeps trying, and the login is kept. Check this machine's network." (src/server/server.cpp:2465); "Stopped." (src/server/supervisor.cpp:762, :768, :776, :1113).
- 2.12: shows vault progress lines the target drops (R123): `ui_text.vault_saving` "Saving…", `ui_text.vault_opening` "Opening…", `ui_text.vault_saved` "Saved." (src/frame_host.cpp:800, :821).
- 2.12: ships `ui_text.secret_requested_by` "asked by {asker}" and `secret_requested_by_app` "asked by nexus", read nowhere; the ask line prefixes `<asker>: ` in C++ (src/view.cpp:9564).
- 2.12: the value reveals only while a pointer holds "Hold to reveal"; no key reveals (src/view.cpp:6983).
- 2.12: `window.star:_COMMAND_PROBLEMS[/secrets]` copies `ui_text.secrets_usage` (same words; config.json supplies the value) (window.star:138).
- 2.13: a connected link draws a status line, so "No contact with <host> for <n> s" shows (src/frame_host.cpp:765).
- 2.13: `ui_text.server_description` is the long form; main (#979) shortens it to "Your login and the server's name, as user@host." (config.json).
- 2.17: `window.star:menu_rows.hide_mode` "Hide mode" copies `ui_text.hide_mode_item` (window.star:774); `window.star:picker.heading` "Model"/"Effort" copies `ui_text.model_item_unknown`/`effort_item_unknown` (window.star:974).
- 2.19: `src/hotkey_portal.cpp:25` "Show or hide nexus" copies the help key row overlay text (window.star:467).
- 2.20: `_REMOVED_COMMANDS` is "/switch" and "/login": "Use /select <email>." and /select is a live command (window.star:99).
- 2.20: `_command_problem[picker]` fires for /account and /select (window.star:147).
- 2.20: "/logout takes nothing after it: it signs out of this conversation's account." (window.star:137) and `logout_hint` "Press Enter to sign out of the selected account." (window.star:1116).
- 2.21: the help has the row "/select <email>" "Select account" in place of "/account <email>" "Switch account", and no "/name <words>" "Name session" row (window.star:76; Model and account and Conversation groups at :311-326).
- 2.21: lacks the key rows session_step "Session menu: previous or next", session_archive "Archive session" and prompt_history "Prompt history (empty prompt)"; Go to oldest and Go to newest are on Command-Up/Down and not listed (window.star:438-552).
- 2.21: `command_help["/logout"]` "Log out" (window.star:77) is the same words as `ui_text.sign_out_title`.

## 03 Chrome

- 3.1: a refused live client-policy edit keeps the last good one silently; v1.0.19 lacks the on-screen notice (`ui_text.policy_refused`, #998) (src/window_app.cpp:721-785)
- 3.1: v1.0.19 accepts `ui_style.attachment_stamp_offset` (14), read by no code; the target drops the key (config.json)
- 3.1: v1.0.19 lacks `ui_style.sessions_kept_per_tab` and refuses it as an unknown key (src/window_app.cpp:721-729)
- 3.2.4: phone list rows and the back chevron are touch only in practice: no tab key closes the list (`view.phoneMenu` is cleared only by a tap) and no key goes back (src/view.cpp:1045-1048, :1067-1070, :1165)
- 3.3: `overlay_opacity` fallback 0.60 in window.star (shipped policy supplies 1) (policy/rules/client/window.star:930)
- 3.3: `style::kOverlayOpacity` 0.60f (shipped policy supplies 1) (src/style.h:86; used at src/window_app.cpp:1003, src/view.h:78, src/window_app.h:326)
- 3.3: the show sets opacity 0, draws a frame, then opacity 1 in one step, and the hide is immediate; no zoom or fade (R006; #996 not live) (src/main.cpp:368-371, :1262-1276)
- 3.4: the `--screenshot --windowed` default size is a literal {1000, 780}, not `ui_style.window_width`/`window_height` (src/main.cpp:2264)
- 3.5: the phone and tablet window extent is a literal {1000, 780} (src/main_ios.cpp:851, src/main_android.cpp:876); `board.initialExtent` literals too (src/main.cpp:782, src/main_ios.cpp:397, src/main_android.cpp:553)
- 3.6: `style::kBackground` 0x181818 survives, read by nothing (shipped `ui_colors.background` #0c0f13); src/terminals.h:6 still names it (src/style.h:81)
- 3.7: `TabStyle.fill` fallback 0x1b1b1b (shipped policy supplies #000000) (src/window_app.h:52)
- 3.7.1: the terminal's room subtracts a literal 2 for the divider, not `ui_style.tab_divider_height` (src/view.cpp:7538)
- 3.7.2: unchosen tab hover and press fills are the toolkit's square full rectangles (prax lib/studio/kit/src/kit.cpp:62-65)
- 3.7.2: the tab focus ring is square (prax lib/studio/kit/src/kit.cpp:326-334)
- 3.7.3: no key opens the session menu; only a click on the selected AI tab (Command-Up/Down, #996, not live) (src/view.cpp:9351-9385)
- 3.7.3: Command-W on an AI tab does nothing; no "Archive session?" (R148, main) (src/view.cpp:8002)
- 3.7.5: an AI tab with two live sessions or more appends " · " and the shown session's name cut to 12 em (R142; #985 not live) (src/view.cpp:175-176, :2058-2065; src/frame_host.cpp:1495-1507)
- 3.7.5: `window.star` upper-cases the first character of an AI's label ("rowan" shows "Rowan"), not the name as the person named it (policy/rules/client/window.star:741)
- 3.9: the "+" button is a toolkit Ghost button with square corners (prax lib/studio/kit/src/kit.cpp:50-57; src/view.cpp:2169-2174)
- 3.9: the strip row is a square full-width band (src/view.cpp:470-473, :547-548)
- 3.9: the divider and its top rule are square full-width bands (src/view.cpp:464-468, :544-545, :2227-2244)
- 3.9: the overflowing transcript panel's upper corners go square where it meets the divider (src/view.cpp:541)
- 3.12: the phone list and back bar are sized from `kLinePitch` (1.42 × 28), so a changed `ui_style.line_pitch` does not move them (src/style.h:25; src/view.cpp:1016-1206)
- 3.12: `style::kPromptPercent` 82 (shipped `prompt_style.width` supplies 98) (src/style.h:74)
- 3.12: dead built-ins survive, read by nothing: `kBubblePadY`, `kToolSize`, `kToolPitch`, `kTextScaleStep/Min/Max`, `kDefaultTextSteps`, `kOverlayStripFill` (src/style.h:29, :39-40, :50-52, :66-68, :87)
- 3.13: the knight rider bar draws a "+N" count caption in Meta, status tone, beside the lamps (R093) (src/view.cpp:5632)

## 04 Transcript

- 4.1: the server writes "The goal was not set: ...", "Could not sign in to ...", "The nexus server started again at ..." and the reply-cut-short line into the transcript (src/sync/hub.cpp:1761, :2998, :3084, :4357)
- 4.1: the server writes "Stopped." and `/compact`'s answer as notices; PR #1005 (c5f51233, a61c0a16) makes each a log line, not live in v1.0.19
- 4.1: a broken session shows Busy while its recovery is owed, not red (src/server/supervisor.cpp:555-557)
- 4.2: an overflowing panel's two upper corners are square where it meets the divider (src/view.cpp:340-342, :541)
- 4.3.2: `transcript_style.message_inks` holds one stray key, a long prompt text, "#86c5ff" (policy/rules/config.json:255-257); the target is {} (PR #1005, 7bb1eccb)
- 4.3.3: the Details toggle has no keyboard path: no binding, and the prompt takes the focus back each frame (src/view.cpp:1999-2006, :6822-6827)
- 4.3.4: v1.0.19 lacks the refused live settings edit line `ui_text.policy_refused` (PR #998, 7b8bae13) and "This tab shows no session that can be archived." (PR #944)
- 4.3.5: the window draws its own sign-in progress captions ("Signing in to …" and three more) (src/view.cpp:5392-5395); removed by PR #1005 (7bb1eccb)
- 4.3.6: `cutLine` formats `cut_prompt` from the compiled words, not the policy's (src/view.cpp:9027)
- 4.3.8: nexus's own `/compact` answers with the compaction bubble (AGENTS.md@v1.0.19 "A harness's compaction"); PR #1005 makes it write nothing
- 4.4.6: Markdown tables have square outer corners and a square header fill (src/view.cpp:3751-3765, :3832-3846)
- 4.4.8: the non-AI image text repeats `ui_text.image_named`'s format in C++ instead of reading it (src/view.cpp:4669); same words today
- 4.5.4: there is no `/agents` command
- 4.5.5: there is no `/name` command
- 4.7: find counts matches in peer talk folded away in hide mode (src/view.cpp:3900-3903)
- 4.7: find searches a tool line's raw text, not its shown label, so some matches have nothing to light (src/view.cpp:3913-3916)
- 4.8: a quiet but connected link draws "No contact with <host> for N s" as the dashboard status line (src/view.cpp:2413-2416; src/sync/client.h:28-33); removed by PR #1005 (7bb1eccb)
- 4.10: no key starts a transcript selection; `output_selection_keys` bind only once a pointer has made one (policy/rules/client/window.star:1051-1055; src/view.cpp:7827)
- 4.10: output selection steps AI blocks only; quoting a person's message, a notice, a bus message, a work group or a table cell is double-click only (src/view.cpp:7835-7837, :3850-3853, :5052-5055; src/chat_selection.cpp:260-282)
- 4.10: opening a link in the transcript or a tool line is pointer only (src/chat_selection.cpp:282-288)
- 4.10: transcript top/bottom are Command-Up/Down and Control-Up/Down (policy/rules/client/window.star:1014-1020); Command-Option-Up/Down is PR #941
- 4.11: `transcript_style.ink` default 0xf3f3f3 (src/window_app.h:154); the policy supplies "#ffffff"
- 4.11: `transcript_style.person_ink` default `ink`, 0xf3f3f3 (src/window_app.h:155); the policy supplies "#ffffff"
- 4.11: `transcript_style.panel_fill` default unset, falling back to `tab_style.fill` (src/window_app.h:158); the policy supplies "#15171b"
- 4.11: `transcript_style.command_ink` default unset (src/window_app.h:158); the policy supplies "#86c5ff"
- 4.11: `transcript_style.hidden_notice_fragments` default empty (src/window_app.h:187); the policy supplies six strings
- 4.11: `tool_inks`, `tool_previews`, `tool_prompts` default empty (src/window_app.h:223-224); the policy supplies the maps
- 4.11: docs/ui-configuration.md:93 gives `transcript_style.panel_fill` "#272728"; the policy supplies "#15171b"
- 4.11: docs/ui-configuration.md:100 and docs/policy.md:755 say file tools use "#aa79dd"; the policy's `tool_inks` supply "#86c5ff"
- 4.11: docs/ui-configuration.md:101-102 give work bubbles a chevron; the policy supplies `tool_chevron` false

## 05 Prompt entry

- 5.4 (R216): the held bubble belongs to the tab (`Tab::held`), not the session, so it stays across a session switch and all sessions of a tab share one held bubble.
- 5.2: the person's bubbles always stand beside the state row however far the bar reaches; nothing moves them to the line above past 50% of the row, and there is no `ui_style.scanner_share_percent` key (R076) (src/view.cpp:5519-5545)
- 5.2: the phone's microphone button has no key (R019) (src/view.cpp:1745-1760; policy/rules/client/window.star:743-766)
- 5.3: stale C++ fallbacks for `prompt_style` disagree with config.json, which the shipped policy supplies: fill `0x303030` (config `#272728`), text_peak 1 (1.8), caret_gap 0 (2), caret_offset_y 0 (2), caret_seconds 1.5 (1.8), caret_fall_ratio 0.5 (2) (src/window_app.h:63-70)
- 5.3: stale fallback width `style::kPromptPercent` 82; the shipped policy supplies 98 (src/style.h:74; src/window_app.h:64)
- 5.4: stale `window.star` `_prompt_style` fallbacks caret_seconds 1.5 and caret_fall_ratio 0.5; config.json supplies 1.8 and 2 (policy/rules/client/window.star:29, :32)
- 5.4: only the shown session's draft and the tab's held bubble are saved (`composers.txt`); the drafts of a tab's other sessions live in memory only and a quit or crash loses them (src/sync/mirror.h:121; src/sync/mirror.cpp:94-101; src/tab_order.h:343-380)
- 5.4: the caret's clock counts from the shown AI's last start of work, or the tab's first frame if later, not from the tab first shown (src/view.cpp:5476-5491, :5972-5977)
- 5.4: the prompt's selection fill and the code highlight past the 64th span are square (R020) (src/view.cpp:6697-6703, :6411-6413; prax lib/layout/src/layout_paint.cpp:2478-2484)
- 5.4: the comment calls the kit's frame "3 px corners"; the toolkit draws it square (src/view.cpp:1761)
- 5.5: Command-N waits for the server's state before showing the new session, sends no `ui_text.session_new_prompt` first message, and a second press prints "A new session with <AI> is being made." (R145, R147) (src/frame_host.cpp:1919-1934; src/sync/tab_sessions.cpp:19)
- 5.7: Up and Down in an empty prompt do nothing; no prompt history, and no `ui_keys.history_previous`/`history_next` or `ui_flags.prompt_history`/`prompt_history_repeat` keys (R079) (src/view.cpp:6638-6642)
- 5.7: Tab completes `/select ` rather than `/account ` (policy/rules/client/window.star:995-1012)
- 5.7: stale `hold_on_enter` fallback False; config.json supplies true (policy/rules/client/window.star:457, :609, :613, :1144)
- 5.7: with the session menu open, any key but its own closes the menu and goes on to the prompt (R134, R136) (src/frame_host.cpp:2538-2540; src/view.cpp:9323-9339)
- 5.7: Escape out of the session menu plays `sounds.cancel` (R187) (src/view.cpp:9346-9347)
- 5.7: Command-W does nothing on an AI tab; no clean-or-ask archive (R148, R149) (src/view.cpp:8002-8028)
- 5.8: a server slash command sent with Enter while the AI works goes as a Send and is written into the running turn instead of waiting unread (src/view.cpp:5915-5931; src/server/drivers.cpp:1115-1119)

## 06 Knight rider bar

- 6.2 (R216): the bar's state (sweep clock, nudge, spans, held count) is kept per tab, not per session, so every session of a tab shares one bar (`View::scanners`, keyed by `Tab::id`, src/view.h:783-796).
- 6.2: the person's bubbles always stand beside the pinned bar, however far it reaches; they never move to the line above at half the row (R076; rule owned by 05) (src/view.cpp:5518-5545)
- 6.3: a broken session shows Busy while an automatic recovery is owed (backoffs 5, 30, 120 s) and turns red only after three recoveries in ten minutes, not in the step it breaks (src/server/supervisor.cpp:555-557); fixed on main by #987
- 6.3: Command-N has no pressed look: the tab keeps the old session's cursor until a state holds the new one (src/frame_host.cpp:1044-1054, :1919-1935); fixed on main by #996
- 6.3: stale comment: `src/cursor.h:15` calls Idle "steady dark blue"; the idle cell is `prompt_style.fill` grey (src/cursor.h:15)
- 6.4: the lamp count is at most half the lamps that fit, plus one (`/ 2 + 1`), not the full row (src/view.cpp:5561-5563)
- 6.4: a `+N` caption (agents not drawn; Meta role, status tone) follows the last lamp while working; the target has no caption (src/view.cpp:5559, :5632)
- 6.4: v1.0.19 has no `/agents` command (owned by 10)
- 6.4: stale copy: `ScannerSweep::decay` 0.7 s; the shipped policy supplies `ui_style.scanner_decay_seconds` 0.35 (config.json:408), and the window always builds the struct from it (src/scanner_glow.h:85; src/view.cpp:5569-5570)
- 6.4: stale comment: the pulse floor is named "ui_style scanner_pulse_floor"; the key is `transcript_style.scanner_pulse_floor` (src/scanner_glow.h:224; src/window_app.cpp:571)
- 6.7: a cosmetic nudge on a stopped AI plays the chime only; the grey cell does not flash, because activity 0 draws every light as the prompt's fill (src/view.cpp:5575, :816)
- 6.7: stale copies: `ScannerNudge::seconds` 1.2 and `dark` 0.22; the shipped policy supplies `scanner_nudge_seconds` 0.3 and `scanner_nudge_dark_seconds` 0.055 (config.json:283-284; C++ fallback src/window_app.h:239 agrees), and the window builds the struct from them (src/scanner_glow.h:183-184; src/view.cpp:5981-5985)
- 6.7: stale comments: the nudge's dark is called the nudge sound's length (220 ms); the shipped dark is 0.055 s (src/window_app.h:237-238; src/scanner_glow.h:176)
- 6.7: stale doc: `docs/policy.md` says a take "is a send and does not flash" and that the sweep holds "briefly at each end"; the code flashes on the take and the shipped curve has no hold (docs/policy.md:1156, :1165-1166)
- 6.11: a session whose harness waits on tools or child agents (Working) is lit orange, `cursor_working_*`, not blue (src/view.cpp:7288-7289, :763)
- 6.11: a lost session's light is a solid dark-grey dot, `cursor_lost_*`, not a hollow ring (src/view.cpp:765, :7288-7289)
- 6.11: a credits-check session's light is the Down red at the top of its breath, not none (src/view.cpp:7288-7289, :766-770)
- 6.11: the stopped (and None) light is `tab_style.ink`, not the prompt's grey (src/view.cpp:7288-7289)

## 07 Cards, menus and bars

# 07 Where v1.0.19 differs

- 7.1: v1.0.19 has no Starlark-declared modal kind ("modal" missing from kPopupKinds and kModalKinds) (src/view.h:355-357, :1038-1039).
- 7.1: the ask card, vault pages, server, accounts and /logout dialogs are toolkit dialogs placed by typedDialogStyle, not the one rounded nexus card (view.cpp:1955).
- 7.2: toolkit dialogs, their title bars, close boxes, buttons, fields and rows are drawn square (view.cpp:6948, :7395-7396, :7601; prax kit_theme.h:262-263), and the modal outline on them copies the square corners (view.cpp:1435).
- 7.3: a press outside a toolkit dialog closes it with no `sounds.cancel` (prax kit_menu.cpp:826-831; dismissModal is not called).
- 7.5: the Disconnected card's outline pulses and asks for frames while `transcript_style.idle_animations` is on and reduced motion off (view.cpp:8175), against its own "still" comment (view.cpp:8170).
- 7.6: lockScreenTakes lets only plain Enter and plain Escape reach the lock card, so a rebinding of `ui_keys.confirm` or `ui_keys.dismiss` never reaches it (frame_host.cpp:2299-2301; view.cpp:7162-7164).
- 7.7: giving the ask card plays no `sounds.confirm` (view.cpp:7030-7036, :9567).
- 7.8: no key reveals the value on the vault Read page; only a pointer holding the reveal button does (view.cpp:6981-6985).
- 7.8: opening a vault name plays no `sounds.confirm` (view.cpp:6968-6969).
- 7.9: the server dialog's Enter plays no `sounds.confirm` (view.cpp:7614-7632).
- 7.9: the server placeholder is not cut with "…" to the field; the toolkit may cut it with no mark (view.cpp:7614-7632).
- 7.9: `ui_text.change_server` is pointer only (view.cpp:8799).
- 7.10: no policy modal exists; /logout opens a toolkit dialog with a close box and two buttons, Cancel and Log out (view.cpp:7412-7426, :7417-7419). Its first focus is the close box, so Enter on opening cancels and signs nothing out (see 11.5; prax kit_menu.cpp:850-855, :879-882).
- 7.10: Command-W on an AI tab does nothing; there is no archive_session question (window.star; frame_host.cpp).
- 7.11: the account command is `/select`; `/account` opens the signed-in accounts dialog (window.star:76, :1030-1035).
- 7.11: a pick in the `/select` card plays no `sounds.confirm` (view.cpp:1376-1378; frame_host.cpp startLogin), while other selector picks do (view.cpp:1368, frame_host.cpp:1558).
- 7.11: a step at a wrap end always plays `sounds.step`, including a one-row list where the light does not move (view.cpp:1536-1540).
- 7.11: R041 (undated) asks for the sign-in action as an opaque rounded white card with the email in light blue; the target follows R124 (2026-12-02), the dark account picker (`message_card.fill` "#303030", `message_card.ink` "#ffffff"); vanilla draws no separate sign-in card.
- 7.11: stale copy `centered_account_menu` False at window.star:919 and false in window_app.h (`centeredAccounts`); the shipped config.json supplies true.
- 7.11: stale copy `sign_in_on_select` False at window.star:920 and accounts.star:29, false at window_app.h:319; the shipped config.json supplies true.
- 7.4: stale copy `message_card.fill` 0xffffff at window_app.h:139; config.json supplies "#303030".
- 7.4: stale copy `message_card.ink` 0 at window_app.h:140; config.json supplies "#ffffff".
- 7.4: stale copy `message_card.side_extension` 0 at window_app.h:145; config.json supplies 20.
- 7.12: `/account` opens the accounts dialog (window.star:1033-1035); its rows are cut to `dialog_text_em` ems, which on an iPad or iPhone can run past the card (view.cpp:7447-7451).
- 7.11, 7.19: a finger's tap outside a selector or picker is swallowed; on a phone with no keyboard only a pick closes it (frame_host.cpp:2614-2617).
- 7.14: stale comment "Escape and the help keys close it" (frame_host.cpp:2557-2559); helpInput closes only on `ui_keys.dismiss` (view.cpp:9661-9670), which the target keeps.
- 7.14: stale copies of the help layout in the C++ fallback (help_sheet.h:49-53): title_size 36, intro_size 22, section_size 27, line_height 1.4, row_gap 0.45, heading_gap 0.55, group_gap 1.6, section_gap 0.9, intro_gap 2.2, margin 2.0, column_gap 2.6, key_gap 1.1, max_columns 4; window.star:337-350 supplies the body's values.
- 7.14: stale sRGB copies of help colours background, title, intro, section, heading, key_fill and rule (help_sheet.h:65-67); window.star:354-364 supplies the OKLCH values.
- 7.15: the drop menu is a separate box `account_menu.gap` (4) below the tab's highlight, not one bubble with its tab (src/account_menu.h:156; config.json `account_menu.gap`).
- 7.15: lit first and last rows are square inside the rounded menu; placeRow sets no corners (view.cpp:7200-7222, :7263-7264, :7352-7353).
- 7.15: stale comment `account_menu.mark` "shown before the current account" (account_menu.h:126); the menus draw it after the text (view.cpp:7313-7316, :7360-7363).
- 7.16: no key opens the session menu; only a click on the selected AI tab with two sessions or more (view.cpp:9351-9389); touch screens never show it, even with a hardware keyboard (view.cpp:9301).
- 7.16: Command-Up/Down scroll the transcript to its top and bottom (window.star:1014-1020).
- 7.16: the session menu's keys are hard-coded plain ArrowUp, ArrowDown, Enter, Escape, press only, no repeat (view.cpp:9317-9326); any other key closes the menu and goes on to the prompt or its binding (view.cpp:9327-9336; frame_host.cpp:2538-2540).
- 7.16: no following of tab keys while Command is held; the menu closes when its tab leaves the front (view.cpp:7236-7240).
- 7.16: opening plays `sounds.open`, the overlay's cue (view.cpp:9386).
- 7.16: a step at an end where the light does not move plays `sounds.step` (view.cpp:9345).
- 7.16: picking the shown session plays nothing (view.cpp:9312-9313).
- 7.16: Escape plays `sounds.cancel` (view.cpp:9346-9347).
- 7.16: the tab shows the shown session's label after the AI's name, " · " between, cut at 12 tab-label ems, when the AI has two live sessions or more (view.cpp:175-176, :2059-2065).
- 7.16: lights: a session waiting on tools is orange (`cursor_working_*`), a lost one a solid grey dot (`cursor_lost_*`), the stopped light `tab_style.ink` (view.cpp:7288-7289, :763-765); settled in 06 (S6).
- 7.16 (main, not v1.0.19): the following ends on releasing the Meta key, which on Windows and Linux is the Windows/Super key, not Alt (view.cpp@main:9763; prax app_win32_input.cpp:89-90, app_shared_xkb.cpp:189-195).
- 7.17: there is no Command-L and no Load (PR #986 unmerged).
- 7.20: the phone list's rows and chevron have no nexus key binding; only Tab focus reaches them (view.cpp:1045, :1067, :1165; 11.3).
- 7.24: the talk mic, the prompt mic and "Open {AI}" are tap only (view.cpp:1107, :1116, :1758).

## 08 Indicators, motion, scroll

- 8.5: v1.0.19 shows and hides the overlay at once on every platform, with no zoom or fade (opacity 0 to 1 in one step, ordered out at once; src/main.cpp:337, :370, :1272; AppKit animation off src/platform_mac.mm:448); it lacks `ui_style.overlay_show_seconds`, `overlay_hide_seconds`, `overlay_scale_from` and the toggle's motion (merged on main in #996, 21ec30c5).
- 8.3: stale C++ copies `glyphSeconds = 0.4f` and `glyphStagger = 0.055f` (src/window_app.h:226); the shipped policy supplies `glyph_seconds` 0.133333 and `glyph_stagger` 0.018333 (policy/rules/config.json:247-248).
- 8.4: stale C++ copy `personFlashSeconds = 0.45f` (src/window_app.h:227); the shipped policy supplies `person_flash_seconds` 0.15 (policy/rules/config.json:279).
- 8.11: a third copy of seven `ui_scroll` values as named constants in src/scroll_glide.h:52-66 (agree today with policy/rules/config.json:632-641, which the shipped policy supplies; only kSettlePixels and kSpringMaxSeconds are read).
- 8.12: the phone list's spring, rubber band and settle use the compiled `UiScroll{}` and scroll_glide.h's kSettlePixels/kSpringMaxSeconds, not the live `ui_scroll` (src/finger_scroll.cpp:53-54, :194).
- 8.12: the comment says a fling rests when slower than `ui_scroll.settle_speed` (10) (src/finger_scroll.h:11); the code stops it below kFlingMinSpeed 50 (src/finger_scroll.cpp:185), which the body keeps.
- 8.12: the phone list scrolls only under a finger; no key or wheel scrolls it and a focused row cannot be revealed (src/frame_host.cpp:2422-2464; src/view.cpp:1004-1020).
- 8.14: v1.0.19 has no tap-outside-a-modal-card dismissal; origin/main adds one (as Escape) with a third `kTapSlop = 10` in src/frame_host.cpp (main). No ruling makes it a target.

## 09 Sound

# 09 Where v1.0.19 differs

- 9.1: `sounds.copy` has no entry in config.json; its value lives only in C++ (window_app.h:106; also window_app.h@main:138).
- 9.2: v1.0.19 lacks shaped parts and multi-part cues (`attack_ms`, `decay_ms`, `sweep_ms`, `gap_ms`, `noise`, `parts`); it ignores those fields (src/ui_audio_cue.h:17-21; window_app.cpp:621-634).
- 9.4: v1.0.19 has 14 slots; it lacks `session_close`, `session_new`, `modal_open`, `session_menu_open`, `menu_open` and `menu_close` (window_app.cpp:628-634).
- 9.4: `sounds.cancel` is a struck falling glide 455 to 335 Hz, 65 ms, gain 0.075 (config.json:135-140), not the thin flat 285 Hz tone (R178). A v1.0.19 window that hot-reloads main's config plays a plain struck 285 Hz tone of 30 ms at 0.05 (shape fields ignored).
- 9.4: stale copies of the cancel cue's length: AGENTS.md@main:99 and docs/policy.md@main:1389 say 60 ms rising over 25 ms; the shipped config.json@main:135-142 supplies 30 ms rising over 12 ms (the owner halved it; tests/window/test_ui_audio_cue.cpp@main:297-298).
- 9.4: stale copy of the new-session cue: docs/policy.md@main:1391 says the chick then the note; the shipped config.json@main:239 supplies the note alone (R183).
- 9.4: stale copy of the modal accept/close cue: AGENTS.md@main:258 says an `own_cue` declaration plays `sounds.close`; the code plays `sounds.session_close` (view.cpp@main:9539-9545, frame_host.cpp@main:1640).
- 9.5: the overlay's `open` does not play when a show turns back a fading hide, and `close` plays on any hide of a visible window, not only one shown to the person (main.cpp:334, :1277).
- 9.5: the selected tab a close leaves plays `tab`, so Command-W on a terminal tab plays only the neighbour's tab blip and no close cue (view.cpp:7545-7550, :8001-8030) (R180).
- 9.5: Command-W on an AI's tab does nothing and plays nothing; no session archive, no "Archive session?" and no `modal_open` (view.cpp:8001-8030).
- 9.5: Command-N plays no cue (view.cpp:8043-8047) (R182).
- 9.5: the server dialog's Enter, a submitted secret, a vault name pick and the /logout dialog's Log out button play no accept cue; the `/select` card's pick plays no `confirm` (view.cpp:7417-7424, :6968-6969, :7030-7036, :7614-7632, :1376-1378) (R179).
- 9.5: the account dialog's pick plays `confirm` direct, not muted by the lock screen (view.cpp:7465-7468).
- 9.5: a press outside a toolkit dialog closes it with no `sounds.cancel` (prax kit_menu.cpp:826-831) (R179).
- 9.5: a selector or picker step at a wrap end, and in a one-row list, plays `step` though the light does not move (view.cpp:1536-1541) (R185).
- 9.5: the session menu opens with the overlay's `open` (view.cpp:9386), not the step tink (R184); it opens only by a click, with no Command-Up/Down (view.cpp:9352-9387).
- 9.5: the session menu plays `step` on every Up/Down, even when the light stays at an end (view.cpp:9344-9345) (R185).
- 9.5: a session menu pick of the shown session is silent (view.cpp:9311-9312) (R186).
- 9.5: Escape out of the session menu plays `sounds.cancel` (view.cpp:9346-9347) (R187).
- 9.8: v1.0.19 lacks `NEXUS_SILENT=1`; tests and bench runs of the window can sound (merged on main in #992, 8ce20b85).

## 10 Keys and behaviour

# 10 Where v1.0.19 differs

- 10.1: the chord parser refuses `Option`, so no Command-Option chord can bind (src/window_app.cpp:27-37).
- 10.2: Command-1 takes the board home only when the sprint tab is already selected; from another tab the page shows as it was left (src/view.cpp:1971-1984).
- 10.2: Alt-Shift-= does not zoom on Linux: the key arrives as "=" and matches no binding (policy/rules/client/window.star:270-271).
- 10.2: `window_keys` has no `previous_session`, `next_session` or Command-L entry (window.star:655-665).
- 10.3: no key opens the session menu; only a click on the selected AI tab does (src/view.cpp:9351-9389).
- 10.3: Command-N shows the new session only once the server's state holds it, and a second press meanwhile prints "A new session with <AI> is being made." (src/frame_host.cpp:1919-1934; src/sync/tab_sessions.cpp:19).
- 10.3: Command-N plays no cue and sends no `ui_text.session_new_prompt` (src/view.cpp:8043-8046).
- 10.3: Command-W on an AI tab does nothing; the AI group is not closable and there is no archive (src/view.cpp:8002-8012; window.star:689).
- 10.3: Command-L is unbound; there is no Load (window.star:655-665).
- 10.3: Tab completes after `/select `, not `/account ` (window.star:995-1012).
- 10.4: `transcript_scroll_keys` binds Command-Up/Down (not Command-Option-Up/Down) to the transcript's ends, in both copies (window.star:1015-1018, :509-511).
- 10.10: an AI selection starts only by a pointer drag or click (src/frame_host.cpp:2656-2687); a link opens only by a click or tap (:2665-2666); a transcript control acts only on a pointer press and lift (:2630-2651); a driver error's Details is pointer only (src/view.cpp:1995-2003).
- 10.11: the session menu reads plain Up, Down, Enter and Escape from C++, not `ui_keys` (src/view.cpp:9321-9326); any other key closes it and goes on, with no `session_menu_passes` (src/frame_host.cpp:2541).
- 10.11: Escape out of the session menu plays `sounds.cancel` (src/view.cpp:9346-9347).
- 10.11: there is no policy modal in the modal order (src/view.cpp:9589-9597).
- 10.11: during a tab drag, an Escape a binding holds (the find bar's close, the selection's dismiss) is that binding's and the drag goes on; the toolkit cancels a drag only on an unclaimed Escape (src/view.cpp:7521-7528).
- 10.15: the account command is `/select` (`/select <email or name>` switches, `/select` alone opens the /select card); `/account` opens the accounts dialog (window.star:174, :1028-1035).
- 10.15: `/switch` and `/login` answer naming `/select` (window.star:99).
- 10.15: there is no `/name`; a `/name` line goes to the AI as a prompt (window.star:167-194, :1144; conversation.star:50).
- 10.15: there is no `/agents`; a `/agents` line goes to the AI as a prompt (window.star:167-194; conversation.star:50).
- 10.15: `/logout` opens a toolkit dialog, not the `logout` modal (src/view.cpp:5803-5813, :7412-7426).
- 10.17: closing a terminal plays no `sounds.session_close` (src/view.cpp:8001-8028).
- 10.19: a click on a notification about a session its AI's tab does not show finds no tab (src/main.cpp:1121-1127).
- 10.20: the hotkey's show and hide are immediate, with no zoom or fade (src/overlay.cpp:13-15; 08).
- 10.20: `ui_flags` lacks `session_menu_wrap_sessions`, `session_menu_follows_tab_step`, `session_menu_repeats`, `archive_clean_session_without_asking`, `prompt_history` and `prompt_history_repeat` (policy/rules/config.json:613-625).

## 11 Toolkit

- 11.3: Tab from the prompt has no lasting effect on desktop (the prompt takes the focus back every frame), so "show details" and other kit buttons in an AI tab have no keyboard path.
- 11.5: /logout is a toolkit dialog whose close box takes the first focus: Enter or Space on opening closes it without logging out.
- 11.9: every toolkit control (buttons, fields, the text area, menus, popovers, dialog cards, tabs, panels) is drawn with square corners.
- 11.3: the focus ring is a square outline.
- 11.4: every button's corners and fills are square.
- 11.5: the dialog card and the account popover have square corners.
- 11.6: an unchosen tab's hover and press fills are square full rectangles.
- 11.9: text highlights (selection, find match, code highlight) are square rectangles per line piece.
- 11.10: in the /select card an unselected account (caption role, never wraps) runs past the card's edge.
- 11.12: on macOS, pressing or releasing a modifier alone no longer asks the system whether the event is a key repeat (v1.0.19's toolkit asked, and the system raised an error); nothing else in the toolkit differs (main).
