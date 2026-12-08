# Appendix: where v1.0.35 differs

Line numbers are v1.0.35 (tag v1.0.35, commit ac4191e3) throughout; prax paths are the toolkit v1.0.35 pins (77764d7c, CMakeLists.txt:148). The body of the spec describes what to build: the owner's newest ruling where one exists, otherwise the live v1.0.35 behaviour. Each line here is one place where the live build, or a stale copy of a value in it, differs from that target.

## 00 Principles

- 0.2.2: only what each AI tab shows now is saved (`composers.txt`, by server and AI name); the draft and the held bubble of a session no tab shows live in memory only (`Mirror::drafts_`, `Mirror::helds_`), and a quit or crash loses them (src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360)
- 0.2.4: the session menu's light while the harness waits on tools is `ui_style.cursor_working_*` (an orange, config.json:504-506), not the AI's blue (src/view.cpp:765, :7630-7631)
- 0.2.4: the session menu's light for a lost link is a solid grey dot from `ui_style.cursor_lost_*`, not a hollow outline (src/view.cpp:768, :7630-7631)
- 0.2.4: the session menu's stopped light is `tab_style.ink`, a second grey beside the idle cell's `prompt_style.fill` (src/view.cpp:7630-7631, :812)
- 0.2.5, 7.1, 11.5 (R229): no guard test refuses a toolkit dialog (tests/: no test names prKitDialog or dialogCard)
- 0.2.5, 7.1, 11.5 (R229): the window still draws the toolkit's dialog (title bar, close box, body) for the accounts list, the vault's pages and the server dialog (src/view.cpp:7932-7950 dialogCard; :7742 accountDialog; :7203 secretDialog; :8084 serverDialog; Load moved to accountSelector + selectorModalCard in PR #1045)
- 0.2.6: the transcript panel's two upper corners go square whenever the transcript overflows (src/view.cpp:539, :5307-5316)
- 0.2.6: toolkit buttons, fields and menu items outside a card are square (`kPrKitRadius` unused; prax lib/studio/kit/include/pr/kit_theme.h:262-263), including the account control under an AI's title (src/view.cpp:1942-1953); only cards and the controls in them are rounded (src/view.cpp:7979-8002)
- 0.2.6: text highlights (selection, find matches) are square (prax lib/layout/src/layout_paint.cpp:2478-2484; src/view.cpp:4133-4135, :6686-6689)
- 0.2.12: no keyboard path opens a transcript link (src/chat_selection.cpp:286-287), the Details toggle (src/view.cpp:2054-2074; Tab from the prompt is refocused each frame, src/view.cpp:7072-7077), a partial-message selection (src/chat_selection.cpp:254-283), a table-cell quote (src/view.cpp:3971), iOS "Change server" (src/view.cpp:9386-9391) or the phone's microphones (src/view.cpp:1813-1826, :1136-1140)
- 0.2.12: Shift-Up/Down select messages only once a click has made a selection, so the double-click quote has no complete keyboard path (policy/rules/client/window.star:757, :1222-1224)
- 0.2.12: Alt-Shift-= does not zoom on Linux: the key arrives as "=" and matches no binding (policy/rules/client/window.star:768-769, :370-371)
- 0.2.17: switching sessions clears the transcript selection and does not restore it; the kept output state is the scroll, hide-mode anchor, open details and find query only (src/view.h:926-931; src/view.cpp:2354-2399)
- 0.2.17: find comes back with its query only; which match was current is not kept, the matches are searched again (src/view.h:930; src/view.cpp:2354-2399; src/transcript_find.h:65)
- 0.3: `ui_style.cursor_idle_*` (config.json:507-509, a blue) draws nothing, and src/cursor.h:15 still calls Idle "steady dark blue"
- 0.3: `ui_style.cursor_lost_*` colours only the session menu's lost light (src/view.cpp:768, :7630-7631)
- 0.3: stale copy: docs/ui-configuration.md:115 says file tools use `#aa79dd` and shell lines orange `#dc7334`; the shipped `transcript_style.tool_inks.*` and `command_ink` are the AI's light blue (config.json:294, :348-369), which wins
- 0.3: stale copy: AGENTS.md:290 says the sign-in card is white; shipped `message_card.fill` is dark grey with white ink (config.json:99-100; window.star:1054), which wins
- 0.3: `message_card.email_ink` ships a mid blue, not the AI's light blue (config.json:97)
- 0.5.5: only the modal has one generic builder, declared in window.star (src/view.cpp:8004-8011; window.star:296-315); every menu and bubble is still built per feature in src/view.cpp

## 01 Customizing

- 1 (R213): the person applies a policy edit by typing `nexus-policy apply client <dir>`. Build this: through the AI.
- 1 (R213): on a phone, "Change server" reopens the Server dialog to change the kept server address, a configuration by UI (7.9). Build this: through the AI. The first entry, before any server and so any AI is reachable, stays a dialog.
- 1.1: the client home's file list omits policy.bundle.json, ui-layer.json and ui-layer-history.jsonl (src/client_home.h:5-17)
- 1.3: a `who` of only spaces passes the server's check and is refused by the layer as "the request needs \"who\"", not with the server's "say who asked" text (src/server/ui_call.cpp:75-79; policy/native/src/ui_layer.rs:203-209)
- 1.4: `show` does not print the default of a key only window.star holds (policy/native/src/ui_layer.rs:269-297)
- 1.5: docs say the validator refuses "an unknown key" and gives "the reason"; code accepts unknown fields in prompt_style, sounds, tab_style, account_menu, message_card and unknown window_keys actions, and readSurface gives a generic reason string ("<where> has a value the window cannot take") that names neither the invalid value nor inner field (docs/ui-configuration.md:23-29, :73-74; src/window_app.cpp:723-724; window.star:805-820)
- 1.8: stale copy: ui_layer.rs names AGENTS.md's section "How nexus behaves (locked: the owner's decisions)"; AGENTS.md's heading is "How nexus behaves (the owner's decisions: ...)" with no "locked" (policy/native/src/ui_layer.rs:36; AGENTS.md:105)

## 02 Words

- 2.2: while a device sign-in waits for the vendor page it shows the hand-built progress line "Waiting for the <provider> sign-in page from the server…", which the target drops (R123) (src/frame_host.cpp:573-574).
- 2.2: stale copies of `ui_text.sign_in_other_window` ("This sign-in is open in another nexus window.") and `ui_text.sign_in_other_tab` ("Continue this sign-in in the tab that started it.") as C++ literals; a reworded key does not reach them; config.json supplies the value (src/frame_host.cpp:1262, :1468, :1266).
- 2.3: the system unlock reason is "unlock nexus" on macOS and Windows and "Unlock nexus" on iOS (src/lock_mac.mm:67, src/lock_win.cpp:73, src/lock_ios.mm:60).
- 2.4: "Finish selecting the account before signing out." says sign out where the target says log out (src/frame_host.cpp:2023).
- 2.4: `src/account_menu.h:34` `kSignInAnotherRow` copies `ui_text.sign_in_another` ("Log in to a new account…") and `account_menu.h:67` builds a row from the copy; the drawn rows read the key (src/view.cpp:7678, :7700, :7787).
- 2.6: `close_session` copied as `_CLOSE_SESSION` in window.star (same words; config.json supplies the value) (window.star:244-247).
- 2.7: `cutLine` reads the compiled `UiText{}.cut_prompt`, not the live key (src/view.cpp:9620; the window uses the live key at :9647).
- 2.7: "32 KB" in `ui_text.combined_message_limit` and `cut_prompt` against "32 KiB" (src/frame_host.cpp:1988) and "KiB" (src/sync/client.cpp:76-77); the text does not follow the prompt limit (src/view.h:1212).
- 2.7: `ui_text.cut_prompt` has no singular: "1 of 1 bytes were left out" (config.json:582).
- 2.8: an over-limit text paste says the literal "The paste exceeds the 32 MiB attachment limit." in place of `ui_text.clipboard_size` (src/frame_host.cpp:3120).
- 2.9: `ui_text.image_named` "{alt} ({path})" is hand-built a second time for non-AI messages (src/view.cpp:4808).
- 2.9: the Details button has no lasting keyboard path on desktop (src/view.cpp:7072-7077).
- 2.10: friend notes are still delivered into the conversation as a bus entry from "friends" (R095) (src/sync/hub.cpp:1288).
- 2.12: the value reveals only while a pointer holds "Hold to reveal"; no key reveals (src/view.cpp:7238-7239).
- 2.12: `window.star:_COMMAND_PROBLEMS[/secrets]` copies `ui_text.secrets_usage` (same words; config.json supplies the value) (window.star:151).
- 2.12: the secret ask line prefixes "<asker>: " in C++ (src/view.cpp:10468).
- 2.17: `window.star:menu_rows.hide_mode` "Hide mode" copies `ui_text.hide_mode_item` (window.star:913); `window.star:picker.heading` "Model"/"Effort" copies `ui_text.model_item_unknown`/`effort_item_unknown` (window.star:1136).
- 2.19: `src/hotkey_portal.cpp:26` "Show or hide nexus" copies the help key row overlay text (window.star:569).
- 2.20: `_COMMAND_PROBLEMS[/logout]` says "/logout takes nothing after it: it signs out of this conversation's account.", not "logs out" (policy/rules/client/window.star:150).
- 2.21: `command_help["/logout"]` "Log out" (window.star:86) is the same words as `ui_text.sign_out_title`.

## 03 Chrome

- 3.2.4: phone list rows and the back chevron are touch only in practice: no tab key closes the list (`view.phoneMenu` is cleared only by a tap) and no key goes back (src/view.cpp:1069-1072, :1091-1094, :1189)
- 3.4: the `--screenshot --windowed` default size is a literal {1000, 780}, not `ui_style.window_width`/`window_height` (src/main.cpp:2293)
- 3.5: the phone and tablet window extent is a literal {1000, 780} (src/main_ios.cpp:761, src/main_android.cpp:851); `board.initialExtent` literals too (src/main.cpp:844, src/main_ios.cpp:380, src/main_android.cpp:571)
- 3.7: `TabStyle.fill` fallback 0x1b1b1b (shipped policy supplies #000000) (src/window_app.h:86)
- 3.7.1: the terminal's room subtracts a literal 2 for the divider, not `ui_style.tab_divider_height` (src/view.cpp:7874)
- 3.7.2: unchosen tab hover and press fills are the toolkit's square full rectangles (prax lib/studio/kit/src/kit.cpp:62-65)
- 3.7.2: the tab focus ring is square (prax lib/studio/kit/src/kit.cpp:326-334)
- 3.7.5: `window.star` upper-cases the first character of an AI's label ("rowan" shows "Rowan"), not the name as the person named it (policy/rules/client/window.star:880)
- 3.9: the "+" button is a toolkit Ghost button with square corners (prax lib/studio/kit/src/kit.cpp:50-57; src/view.cpp:2230-2235)
- 3.9: the strip row is a square full-width band (src/view.cpp:468-471, :545-546)
- 3.9: the divider and its top rule are square full-width bands (src/view.cpp:462-466, :542-543, :2288-2305)
- 3.9: the overflowing transcript panel's upper corners go square where it meets the divider (src/view.cpp:539)
- 3.12: the phone list and back bar are sized from `kLinePitch` (1.42 × 28), so a changed `ui_style.line_pitch` does not move them (src/style.h:25; src/view.cpp:1040-1230)
- 3.12: `style::kPromptPercent` 82 (shipped `prompt_style.width` supplies 98) (src/style.h:74)
- 3.12: dead built-ins survive, read by nothing: `kBubblePadY`, `kToolSize`, `kToolPitch`, `kTextScaleStep/Min/Max`, `kDefaultTextSteps`, `kOverlayStripFill` (src/style.h:29, :39-40, :50-52, :66-68, :86)

## 04 Transcript

- 4.3: inline and display math (`$...$` / `$$...$$`) is not parsed in chat markdown (`parseChatMarkdown` enables only `TaskLists | Tables | Autolinks`), leaving raw LaTeX delimiters and backslash sequences in bubbles (src/chat_markdown.cpp:175-188).
- 4.3: Markdown thematic breaks (`---`) emit four literal box-drawing characters (`put("────")`) as plain text instead of drawing a divider rule (src/chat_markdown.cpp:75-78).
- 4.2: an overflowing panel's two upper corners are square where it meets the divider (src/view.cpp:338-340, :539)
- 4.2: switching sessions clears the transcript selection and does not restore it (src/view.cpp:2354-2399)
- 4.3.3: the Details toggle has no keyboard path: no binding, and the prompt takes the focus back each frame (src/view.cpp:2067-2074, :7072-7077)
- 4.3.6: `cutLine` formats `cut_prompt` from the compiled words, not the policy's (src/view.cpp:9620)
- 4.4.8: the non-AI image text repeats `ui_text.image_named`'s format in C++ instead of reading it (src/view.cpp:4808); same words today
- 4.7: find counts matches in peer talk folded away under `hide_mode.peer_talk: "fold"` (src/view.cpp:4035-4038; stock default became `"show"` in v1.0.42 per R254)
- 4.7: find searches a tool line's raw text, not its shown label, so some matches have nothing to light (src/view.cpp:4048-4051)
- 4.10: no key starts a transcript selection; `output_selection_keys` bind only once a pointer has made one (policy/rules/client/window.star:1222-1224; src/view.cpp:8342-8343)
- 4.10: output selection steps AI blocks only; quoting a person's message, a notice, a bus message, a work group or a table cell is double-click only (src/view.cpp:8351-8353, :3969-3972, :5191-5194; src/chat_selection.cpp:260-282)
- 4.10: opening a link in the transcript or a tool line is pointer only (src/chat_selection.cpp:282-288)
- 4.11: `transcript_style.ink` default 0xf3f3f3 (src/window_app.h:200); the policy supplies "#ffffff"
- 4.11: `transcript_style.person_ink` default `ink`, 0xf3f3f3 (src/window_app.h:201); the policy supplies "#ffffff"
- 4.11: `transcript_style.panel_fill` default unset, falling back to `tab_style.fill` (src/window_app.h:204); the policy supplies "#15171b"
- 4.11: `transcript_style.command_ink` default unset (src/window_app.h:204); the policy supplies "#86c5ff"
- 4.11: `transcript_style.hidden_notice_fragments` default empty (src/window_app.h:236); the policy supplies six strings
- 4.11: `tool_inks`, `tool_previews`, `tool_prompts` default empty (src/window_app.h:272-273); the policy supplies the maps
- 4.11: docs/ui-configuration.md:108 gives `transcript_style.panel_fill` "#272728"; the policy supplies "#15171b"
- 4.11: docs/ui-configuration.md:115 and docs/policy.md:785-786 say file tools use "#aa79dd"; the policy's `tool_inks` supply "#86c5ff"
- 4.11: docs/ui-configuration.md:116-117 give work bubbles a chevron; the policy supplies `tool_chevron` false

## 05 Prompt entry

- 5.2: the phone's microphone button has no key (R019) (src/view.cpp:1813-1828; policy/rules/client/window.star:882-905)
- 5.3: stale C++ fallbacks for `prompt_style` disagree with config.json, which the shipped policy supplies: fill `0x303030` (config `#272728`), text_peak 1 (1.8), caret_gap 0 (2), caret_offset_y 0 (2), caret_seconds 1.5 (1.8), caret_fall_ratio 0.5 (2) (src/window_app.h:98-105)
- 5.3: stale fallback width `style::kPromptPercent` 82; the shipped policy supplies 98 (src/style.h:74; src/window_app.h:99)
- 5.4: stale `window.star` `_prompt_style` fallbacks caret_seconds 1.5 and caret_fall_ratio 0.5; config.json supplies 1.8 and 2 (policy/rules/client/window.star:29, :32)
- 5.4: only what each AI tab shows now is saved (`composers.txt`, by server and AI name): the draft and the held bubble of a session no tab shows live in memory only (`Mirror::drafts_`, `Mirror::helds_`), and a quit or crash loses them (src/sync/mirror.h:252-253; src/client_home.h:12; src/tab_order.h:360)
- 5.4: the caret's clock counts from the shown AI's last start of work, or the tab's first frame if later, not from the tab first shown (src/view.cpp:5734-5749, :6222-6227)
- 5.4: the prompt's selection fill and the code highlight past the 64th span are square (R020) (src/view.cpp:6947-6953, :6661-6663; prax lib/layout/src/layout_paint.cpp:2478-2484)
- 5.4: the comment calls the kit's frame "3 px corners"; the toolkit draws it square (src/view.cpp:1829)
- 5.7: stale `hold_on_enter` fallback False; config.json supplies true (policy/rules/client/window.star:559, :721, :725, :1322)
- 5.8: a server slash command sent with Enter while the AI works goes as a Send and is written into the running turn instead of waiting unread (src/view.cpp:6163-6183; src/server/drivers.cpp:1232-1236)

## 06 Knight rider bar

- 6.3: stale comment: `src/cursor.h:15` calls Idle "steady dark blue"; the idle cell is `prompt_style.fill` grey (src/cursor.h:15)
- 6.4: stale copy: `ScannerSweep::decay` 0.7 s; the shipped policy supplies `ui_style.scanner_decay_seconds` 0.35 (config.json:469), and the window always builds the struct from it (src/scanner_glow.h:85; src/view.cpp:5842-5843)
- 6.4: stale comment: the pulse floor is named "ui_style scanner_pulse_floor"; the key is `transcript_style.scanner_pulse_floor` (src/scanner_glow.h:224; src/window_app.cpp:673)
- 6.7: stale copies: `ScannerNudge::seconds` 1.2 and `dark` 0.22; the shipped policy supplies `scanner_nudge_seconds` 0.3 and `scanner_nudge_dark_seconds` 0.055 (config.json:340-341; C++ fallback src/window_app.h:291 agrees), and the window builds the struct from them (src/scanner_glow.h:183-184; src/view.cpp:6231-6235)
- 6.7: stale comments: the nudge's dark is called the nudge sound's length (220 ms); the shipped dark is 0.055 s (src/window_app.h:289-290; src/scanner_glow.h:176)
- 6.7: stale doc: `docs/policy.md` says a take "is a send and does not flash" and that the sweep holds "briefly at each end"; the code flashes on the take and the shipped curve has no hold (docs/policy.md:1221, :1211)
- 6.11: a session whose harness waits on tools or child agents (Working) is lit orange, `cursor_working_*`, not blue (src/view.cpp:7630-7631, :765)
- 6.11: a lost session's light is a solid dark-grey dot, `cursor_lost_*`, not a hollow ring (src/view.cpp:768, :7630-7631)
- 6.11: a credits-check session's light is the Down red at the top of its breath, not none (src/view.cpp:7630-7631, :769-775; `CreditsCheck` retired in v1.0.43 per R257)
- 6.11: the stopped (and None) light is `tab_style.ink`, not the prompt's grey (src/view.cpp:7630-7631)

## 07 Cards, menus and bars

- 7.13 (R229, Rowan 2026-12-05): the limit offer is a caption bubble with two toolkit buttons where the prompt stands, not a selection dialog (src/view.cpp:1232, :9339).
- 7.14 (R229, Rowan 2026-12-05): the help sheet draws a close box (the dismiss key's pill and `help.close_text`); a finger lifted on it is Escape; `/help` typed while it shows does not close it (src/view.cpp:9213-9219).
- 7.3: a press outside the vault, server or accounts dialog closes it with no `sounds.cancel` (src/view.cpp:7207-7213, :8089-8092, :7748-7754; prax kit_menu.cpp:823-831), and `dismissModal` calls `modalCue(view, false)` unconditionally so declarative modals with `cancel_cue: false` still play cancel (src/view.cpp:10505-10514).
- 7.4: stale copy `message_card.fill` 0xffffff at window_app.h:182; config.json supplies "#303030".
- 7.4: stale copy `message_card.ink` 0 at window_app.h:183; config.json supplies "#ffffff".
- 7.4: stale copy `message_card.side_extension` 0 at window_app.h:188; config.json supplies 20.
- 7.6: lockScreenTakes lets only plain Enter and plain Escape reach the lock card, so a rebinding of `ui_keys.confirm` or `ui_keys.dismiss` never reaches it (frame_host.cpp:2658-2660; view.cpp:7419-7421).
- 7.8, 9.5 (R229): the vault's Names page plays no `sounds.dialog` on show and no `sounds.step` on a move (src/view.cpp:7181-7233)
- 7.8 (R229): the vault's Names page is a toolkit dialog with a button per name (Tab focus, the selected one focused), not the selection dialog; the Read page's reveal is a toolkit button (src/view.cpp:7203, :7226, :7236-7237)
- 7.8: no key reveals the value on the vault Read page; only a pointer holding the reveal button does (view.cpp:7236-7240).
- 7.9 (R229): the server dialog is a toolkit dialog (title bar "Server", close box) holding a toolkit text field, not the rounded modal with a field (src/view.cpp:8070-8127)
- 7.9: `ui_text.change_server` is pointer only (view.cpp:9389).
- 7.11, 7.19: the selection dialog windows `message_card.visible_rows` on keyboard moves (`view.selectorTop`), and `accountSelector` accepts no mouse wheel or finger drag (`src/view.cpp:1565-1584`); when embedded as modal content (`accountDialog` slot picker, `modal=true`), `accountSelector` skips the `maxHeight` clamp (`src/view.cpp:1541-1553, :7767`).
- 7.11: R041 (undated) asks for the sign-in action as an opaque rounded white card with the email in light blue; the target follows R124 (2026-12-02), the dark account picker (`message_card.fill` "#303030", `message_card.ink` "#ffffff"); vanilla draws no separate sign-in card.
- 7.11: stale copy `centered_account_menu` False at window.star:1056 and false in window_app.h:374 (`centeredAccounts`); the shipped config.json supplies true.
- 7.11: stale copy `sign_in_on_select` False at window.star:1057 and accounts.star:29, false at window_app.h:375; the shipped config.json supplies true.
- 7.11: a pick in the `/account` card (a `login:` row) plays no `sounds.confirm`, while other selector picks do (src/view.cpp:1416-1418, :1406; src/frame_host.cpp:1633, :1424, :1824).
- 7.12, 9.5 (R229): the accounts list plays no `sounds.dialog` on show and no `sounds.step` (src/view.cpp:7716-7799)
- 7.12 (R229): the accounts list is a toolkit dialog with a toolkit menu inside: Tab reaches the rows, Enter or Space picks, no arrows; rows cut to `account_menu.dialog_text_em` (src/view.cpp:7742, :7774-7795)
- 7.14: stale copies of the help layout in the C++ fallback (help_sheet.h:49-53): title_size 36, intro_size 22, section_size 27, line_height 1.4, row_gap 0.45, heading_gap 0.55, group_gap 1.6, section_gap 0.9, intro_gap 2.2, margin 2.0, column_gap 2.6, key_gap 1.1, max_columns 4; window.star:439-452 supplies the body's values.
- 7.14: stale sRGB copies of help colours background, title, intro, section, heading, key_fill and rule (help_sheet.h:65-67); window.star:456-466 supplies the OKLCH values.
- 7.15: `account_menu.dialog_text_em` is read only by the accounts toolkit dialog (src/view.cpp:7787).
- 7.15: stale comment `account_menu.mark` "shown before the current account" (account_menu.h:134); the menus draw it after the text (view.cpp:7655-7658, :7705-7708).
- 7.16: lights: a session waiting on tools is orange (`cursor_working_*`), a lost one a solid grey dot (`cursor_lost_*`), the stopped light `tab_style.ink` (view.cpp:7630-7631, :765, :768); settled in 06 (S6).
- 7.20: the phone list's rows and chevron have no nexus key binding; only Tab focus reaches them (view.cpp:1069, :1091, :1189; 11.3).
- 7.24: the talk mic, the prompt mic and "Open {AI}" are tap only (view.cpp:1131, :1140, :1826).

## 08 Indicators, motion, scroll

- 8.3: stale C++ copies `glyphSeconds = 0.4f` and `glyphStagger = 0.055f` (src/window_app.h:278); the shipped policy supplies `glyph_seconds` 0.133333 and `glyph_stagger` 0.018333 (policy/rules/config.json:304-305).
- 8.4: stale C++ copy `personFlashSeconds = 0.45f` (src/window_app.h:279); the shipped policy supplies `person_flash_seconds` 0.15 (policy/rules/config.json:336).
- 8.11: a third copy of seven `ui_scroll` values as named constants in src/scroll_glide.h:52-66 (agree today with policy/rules/config.json:705-714, which the shipped policy supplies; only kSettlePixels and kSpringMaxSeconds are read).
- 8.12: the comment says a fling rests when slower than `ui_scroll.settle_speed` (10) (src/finger_scroll.h:11); the code stops it below kFlingMinSpeed 50 (src/finger_scroll.cpp:185; src/finger_scroll.h:35), which the body keeps.
- 8.12: the phone list scrolls only under a finger; no key or wheel scrolls it and a focused row cannot be revealed (src/frame_host.cpp:2782-2824; src/view.cpp:1028-1044).
- 8.14: a tap outside a picker's or modal's card closes it as Escape does, with a third copy of the 10 px slop as a local `kTapSlop` (src/frame_host.cpp:2997-3003; also :2684 and src/soft_keyboard.h:48); no ruling makes it a target.

## 09 Sound

- 9.1: `sounds.copy` has no entry in config.json; its value lives only in C++ (src/window_app.h:140).
- 9.4: stale copies of the cancel cue's length: AGENTS.md:122 and docs/policy.md:1423 say 60 ms rising over 25 ms; the shipped config.json:138-145 supplies 30 ms rising over 12 ms.
- 9.4: stale copy of the new-session cue: docs/policy.md:1425 says the chick then the note; the shipped config.json:242-248 supplies the note alone (R183).
- 9.5: the `/account` card's pick plays no `confirm` (R179) (src/view.cpp:1416-1418).

## 10 Keys and behaviour

- 10.2: Command-1 takes the board home only when the sprint tab is already selected; from another tab the page shows as it was left (src/view.cpp:2039-2052).
- 10.2: Alt-Shift-= does not zoom on Linux: the key arrives as "=" and matches no binding (policy/rules/client/window.star:768-769, :370-371).
- 10.10: an AI selection starts only by a pointer drag or click (src/frame_host.cpp:3050-3081); a link opens only by a click or tap (:3059-3060); a transcript control acts only on a pointer press and lift (:3024-3045); a driver error's Details is pointer only (src/view.cpp:2063-2071).
- 10.11: during a tab drag, an Escape a binding holds (the find bar's close, the selection's dismiss) is that binding's and the drag goes on; the toolkit cancels a drag only on an unclaimed Escape (src/view.cpp:7857-7864).

- 10.2: `followSessionMenu` overwrites `menu.homeTab = model.tab(at).id` when stepping between tabs with Command held, so stepping back onto the original tab loses the recorded origin tab (src/view.cpp:10106).
- 10.15: a second `Command-N` while `awaiting != 0` is in flight returns `false` with an empty refusal string, giving no audible or visual feedback (src/sync/tab_sessions.cpp:22).
- 10.18: Android wires no `ClientLock`, leaving `View::lockScreen` empty on Android unlike iOS and desktop (src/main_android.cpp:24-26; src/main_ios.cpp:740-752).

## 11 Toolkit

- 11.3: Tab from the prompt has no lasting effect on desktop (the prompt takes the focus back every frame), so "show details" and other kit buttons in an AI tab have no keyboard path (src/view.cpp:7072-7077).
- 11.3: the focus ring is a square outline (prax lib/studio/kit/src/kit.cpp:326-334).
- 11.4: the vault's names and reveal buttons (`src/view.cpp:7226, :7236`) and the limit-choice offer buttons (`src/view.cpp:1232, :9339`) are toolkit buttons.
- 11.4: a button's corners and fills are square outside a card (prax lib/studio/kit/include/pr/kit_theme.h:262-263).
- 11.5: the account popover under an AI's title has square corners (src/view.cpp:1962; it is no popup the window rounds).
- 11.6: an unchosen tab's hover and press fills are square full rectangles (prax lib/studio/kit/src/kit.cpp:62-65).
- 11.9: toolkit controls outside a card (buttons, fields, the text area, the account popover, tabs, panels) are drawn with square corners; nexus rounds only the cards and what paints inside them (src/view.cpp:7979-8002).
- 11.9: text highlights (selection, find match, code highlight) are square rectangles per line piece (prax lib/layout/src/layout_paint.cpp:2478-2484).
- 11.10: in the `/account` card an unselected account (caption role, never wraps) runs past the card's edge (src/view.cpp:174, :1599).
