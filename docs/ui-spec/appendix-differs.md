# Appendix: where v1.0.23 differs

Line numbers are v1.0.23 (tag v1.0.23, commit db859191) throughout; prax paths are the toolkit v1.0.23 pins (77764d7c), whose kit and layout sources are those of c99549fe. The body of the spec describes what to build: the owner's newest ruling where one exists, otherwise the live v1.0.23 behaviour. Each line here is one place where the live build, or a stale copy of a value in it, differs from that target.

## 00 Principles

- 0.2.2: only what each AI tab shows now is saved (`composers.txt`, by server and AI name); the draft and the held bubble of a session no tab shows live in memory only (`Mirror::drafts_`, `Mirror::helds_`), and a quit or crash loses them (src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360)
- 0.2.4: the session menu's light while the harness waits on tools is `ui_style.cursor_working_*` (an orange, config.json:503-505), not the AI's blue (src/view.cpp:764, :7547-7548)
- 0.2.4: the session menu's light for a lost link is a solid grey dot from `ui_style.cursor_lost_*`, not a hollow outline (src/view.cpp:767, :7547-7548)
- 0.2.4: the session menu's stopped light is `tab_style.ink`, a second grey beside the idle cell's `prompt_style.fill` (src/view.cpp:7547-7548, :811)
- 0.2.5, 7.1, 11.5 (R229): no guard test refuses a toolkit dialog (tests/: no test names prKitDialog or dialogCard)
- 0.2.5, 7.1, 11.5 (R229): the window still draws the toolkit's dialog (title bar, close box, body) for Load, the accounts list, the vault's pages and the server dialog (src/view.cpp:7849-7867 dialogCard; :7990-7993 archivedDialog; :7659 accountDialog; :7120 secretDialog; :8055 serverDialog)
- 0.2.6: the transcript panel's two upper corners go square whenever the transcript overflows (src/view.cpp:538, :5266-5275)
- 0.2.6: toolkit buttons, fields and menu items outside a card are square (`kPrKitRadius` unused; prax lib/studio/kit/include/pr/kit_theme.h:262-263), including the account control under an AI's title (src/view.cpp:1901-1912); only cards and the controls in them are rounded (src/view.cpp:7896-7919)
- 0.2.6: text highlights (selection, find matches) are square (prax lib/layout/src/layout_paint.cpp:2478-2484; src/view.cpp:4092-4094, :6603-6606)
- 0.2.12: no keyboard path opens a transcript link (src/chat_selection.cpp:286-287), the Details toggle (src/view.cpp:2013-2033; Tab from the prompt is refocused each frame, src/view.cpp:6989-6994), a partial-message selection (src/chat_selection.cpp:254-283), a table-cell quote (src/view.cpp:3930), iOS "Change server" (src/view.cpp:9327-9332) or the phone's microphones (src/view.cpp:1772-1785, :1131-1135)
- 0.2.12: no list filters as the person types (none in src/view.cpp or src/account_picker.h)
- 0.2.12: Shift-Up/Down select messages only once a click has made a selection, so the double-click quote has no complete keyboard path (policy/rules/client/window.star:756, :1198-1200)
- 0.2.12: Alt-Shift-= does not zoom on Linux: the key arrives as "=" and matches no binding (policy/rules/client/window.star:767-768, :369-370)
- 0.2.17: switching sessions clears the transcript selection and does not restore it; the kept output state is the scroll, hide-mode anchor, open details and find query only (src/view.h:919-924; src/view.cpp:2313-2358)
- 0.2.17: find comes back with its query only; which match was current is not kept, the matches are searched again (src/view.h:923; src/view.cpp:2313-2358; src/transcript_find.h:65)
- 0.3: `ui_style.cursor_idle_*` (config.json:506-508, a blue) draws nothing, and src/cursor.h:15 still calls Idle "steady dark blue"
- 0.3: `ui_style.cursor_lost_*` colours only the session menu's lost light (src/view.cpp:767, :7547-7548)
- 0.3: stale copy: docs/ui-configuration.md:113 says file tools use `#aa79dd` and shell lines orange `#dc7334`; the shipped `transcript_style.tool_inks.*` and `command_ink` are the AI's light blue (config.json:293, :347-368), which wins
- 0.3: stale copy: AGENTS.md:282 says the sign-in card is white; shipped `message_card.fill` is dark grey with white ink (config.json:99-100; window.star:1055), which wins
- 0.3: `message_card.email_ink` ships a mid blue, not the AI's light blue (config.json:97)
- 0.5.3 (R220): a refused live edit is drawn on screen, one `ui_text.policy_refused` line under the transcript (src/view.cpp:8258-8263; src/window_app.cpp:1545-1559)
- 0.5.5: only the modal has one generic builder, declared in window.star (src/view.cpp:7921-7928; window.star:294-313); every menu and bubble is still built per feature in src/view.cpp

## 01 Customizing

- 1 (R213): the person applies a policy edit by typing `nexus-policy apply client <dir>`. Build this: through the AI.
- 1 (R213): on a phone, "Change server" reopens the Server dialog to change the kept server address, a configuration by UI (7.9). Build this: through the AI. The first entry, before any server and so any AI is reachable, stays a dialog.
- 1.1: the client home's file list omits policy.bundle.json, ui-layer.json and ui-layer-history.jsonl (src/client_home.h:5-17)
- 1.3: a `who` of only spaces passes the server's check and is refused by the layer as "the request needs \"who\"", not with the server's "say who asked" text (src/server/ui_call.cpp:75-79; policy/native/src/ui_layer.rs:203-209)
- 1.4 (R228): `help_keys` is a window setting the layer accepts (policy/native/src/ui_layer.rs:24; window.star:568, :938)
- 1.4: `show` does not print the default of a key only window.star holds (policy/native/src/ui_layer.rs:269-297)
- 1.5: docs say the validator refuses "an unknown key" and gives "the reason"; code accepts unknown fields in prompt_style, sounds, tab_style, account_menu, message_card and unknown window_keys actions, and gives one generic reason that names neither key nor value (docs/ui-configuration.md:23-25, :71-72; src/window_app.cpp:1150; window.star:804-819)
- 1.6 (R220): a refused live client edit (a bundle or hand-edited layer the window cannot take) is drawn on screen, one `ui_text.policy_refused` line under the transcript that the next key clears, against R220 (nothing drawn; the reason to the log and the requester only) (src/view.cpp:8258-8263; src/window_app.cpp:1545-1559; src/window_app.h:395-399; policy/rules/config.json:584)
- 1.6 (R220): AGENTS.md still tells the on-screen line as the rule ("says why on screen in one short line (`ui_text.policy_refused`)") (AGENTS.md:51-55)
- 1.8: stale copy: ui_layer.rs names AGENTS.md's section "How nexus behaves (locked: the owner's decisions)"; AGENTS.md's heading is "How nexus behaves (the owner's decisions: ...)" with no "locked" (policy/native/src/ui_layer.rs:36; AGENTS.md:98)

## 02 Words

- 2.2: while a device sign-in waits for the vendor page it shows the hand-built progress line "Waiting for the <provider> sign-in page from the server…", which the target drops (R123) (src/frame_host.cpp:573-574).
- 2.2: stale copies of `ui_text.sign_in_other_window` ("This sign-in is open in another nexus window.") and `ui_text.sign_in_other_tab` ("Continue this sign-in in the tab that started it.") as C++ literals; a reworded key does not reach them; config.json supplies the value (src/frame_host.cpp:1241, :1438, :1245).
- 2.3: the system unlock reason is "unlock nexus" on macOS and Windows and "Unlock nexus" on iOS (src/lock_mac.mm:67, src/lock_win.cpp:73, src/lock_ios.mm:60).
- 2.4: "Finish selecting the account before signing out." says sign out where the target says log out (src/frame_host.cpp:1962).
- 2.4: `src/account_menu.h:34` `kSignInAnotherRow` copies `ui_text.sign_in_another` ("Log in to a new account…") and `account_menu.h:67` builds a row from the copy; the drawn rows read the key (src/view.cpp:7595, :7617, :7704).
- 2.6: `close_session` copied as `_CLOSE_SESSION` in window.star (same words; config.json supplies the value) (window.star:242-245).
- 2.7: `cutLine` reads the compiled `UiText{}.cut_prompt`, not the live key (src/view.cpp:9561; the window uses the live key at :9588).
- 2.7: "32 KB" in `ui_text.combined_message_limit` and `cut_prompt` against "32 KiB" (src/frame_host.cpp:1927) and "KiB" (src/sync/client.cpp:76-77); the text does not follow the prompt limit (src/view.h:1205).
- 2.7: `ui_text.cut_prompt` has no singular: "1 of 1 bytes were left out" (config.json:581).
- 2.7: a refused live client policy edit shows `ui_text.policy_refused` ("Settings edit refused: {why}. The last good settings stay.") on screen as the problem line; the target shows nothing and gives the reason to the log and the requesting AI only (R220) (src/view.cpp:8262; src/window_app.h:395-399; src/window_app.cpp:1547; policy/rules/config.json:584).
- 2.8: an over-limit text paste says the literal "The paste exceeds the 32 MiB attachment limit." in place of `ui_text.clipboard_size` (src/frame_host.cpp:3076).
- 2.9: `ui_text.image_named` "{alt} ({path})" is hand-built a second time for non-AI messages (src/view.cpp:4767).
- 2.9: the Details button has no lasting keyboard path on desktop (src/view.cpp:6989-6994).
- 2.10: friend notes are still delivered into the conversation as a bus entry from "friends" (R095) (src/sync/hub.cpp:1165).
- 2.12: the value reveals only while a pointer holds "Hold to reveal"; no key reveals (src/view.cpp:7155-7156).
- 2.12: `window.star:_COMMAND_PROBLEMS[/secrets]` copies `ui_text.secrets_usage` (same words; config.json supplies the value) (window.star:150).
- 2.12: the secret ask line prefixes "<asker>: " in C++ (src/view.cpp:10386).
- 2.17: `window.star:menu_rows.hide_mode` "Hide mode" copies `ui_text.hide_mode_item` (window.star:912); `window.star:picker.heading` "Model"/"Effort" copies `ui_text.model_item_unknown`/`effort_item_unknown` (window.star:1113).
- 2.19: `src/hotkey_portal.cpp:25` "Show or hide nexus" copies the help key row overlay text (window.star:567).
- 2.20: `_COMMAND_PROBLEMS[/logout]` says "/logout takes nothing after it: it signs out of this conversation's account.", not "logs out" (policy/rules/client/window.star:149).
- 2.21, 7.14 (R228): the help sheet's Essentials group has a "Show help" row naming the help key (window.star:410, :568-569)
- 2.21, 7.14, 10.2 (R228): Command-Shift-/ (Command-?; Alt-Shift-/ on Linux and Windows) opens the help sheet from any tab; the target binds no key to help (policy/rules/client/window.star:337, :938-939)
- 2.21: `command_help["/logout"]` "Log out" (window.star:86) is the same words as `ui_text.sign_out_title`.

## 03 Chrome

- 3.1 (R220): a refused live client-policy edit is drawn on screen (`ui_text.policy_refused`); the target draws nothing (src/view.cpp:8258-8263; src/window_app.cpp:1545-1559)
- 3.2.4: phone list rows and the back chevron are touch only in practice: no tab key closes the list (`view.phoneMenu` is cleared only by a tap) and no key goes back (src/view.cpp:1064-1067, :1086-1089, :1184)
- 3.4: the `--screenshot --windowed` default size is a literal {1000, 780}, not `ui_style.window_width`/`window_height` (src/main.cpp:2290)
- 3.5: the phone and tablet window extent is a literal {1000, 780} (src/main_ios.cpp:759, src/main_android.cpp:831); `board.initialExtent` literals too (src/main.cpp:845, src/main_ios.cpp:378, src/main_android.cpp:560)
- 3.6: `style::kBackground` 0x181818 survives, read by nothing (shipped `ui_colors.background` #0c0f13); src/terminals.h:6 still names it (src/style.h:81)
- 3.7: `TabStyle.fill` fallback 0x1b1b1b (shipped policy supplies #000000) (src/window_app.h:86)
- 3.7.1: the terminal's room subtracts a literal 2 for the divider, not `ui_style.tab_divider_height` (src/view.cpp:7791)
- 3.7.2: unchosen tab hover and press fills are the toolkit's square full rectangles (prax lib/studio/kit/src/kit.cpp:62-65)
- 3.7.2: the tab focus ring is square (prax lib/studio/kit/src/kit.cpp:326-334)
- 3.7.5: `window.star` upper-cases the first character of an AI's label ("rowan" shows "Rowan"), not the name as the person named it (policy/rules/client/window.star:879)
- 3.9: the "+" button is a toolkit Ghost button with square corners (prax lib/studio/kit/src/kit.cpp:50-57; src/view.cpp:2189-2194)
- 3.9: the strip row is a square full-width band (src/view.cpp:467-470, :544-545)
- 3.9: the divider and its top rule are square full-width bands (src/view.cpp:461-465, :541-542, :2247-2264)
- 3.9: the overflowing transcript panel's upper corners go square where it meets the divider (src/view.cpp:538)
- 3.12: the phone list and back bar are sized from `kLinePitch` (1.42 × 28), so a changed `ui_style.line_pitch` does not move them (src/style.h:25; src/view.cpp:1035-1225)
- 3.12: `style::kPromptPercent` 82 (shipped `prompt_style.width` supplies 98) (src/style.h:74)
- 3.12: dead built-ins survive, read by nothing: `kBubblePadY`, `kToolSize`, `kToolPitch`, `kTextScaleStep/Min/Max`, `kDefaultTextSteps`, `kOverlayStripFill` (src/style.h:29, :39-40, :50-52, :66-68, :87)

## 04 Transcript

- 4.2: an overflowing panel's two upper corners are square where it meets the divider (src/view.cpp:337-339, :538)
- 4.2: switching sessions clears the transcript selection and does not restore it (src/view.cpp:2313-2358)
- 4.3.3: the Details toggle has no keyboard path: no binding, and the prompt takes the focus back each frame (src/view.cpp:2026-2033, :6989-6994)
- 4.3.4 (R220): the refused live settings edit is drawn as a problem line (`ui_text.policy_refused`); the target draws nothing (src/view.cpp:8258-8263)
- 4.3.6: `cutLine` formats `cut_prompt` from the compiled words, not the policy's (src/view.cpp:9561)
- 4.4.8: the non-AI image text repeats `ui_text.image_named`'s format in C++ instead of reading it (src/view.cpp:4767); same words today
- 4.7: find counts matches in peer talk folded away in hide mode (src/view.cpp:3994-3997)
- 4.7: find searches a tool line's raw text, not its shown label, so some matches have nothing to light (src/view.cpp:4007-4010)
- 4.10: no key starts a transcript selection; `output_selection_keys` bind only once a pointer has made one (policy/rules/client/window.star:1198-1200; src/view.cpp:8295-8296)
- 4.10: output selection steps AI blocks only; quoting a person's message, a notice, a bus message, a work group or a table cell is double-click only (src/view.cpp:8304-8306, :3928-3931, :5150-5153; src/chat_selection.cpp:260-282)
- 4.10: opening a link in the transcript or a tool line is pointer only (src/chat_selection.cpp:282-288)
- 4.11: `transcript_style.ink` default 0xf3f3f3 (src/window_app.h:197); the policy supplies "#ffffff"
- 4.11: `transcript_style.person_ink` default `ink`, 0xf3f3f3 (src/window_app.h:198); the policy supplies "#ffffff"
- 4.11: `transcript_style.panel_fill` default unset, falling back to `tab_style.fill` (src/window_app.h:201); the policy supplies "#15171b"
- 4.11: `transcript_style.command_ink` default unset (src/window_app.h:201); the policy supplies "#86c5ff"
- 4.11: `transcript_style.hidden_notice_fragments` default empty (src/window_app.h:233); the policy supplies six strings
- 4.11: `tool_inks`, `tool_previews`, `tool_prompts` default empty (src/window_app.h:269-270); the policy supplies the maps
- 4.11: docs/ui-configuration.md:106 gives `transcript_style.panel_fill` "#272728"; the policy supplies "#15171b"
- 4.11: docs/ui-configuration.md:113 and docs/policy.md:783-784 say file tools use "#aa79dd"; the policy's `tool_inks` supply "#86c5ff"
- 4.11: docs/ui-configuration.md:114-115 give work bubbles a chevron; the policy supplies `tool_chevron` false

## 05 Prompt entry

- 5.2: the phone's microphone button has no key (R019) (src/view.cpp:1772-1787; policy/rules/client/window.star:881-904)
- 5.3: stale C++ fallbacks for `prompt_style` disagree with config.json, which the shipped policy supplies: fill `0x303030` (config `#272728`), text_peak 1 (1.8), caret_gap 0 (2), caret_offset_y 0 (2), caret_seconds 1.5 (1.8), caret_fall_ratio 0.5 (2) (src/window_app.h:98-105)
- 5.3: stale fallback width `style::kPromptPercent` 82; the shipped policy supplies 98 (src/style.h:74; src/window_app.h:99)
- 5.4: stale `window.star` `_prompt_style` fallbacks caret_seconds 1.5 and caret_fall_ratio 0.5; config.json supplies 1.8 and 2 (policy/rules/client/window.star:29, :32)
- 5.4: only what each AI tab shows now is saved (`composers.txt`, by server and AI name): the draft and the held bubble of a session no tab shows live in memory only (`Mirror::drafts_`, `Mirror::helds_`), and a quit or crash loses them (src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360)
- 5.4: the caret's clock counts from the shown AI's last start of work, or the tab's first frame if later, not from the tab first shown (src/view.cpp:5681-5696, :6139-6144)
- 5.4: the prompt's selection fill and the code highlight past the 64th span are square (R020) (src/view.cpp:6864-6870, :6578-6580; prax lib/layout/src/layout_paint.cpp:2478-2484)
- 5.4: the comment calls the kit's frame "3 px corners"; the toolkit draws it square (src/view.cpp:1788)
- 5.7: stale `hold_on_enter` fallback False; config.json supplies true (policy/rules/client/window.star:557, :720, :724, :1296)
- 5.8: a server slash command sent with Enter while the AI works goes as a Send and is written into the running turn instead of waiting unread (src/view.cpp:6080-6100; src/server/drivers.cpp:1228-1232)

## 06 Knight rider bar

- 6.3: stale comment: `src/cursor.h:15` calls Idle "steady dark blue"; the idle cell is `prompt_style.fill` grey (src/cursor.h:15)
- 6.4: stale copy: `ScannerSweep::decay` 0.7 s; the shipped policy supplies `ui_style.scanner_decay_seconds` 0.35 (config.json:468), and the window always builds the struct from it (src/scanner_glow.h:85; src/view.cpp:5784-5785)
- 6.4: stale comment: the pulse floor is named "ui_style scanner_pulse_floor"; the key is `transcript_style.scanner_pulse_floor` (src/scanner_glow.h:224; src/window_app.cpp:672)
- 6.7: stale copies: `ScannerNudge::seconds` 1.2 and `dark` 0.22; the shipped policy supplies `scanner_nudge_seconds` 0.3 and `scanner_nudge_dark_seconds` 0.055 (config.json:339-340; C++ fallback src/window_app.h:288 agrees), and the window builds the struct from them (src/scanner_glow.h:183-184; src/view.cpp:6148-6152)
- 6.7: stale comments: the nudge's dark is called the nudge sound's length (220 ms); the shipped dark is 0.055 s (src/window_app.h:286-287; src/scanner_glow.h:176)
- 6.7: stale doc: `docs/policy.md` says a take "is a send and does not flash" and that the sweep holds "briefly at each end"; the code flashes on the take and the shipped curve has no hold (docs/policy.md:1218, :1208)
- 6.11: a session whose harness waits on tools or child agents (Working) is lit orange, `cursor_working_*`, not blue (src/view.cpp:7547-7548, :764)
- 6.11: a lost session's light is a solid dark-grey dot, `cursor_lost_*`, not a hollow ring (src/view.cpp:767, :7547-7548)
- 6.11: a credits-check session's light is the Down red at the top of its breath, not none (src/view.cpp:7547-7548, :768-774)
- 6.11: the stopped (and None) light is `tab_style.ink`, not the prompt's grey (src/view.cpp:7547-7548)

## 07 Cards, menus and bars

- 7.13 (R229, Rowan 2026-12-05): the limit offer is a caption bubble with two toolkit buttons where the prompt stands, not a selection dialog (src/view.cpp:1227, :9280).
- 7.14 (R229, Rowan 2026-12-05): the help sheet draws a close box (the dismiss key's pill and `help.close_text`); a finger lifted on it is Escape; `/help` typed while it shows does not close it (src/view.cpp:9154-9160).
- 7.3: a press outside the vault, server or accounts dialog, or Load, closes it with no `sounds.cancel` (src/view.cpp:7124-7130, :8060-8063, :7665-7671, :7995-7999; prax kit_menu.cpp:823-831).
- 7.4: stale copy `message_card.fill` 0xffffff at window_app.h:182; config.json supplies "#303030".
- 7.4: stale copy `message_card.ink` 0 at window_app.h:183; config.json supplies "#ffffff".
- 7.4: stale copy `message_card.side_extension` 0 at window_app.h:188; config.json supplies 20.
- 7.6: lockScreenTakes lets only plain Enter and plain Escape reach the lock card, so a rebinding of `ui_keys.confirm` or `ui_keys.dismiss` never reaches it (frame_host.cpp:2573-2575; view.cpp:7336-7338).
- 7.8, 9.5 (R229): the vault's Names page plays no `sounds.dialog` on show and no `sounds.step` on a move (src/view.cpp:7098-7150)
- 7.8 (R229): the vault's Names page is a toolkit dialog with a button per name (Tab focus, the selected one focused), not the selection dialog; the Read page's reveal is a toolkit button (src/view.cpp:7120, :7143, :7153-7154)
- 7.8: no key reveals the value on the vault Read page; only a pointer holding the reveal button does (view.cpp:7153-7157).
- 7.9 (R229): the server dialog is a toolkit dialog (title bar "Server", close box) holding a toolkit text field, not the rounded modal with a field (src/view.cpp:8041-8098)
- 7.9: `ui_text.change_server` is pointer only (view.cpp:9330).
- 7.11, 7.19 (R229): the selection dialog does not scroll: a list taller than the cap runs out of the card (src/view.cpp:1521-1532; no scroll container in accountSelector)
- 7.11: R041 (undated) asks for the sign-in action as an opaque rounded white card with the email in light blue; the target follows R124 (2026-12-02), the dark account picker (`message_card.fill` "#303030", `message_card.ink` "#ffffff"); vanilla draws no separate sign-in card.
- 7.11: stale copy `centered_account_menu` False at window.star:1057 and false in window_app.h:371 (`centeredAccounts`); the shipped config.json supplies true.
- 7.11: stale copy `sign_in_on_select` False at window.star:1058 and accounts.star:29, false at window_app.h:372; the shipped config.json supplies true.
- 7.11: a pick in the `/account` card (a `login:` row) plays no `sounds.confirm`, while other selector picks do (src/view.cpp:1396-1398, :1386; src/frame_host.cpp:1563, :1403, :1763).
- 7.12, 9.5 (R229): the accounts list plays no `sounds.dialog` on show and no `sounds.step` (src/view.cpp:7633-7716)
- 7.12 (R229): the accounts list is a toolkit dialog with a toolkit menu inside: Tab reaches the rows, Enter or Space picks, no arrows; rows cut to `account_menu.dialog_text_em` (src/view.cpp:7659, :7691-7712)
- 7.14 (R228): stale copies: docs name the help key as the way in (docs/policy.md:239; docs/ui-configuration.md:606-607, :631, :667; docs/windows.md:101; src/help_sheet.h:1; src/view.h:462; src/view.cpp:8449)
- 7.14: stale copies of the help layout in the C++ fallback (help_sheet.h:49-53): title_size 36, intro_size 22, section_size 27, line_height 1.4, row_gap 0.45, heading_gap 0.55, group_gap 1.6, section_gap 0.9, intro_gap 2.2, margin 2.0, column_gap 2.6, key_gap 1.1, max_columns 4; window.star:437-450 supplies the body's values.
- 7.14: stale sRGB copies of help colours background, title, intro, section, heading, key_fill and rule (help_sheet.h:65-67); window.star:454-464 supplies the OKLCH values.
- 7.15: `account_menu.dialog_text_em` is read only by the toolkit dialogs the target removes (src/view.cpp:7701, :8013)
- 7.15: stale comment `account_menu.mark` "shown before the current account" (account_menu.h:134); the menus draw it after the text (view.cpp:7572-7575, :7622-7625).
- 7.16 (R228): `session_menu_passes` ships with "help" in it (window.star:802)
- 7.16: lights: a session waiting on tools is orange (`cursor_working_*`), a lost one a solid grey dot (`cursor_lost_*`), the stopped light `tab_style.ink` (view.cpp:7547-7548, :764, :767); settled in 06 (S6).
- 7.17, 9.5 (R229): Load plays no `sounds.dialog` on show, no `sounds.step` on a move and no `sounds.confirm` on a load (src/frame_host.cpp:2876-2889; src/view.cpp:8031-8035)
- 7.17 (R229, R159): Command-L again while Load is open does nothing (Load takes every key) instead of moving the light (src/frame_host.cpp:2852-2891)
- 7.17 (R229): a press outside Load closes it (the toolkit's dismissal), where the selection dialog swallows it (src/view.cpp:7994-7998)
- 7.17 (R229): Load's rows are cut with "…" to `account_menu.dialog_text_em` ems (src/view.cpp:8013-8024)
- 7.17 (R229): Load shows at most 8 rows (fixed) rather than as many as the selection dialog's height cap allows (src/view.h:348; src/frame_host.cpp:2859-2876)
- 7.17 (R229): Load's Up/Down stop at the ends instead of wrapping (src/frame_host.cpp:2878-2883)
- 7.17 (R229): Load is a toolkit dialog titled "Archived sessions" with a close box; its rows are toolkit buttons (lit row Primary, others Ghost, small), not the selection dialog's rows (src/view.cpp:7990-7993, :8026-8030)
- 7.17: typing in Load does nothing; it does not filter the list (R159) (src/frame_host.cpp:2852-2884).
- 7.17: a load from Load (Enter or a click on a row) plays no `sounds.confirm` (R179) (src/frame_host.cpp:2876-2880; src/view.cpp:8035-8038).
- 7.20: the phone list's rows and chevron have no nexus key binding; only Tab focus reaches them (view.cpp:1064, :1086, :1184; 11.3).
- 7.24: the talk mic, the prompt mic and "Open {AI}" are tap only (view.cpp:1126, :1135, :1785).

## 08 Indicators, motion, scroll

- 8.3: stale C++ copies `glyphSeconds = 0.4f` and `glyphStagger = 0.055f` (src/window_app.h:275); the shipped policy supplies `glyph_seconds` 0.133333 and `glyph_stagger` 0.018333 (policy/rules/config.json:303-304).
- 8.4: stale C++ copy `personFlashSeconds = 0.45f` (src/window_app.h:276); the shipped policy supplies `person_flash_seconds` 0.15 (policy/rules/config.json:335).
- 8.11: a third copy of seven `ui_scroll` values as named constants in src/scroll_glide.h:52-66 (agree today with policy/rules/config.json:703-712, which the shipped policy supplies; only kSettlePixels and kSpringMaxSeconds are read).
- 8.12: the comment says a fling rests when slower than `ui_scroll.settle_speed` (10) (src/finger_scroll.h:11); the code stops it below kFlingMinSpeed 50 (src/finger_scroll.cpp:185; src/finger_scroll.h:35), which the body keeps.
- 8.12: the phone list scrolls only under a finger; no key or wheel scrolls it and a focused row cannot be revealed (src/frame_host.cpp:2697-2739; src/view.cpp:1023-1039).
- 8.14: a tap outside a picker's or modal's card closes it as Escape does, with a third copy of the 10 px slop as a local `kTapSlop` (src/frame_host.cpp:2953-2959; also :2599 and src/soft_keyboard.h:48); no ruling makes it a target.

## 09 Sound

- 9.1: `sounds.copy` has no entry in config.json; its value lives only in C++ (src/window_app.h:140).
- 9.4: stale copies of the cancel cue's length: AGENTS.md:115 and docs/policy.md:1420 say 60 ms rising over 25 ms; the shipped config.json:137-144 supplies 30 ms rising over 12 ms.
- 9.4: stale copy of the new-session cue: docs/policy.md:1422 says the chick then the note; the shipped config.json:241-247 supplies the note alone (R183).
- 9.5: a load from Load (Enter or a click) plays no accept cue, and a press outside Load closes it silently (R179) (src/frame_host.cpp:2876-2880; src/view.cpp:7995-7999, :8035-8038).
- 9.5: the `/account` card's pick plays no `confirm` (R179) (src/view.cpp:1396-1398).

## 10 Keys and behaviour

- 10.2: Command-1 takes the board home only when the sprint tab is already selected; from another tab the page shows as it was left (src/view.cpp:1998-2011).
- 10.2: Alt-Shift-= does not zoom on Linux: the key arrives as "=" and matches no binding (policy/rules/client/window.star:767-768, :369-370).
- 10.10: an AI selection starts only by a pointer drag or click (src/frame_host.cpp:3006-3037); a link opens only by a click or tap (:3015-3016); a transcript control acts only on a pointer press and lift (:2980-3001); a driver error's Details is pointer only (src/view.cpp:2022-2030).
- 10.11: during a tab drag, an Escape a binding holds (the find bar's close, the selection's dismiss) is that binding's and the drag goes on; the toolkit cancels a drag only on an unclaimed Escape (src/view.cpp:7774-7781).

## 11 Toolkit

- 11.3: Tab from the prompt has no lasting effect on desktop (the prompt takes the focus back every frame), so "show details" and other kit buttons in an AI tab have no keyboard path (src/view.cpp:6989-6994).
- 11.3: the focus ring is a square outline (prax lib/studio/kit/src/kit.cpp:326-334).
- 11.4: the vault's names and reveal and Load's rows are toolkit buttons inside a modal (src/view.cpp:7143, :7153, :8026)
- 11.4: a button's corners and fills are square outside a card (prax lib/studio/kit/include/pr/kit_theme.h:262-263).
- 11.5: the account popover under an AI's title has square corners (src/view.cpp:1921; it is no popup the window rounds).
- 11.6: an unchosen tab's hover and press fills are square full rectangles (prax lib/studio/kit/src/kit.cpp:62-65).
- 11.9: toolkit controls outside a card (buttons, fields, the text area, the account popover, tabs, panels) are drawn with square corners; nexus rounds only the cards and what paints inside them (src/view.cpp:7896-7919).
- 11.9: text highlights (selection, find match, code highlight) are square rectangles per line piece (prax lib/layout/src/layout_paint.cpp:2478-2484).
- 11.10: in the `/account` card an unselected account (caption role, never wraps) runs past the card's edge (src/view.cpp:173, :1558).
