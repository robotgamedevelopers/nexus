# Appendix: conformance

How to check each section of the body: an existing test by name, or a manual step. Keyed by section number.

## 00 Principles

## Conformance for 00-principles.md

### 0.1
- Read the part and the index: no value is written in 00; every key named here has its value in the part the index's
  parts table gives.

### 0.2.1
- `window_frame_budget` (tests/window/test_frames.cpp) fails any frame over budget.
- `window_input --nudge` checks each sound on its press.
- `pressed_look_walk` binds `FrameHost::cursorShown` to models/PressedLook.tla.
- `session_menu_unit` `newSessionIsInstant`, `commandWClosesTheNewPageAtOnce` (main).
- By hand: with the server stopped, press Enter on a draft; the held bubble and the hold sound come in the same frame.
  Press the new-session key; the new page shows at once with no line.

### 0.2.2
- `window_unit` `composersComeBackAfterAQuit` (tests/window/test_window.cpp:741), `aCrashLosesAtMostTheLastChange`.
- models/AIStrip.tla `DraftsKept`; `sync_unit` `mirror_marks_entries_not_received`.
- By hand: type a draft in each of two sessions of one AI, hold a message, quit nexus, start it; every draft and the
  held bubble come back.

### 0.2.3
- `sync_unit` `model_command_forms`; `window_input` `commandAnswersShowInHideMode`, `hideModeKeepsOnlyProseKinds`;
  `durable_unit_archive_writes_nothing` (main, #1005).
- By hand: type `/model sonnet`; nothing appears in the transcript. Type `/name`; one bubble with the name. Restart the
  server; no line appears in the conversation.

### 0.2.4
- models/GreyCursor.tla `IdleMeansStopped`, `GreyMeansStopped`; models/PressedLook.tla `PressedIsNeverGrey`.
- `window_input` `stateCursorUnderTheLastText` (tests/window/test_input.cpp:8499).
- By hand: stop a turn with the stop key; the grey cell shows only once the server says it stopped. Open the session
  menu with a session waiting on tools (blue), one stopped (the idle cell's grey) and the server gone (hollow outline).

### 0.2.5
- `popups_unit` (every kind in `kPopupKinds` at three window sizes); `modal_escape_unit`.
- `popups_unit` `roundedEverywhere`, `modals_policy_unit` (main).
- By hand: open `/help` with the transcript scrolled up and the window narrow; the card's centre is the window's
  centre. Escape plays `sounds.cancel` once. On `/logout`, Enter signs out and Escape does not.

### 0.2.6
- `popups_unit` `roundedEverywhere`, `session_menu_unit` `theMenuIsRounded` (main). No v1.0.19 test covers every shape.
- By hand: open the session menu (two sessions or more), light its first and last rows, and look at every corner and
  the join with the tab; overflow the transcript and look at the panel's upper corners; select text and look at the
  highlight; render a Markdown table.

### 0.2.7
- models/Overlay.tla `HotkeyShows`, `NoKeyWhileHidden`.
- By hand: log in or start nexus; nothing appears and the app in front keeps the keyboard; the hotkey shows the overlay.

### 0.2.8
- models/Overlay.tla `NoKeyWhileHidden`, `HideReturnsKeyboard`, `SwitchedIsHidden`.
- `overlay_unit` `aListedLauncherHides`; `window_functional_foreground_priority`.
- By hand: show nexus, press the app switcher; it hides and the other app has the keyboard.

### 0.2.9
- `window_input --nudge`; `frame_host_unit` (the server's echo is silent); `policy_unit_take_queue`.
- By hand: in the session menu press Up on the top row; no sound. Press Escape; no sound. In a modal press Escape;
  `sounds.cancel` once. Hold the new-session key; one cue.

### 0.2.10
- `window_input` (tests/window/test_input.cpp:1065-1068 holds a key and counts the runs).
- `session_menu_unit` `heldCommandNMakesOne` (main).
- By hand: hold the new-terminal key; one terminal opens. Hold the next-tab key; the selection steps on repeat.

### 0.2.11
- For each binding that creates (window.star `_WINDOW_KEYS`), find the binding that reaches, leaves and closes what it
  made: Command-T / Command-W; Command-N / Command-Up/Down (session menu), Enter, Escape / Command-W (archive).

### 0.2.12
- The help sheet is made from the live bindings, so an action missing from it has no key.
- By hand: unplug the mouse and do every action in the table below, then every action of the spec.
- Gaps to report (no key in vanilla): fullscreen; mute (`/quiet` only); resetting text size; opening a transcript link;
  the Details toggle; a partial-message selection; quoting one table cell; the phone's "Change server" and
  microphones.
- Check each Control exception of 0.2.12 on macOS, on a PC with mac mode on (Control+A/C/X/V/Z/Y dropped in text
  fields) and off (Control edits), and in a terminal tab.

Every window action with its key (vanilla, the target). "Command" is Alt on Linux and Windows. Rows marked (main) are
the newest ruling; the v1.0.19 column gives v1.0.19's key where it differs. Config keys are in
`policy/rules/config.json` / `window.star`.

| action | macOS | Linux/Windows | v1.0.19 (if different) | source |
|---|---|---|---|---|
| Show/hide the overlay (system-wide) | Command-` | Alt-` (Windows; Linux X11 if registered); Wayland: the GlobalShortcuts portal (`ALT+grave`, fixed) or a desktop shortcut running `nexus --toggle` | | config.json:119-122 `overlay_hotkey` (locked); main.cpp:1102-1117; hotkey_portal.cpp:28 |
| Hide the overlay (nothing open) | Escape | Escape | | view.cpp:8083-8098; `ui_keys.dismiss` |
| Back out of a modal (with `sounds.cancel`) | Escape | Escape | | frame_host.cpp:2957-2969; view.cpp:10786 |
| Command-Q (hides the overlay only) | Command-Q | Alt-F4 / window close | | platform_mac.mm:285-294; main.cpp:1298-1304 |
| Quit nexus | `/quit` (no key) | `/quit` | | main.cpp:1885-1886 |
| Go to tab 1 to 10 | Command-1 … Command-9, Command-0 | Alt-1 … Alt-0 | | window.star:812; `window_keys`; repeats `repeating_keys` window.star:1311 |
| Previous / next tab (wraps round ends, menu open or not, repeats; R244) | Command-Left / Command-Right | Alt-Left / Alt-Right | | window.star; `tab_navigation`, `tab_navigation_wrap` (default true) |
| Move tab left / right | Command-Shift-PageUp / PageDown | Alt-Shift-PageUp / PageDown | | window.star:995-996; `tab_reorder` |
| Bigger text | Command-= , Command-Shift-+ | Alt-= (Alt-Shift-+ on Windows only) | | window.star:813-814, 677-680; `window_keys` |
| Smaller text | Command-- | Alt-- | | window.star:815 |
| New terminal tab | Command-T | Alt-T | | window.star:816; view.cpp:8829 |
| Close tab: terminal | Command-W | Alt-W | | window.star:831; view.cpp:8841-8868 |
| Close (archive) session on an AI tab with two live sessions or more, asking if dirty (main) | Command-W | Alt-W | does nothing on an AI tab | AGENTS.md@main "Command-W"; R148, R149 |
| New session of this AI (press only, no repeat) | Command-N | Alt-N | shows the session once the server holds it | window.star:819; view.cpp:8883-8887; R145, R146 |
| Session menu: open / move up / down (main) | Command-Up / Command-Down | Alt-Up / Alt-Down | transcript top / bottom | window.star@main:737-738; R130 |
| Session menu open: pick / close | Enter / Escape (silent) | same | Escape plays `sounds.cancel` | view.cpp:10439-10535; R186, R187 |
| Session menu open by pointer | click on the selected AI tab | same | | R139 |
| Transcript to top / bottom | Command-Option-Up / Down, and Control-Up / Down | Alt-Super-Up / Down, and Control-Up / Down | Command-Up/Down and Control-Up/Down | window.star@main:568-570; window.star:1241-1247; `transcript_scroll_keys`; R167 |
| Transcript page up / down | PageUp / PageDown | PageUp / PageDown | | same |
| Stop the AI | Command-Escape | Alt-Escape | | window.star:836; view.cpp:8879-8881 |
| Hide mode on/off | Command-H | Alt-H | | window.star:275, 798-799; `hide_mode_keys` |
| Help sheet open (Escape closes) | `/help` (no key, R228) | `/help` (no key) | | window.star; no `help_keys` |
| Help sheet scroll | Up, Down, PageUp, PageDown, Space, Shift-Space, Home, End, Command-Up/Down | same (Alt) | | view.cpp:10865-10871 (fixed) |
| Find: open / next / previous | Command-F / Command-G / Command-Shift-G | Alt-F / Alt-G / Alt-Shift-G | | config.json:27; `find_keys` |
| Find bar: next / previous / close | Enter / Shift-Enter / Escape | same | | config.json:28; `find_bar_keys` |
| AI message selection: previous / next / drop / quote | Shift-Up / Shift-Down / Escape / Enter (once a selection exists) | same | | config.json:26; `output_selection_keys` |
| Copy a whole message as Markdown | Command-Shift-C | Alt-Shift-C | | config.json:29; `copy_message_keys` |
| Copy the transcript selection | Command-C (Control-C too) | Alt-C (mac mode on) / Control-C (off) | | edit_keys.h:90-94; frame_host.cpp:3013-3021 |
| Model picker / effort picker (again: next choice) | Command-M / Command-E | Alt-M / Alt-E | | config.json:22; window.star:1202-1206; `model_effort_keys` |
| Out-of-credits offer: other account / other model | Command-Shift-A / Command-Shift-O | Alt-Shift-A / Alt-Shift-O | | window.star:1075-1083; `limit_choice_keys` |
| Account picker: move / pick / cancel | Up, Down / Enter / Escape | same | | window.star:1089-1090; `account_picker_keys` |
| Complete `/model ` `/effort ` `/account ` | Tab | Tab | `/select ` | window.star:1213-1230 (fixed) |
| Queue (hold) / send queue (full send) / force full send | Enter / Command-Enter / Command-Shift-Enter | Enter / Alt-Enter / Alt-Shift-Enter | | config.json:673-676; `ui_keys.submit/queue/force_send` |
| Clear prompt, held bubble and attachments | Command-Backspace, Command-Delete | Alt-Backspace, Alt-Delete | | window.star:1280-1281; `clear_draft_keys` |
| Prompt history back / forward (empty prompt) (main) | Up / Down | Up / Down | nothing | `ui_keys.history_previous/next`; R079 |
| Select to start / end of prompt | Command-Shift-Left / Right | Alt-Shift-Left / Right | | window.star:1000-1002; `prompt_selection_shortcuts` |
| Remove newest attachment (caret at start) | Backspace | Backspace | | config.json:680; `ui_keys.remove_attachment` |
| Paste (nexus: text, images, files) | Command-V | Alt-V (mac mode on) / Control-V (off) | | config.json:677; window.star:435-443; `ui_keys.paste` |
| Copy / cut in the prompt | Command-C / Command-X | Alt-C / Alt-X (on); Control-C / Control-X (off) | | config.json:678-679 |
| Select all / undo / redo in a text field | Command-A / Command-Z / Command-Shift-Z | Alt-A / Alt-Z / Alt-Shift-Z (on); Control-A / Control-Z / Control-Y (off) | | prax text_edit_command.cpp:205-224; edit_keys.h:64-86 |
| Move / delete by word | Option- or Control-Left/Right/Backspace/Delete | Super (on) or Control (off) with the same keys | | edit_keys.h:74-79 |
| Newline in the prompt | Shift-Enter | Shift-Enter | | Prax text area; window.star:679 |
| Terminal: copy / paste | Command-C / Command-V | Linux: Control-Shift-C / V, Control-Insert / Shift-Insert; Windows: those, plus Control-V, and Control-C with a selection | | prax terminal.cpp:1054-1088 |
| Terminal: scrollback | Shift-PageUp / PageDown / Home / End | same | | prax terminal.cpp:1537-1560 |
| Terminal: previous / next prompt | Command-Up / Down | Control-Shift-Up / Down | | prax terminal.cpp:1094-1100 |
| Reload a dashboard page | none shipped | none | | `reload_dashboard_keys` |
| Account shortcuts, account switch | none shipped | none | | `account_shortcuts`, `account_switch_keys` (empty) |

### 0.2.13
- `modal_escape_unit`; `window_input`.
- By hand: open the model picker, press Escape twice; the first closes the picker, the second hides nexus. On a
  terminal tab, Escape reaches the shell.

### 0.2.14
1. Nothing around the prompt: `window_input` `nothingAroundTheOpenPrompt` (tests/window/test_input.cpp:10361-10381): with
   an AI tab's prompt open, the prompt box is the footer's only child and no status text is drawn.
2. Keys as printed: on macOS the help sheet shows the modifier symbols; on a PC "Alt+" names. Every character draws:
   `help_overlay_unit` `everyCharacterDraws` (tests/window/test_help_overlay.cpp:1232).
3. Short text (report, not a gate): list every `ui_text`, `words` and `driver_messages` value in config.json with more
   than one sentence or more than 12 words, for the owner's review. v1.0.19 has about 40, for example
   `close_session.ask` (39 words), `driver_messages.image_not_seen` (23), `ui_text.server_description` (19).
4. No placeholder: the prompt shows no text while empty; no `ui_text` key feeds an empty prompt.
- "No articles, no possessives" is a style aim; shipped text breaks it widely, so it is not a pass/fail test.

### 0.2.15
- `window_functional_system_clock`; `keyboard_frames` `hardwareKeyboardFirst`; `window_input` `tabletSharesOneEdge`.

### 0.2.16
- `sync_unit` `cursor_from_the_servers_state`, `stop_never_filtered_by_the_window`.

### 0.3
- By hand: grep each key in the table in config.json; each colours only what its row says. With the AI working, the
  scanner, the session menu's light and any work line are the one light blue; the caret, the held outline and a modal
  outline are the one orange.
- `transcript_style.message_inks` is empty in config.json.

### 0.4
- `live_policy_unit` (an edit adopted at the next update, a bad one refused with the last good kept);
  `keystroke_rules_unit`; `policy_unit_native`.

### 0.5.1
- `stock_window_unit`; grep a value's key in src/ and config.json; every "(fixed)" value appears in the Fixed values
  index.

### 0.5.2
- `live_policy_unit`.
- By hand: `nexus ui set transcript_style.scanner_motion linear`; the scanner changes within one poll and a compile.

### 0.5.3
- `ui_layer_unit`, `policy_unit_native`.
- By hand: set an invalid value; it is refused with the reason, the last good stays, one line shows on screen and the
  next key clears it; `nexus ui undo` restores the previous value.

### 0.5.4
- By hand: set `overlay_hotkey` (and each other key in `LOCKED`, ui_layer.rs) in the person's layer; it is accepted.

### 0.5.5
- By hand: add a confirm modal in `window.star` `_modals` with no C++ change; it shows, centred and rounded, Enter yes,
  Escape no.

## 01 Customizing

### 1.1
- `ui_layer_unit` (tests/window/CMakeLists.txt:65): merge of objects key by key, replacement of scalars and lists.
- Manual: with a bundle applied, check the layer still merges over it; remove the bundle and check the packaged rules return.

### 1.3
- `ui_layer_unit`, `policy_unit_native`: verbs, answers, history entry fields, `--who` required, exit codes 0/1/2.
- Once `nexus_ui` exists: from an AI session on another machine, `set` a key and see the person's window change; check the history entry names the AI.

### 1.4
- `policy_unit_native` (ui_layer.rs:393-414): every `config.get`/`config[...]` key in the client rules is accepted.
- Manual: `nexus ui set take_queue 1 --who x` is refused naming the window's settings.

### 1.5
- `ui_layer_unit`: a bad colour, out-of-range number and unparsable chord are refused with nothing written.
- Manual: `set prompt_style.fill blue` refused with the generic reason; `set prompt_style.fil '#24304a'` accepted and changes nothing.

### 1.6
- `live_policy_unit` (tests/window/CMakeLists.txt:50): an edit is adopted at the next update; a bad one is refused with the last good kept.
- Manual: time from `set` to the window showing it: under 250 ms plus one compile. Apply a bundle the validator refuses: the on-screen line and `policy.verdict.json` appear, and `nexus-policy apply client` exits 1 with the window's reason.

### 1.7
- `ui_layer_unit`: undo pops the newest change, logs `undoes`, a second undo goes further back, "there is nothing to undo" at the end.

### 1.8
- Manual: `nexus ui set ui_style.zoom_step 0.2 --who x` succeeds; `show ui_style.zoom_step` names the owner's rule.

### 1.9
- Manual: run the three worked examples and check the answers and the window as written.

### 1.10
- Check each row against 01-fixed.tsv.

## 02 Words

## Conformance for 02-words.md

### 2.1
- `window_functional_ui_config` (tests/policy/ui_config.cmake): a changed `ui_text` key (server_title) reaches the window.
- Mechanical: every `ui_text.*`, `driver_messages.*`, `clock.*`, `tab_labels.*`, `close_session.*`, `transcript_style.compaction.*` and `transcript_style.tool_previews.*` row's words equal config.json; every `window.star:*`, `help.*` and `command_help[...]` row equals the shipped Starlark; every `(fixed)` row equals the literal at 02-fixed.tsv's line.
- Report (not a gate): list config.json word values over one sentence or 12 words for the owner's review (R028; S12).

### 2.2
- `window_unit_signin`, `signin_unit_*`: sign-in lines by case. Manual: start a sign-in and see no progress line on the card while it runs.

### 2.3
- `window_lock_unit`, `client_lock_unit`, `ios_lock_unit`: title and line per lock reason and unlock result.

### 2.4
- `account_menu_unit`, `window_ios_account_dialog`: dialog rows and refusals.
- Manual: `/logout`, Enter: one card reading "Log out of <account>?" with no buttons; Enter logs out, Escape keeps the account. `/select x` answers "Use /account <email>.".

### 2.5
- Manual: `/model` with a harness that reports nothing shows "No choices reported yet"; a model change prints nothing.

### 2.6
- Manual: Command-N shows a session at once with no line, sent "Let's begin"; Command-W on a dirty session asks "Archive session?"; bare `/name` answers the name in one bubble; `/name x` and `/name clear` print nothing.

### 2.7
- Manual: paste over 32 KB into the prompt and read the cut line; cut the link with a held prompt and read the "back" tail.

### 2.8
- `window_input` `attachmentsNeverWaitAndLoadOnce`; manual: paste a file over 32 MiB and read `ui_text.clipboard_size`.

### 2.9
- Manual: a reply naming a missing image shows the bracketed line; a cost report redraws as the "Session usage" card; `/agents` answers in one bubble.

### 2.10
- `durable_unit_close`, `durable_unit_archive_writes_nothing`, `server_unit_goals`, `signin_unit_hub_switch`, `supervisor_unit_every_group` (origin/main): each event logs and writes no transcript entry.

### 2.11
- Manual: Command-F, type a word with no match: "No matches".

### 2.12
- Manual: `/secrets set NAME`, save: the card shows no line while saving and closes; reveal a value from the keyboard.

### 2.13
- Manual: stop the server: AI tabs show "Disconnected"; a fresh window shows "Connecting to nexus". iOS: type a bad server and read the problem line.

### 2.14
- Not in vanilla; a plugin fixture declaring a tab type shows `service_required` with no server.

### 2.15
- tests/window/test_board.cpp (the board tests): the stand-in lines and the renamed headings; manual: open the Dashboard tab with no server page.

### 2.16
- Manual: open terminals past the server's limit and read at-limit.

### 2.17
- iOS manual: deny the microphone and read mic-denied; tap Talk with no AI.

### 2.18
- Manual per platform: an AI question raises "<AI> has a question".

### 2.19
- Manual: hold the overlay hotkey in another app, launch nexus on Windows or Linux and read hotkey-failed.

### 2.20
- Manual: `/quiet x`, `/loud x`, `/quit x`, `/logout x`, `/restart x` each show their line and keep the draft.

### 2.21
- `help_overlay_unit` (`everyCharacterDraws`), `window_help_screenshot`, `window_help_banner_*`: rows and title drawn; compare each row's text with the table.

### 2.22
- `window_functional_system_clock`: the clock's names; tab labels by kind.

## 03 Chrome

## 03 Conformance

### 3.1
- `live_policy_unit` (a refused bundle keeps the last good policy); `ui_layer_unit`; tests/policy/window.cmake and tests/policy/ui_config.cmake (policy description values). Manual: add an unknown `ui_style` key to a layer; the window keeps its look and says so.

### 3.2
- Manual: show the overlay on each desktop at k = 1 and match the sketch; measure the header at 83.8 points. iOS: `tests/ios/state_shot.cpp` (iPad frame with tablet edge and full-width bubbles). Phone: open the list with a hardware keyboard, Command-2 shows tab 2 and closes the list, Escape goes back.

### 3.3
- `window_functional_overlay_toggle`; tests/window/test_frames.cpp and `window_input` check `overlay_opacity` 1. Manual: with a busy desktop behind, nothing shows through; toggle `ui_flags.overlay_blur` and relaunch.

### 3.4
- Manual: `nexus --windowed` opens 1000 × 780 centred; drag it narrower than 100 points on macOS and Linux (no stop of nexus's), and to the caption buttons on Windows; Escape does nothing.

### 3.5
- `tests/ios/state_shot.cpp`; `touch_keys_unit`. Manual: on Android, rotate a device across 600 logical pixels and watch the idiom change.

### 3.6
- Manual: set `ui_palette.bg0` to `#ff0000ff` in a layer; the canvas turns red at once. Set an unknown slot; the description is refused.

### 3.7
- `window_unit` (tab strip layout); `tab_order_file` (reorder kept). Manual: hover, press, select by Command-2, drag within and across groups; with `reserve_width` true a selected tab keeps its width.
- 3.7.4: `window_functional_notch`.
- 3.7.5: `session_menu_unit` `theTabIsTheAINameAlone` (main). Manual: an AI named in lower case shows in lower case; two live sessions add nothing to the tab.

### 3.8
- `window_functional_system_clock`; tests/policy/ui_config.cmake (`clock.visible` false). Manual: change `clock.format` to `{hour24}:{minute}:{second}` and watch it tick each second.

### 3.9
- `popups_unit` `roundedEverywhere` (main) for modals. Manual: zoom a screenshot of the header and an overflowing transcript at the corners; no square corner on the strip row, divider, pill, hover fill, focus ring, "+" or panel.

### 3.10
- `tab_order_file` (saved scale clamped). Manual: Command-= to the maximum; every size, gap and radius grows together; divider and tablet edge do not.

### 3.11
- Manual: set `ui_fonts.ui` to a distinct family; every role but Mono and terminals change. Compare each element of the role list against a screenshot.

### 3.12
- Manual: raise `ui_style.line_pitch`; the phone list and back bar grow with it.

### 3.13
- `chat_links_unit` (only http and https links click); `help_overlay_unit` `everyCharacterDraws`. Manual: render a Markdown sample with a quote, rule, bullets, numbered and task lists, and a remote image.

## 04 Transcript

## Part 04 conformance

### 4.1
- `checkTranscriptStyleValidation` (tests/window/test_input.cpp): malformed objects refused whole, absent keys default.
- Manual: run `/goal` on an AI that cannot take it, a failed sign-in and a server restart; the transcript gains no line (the server log does).

### 4.2
- `transcriptEdgesAreShared`, `edgesTranscript`: one left edge and one right edge at two zooms.
- `longTranscriptDeclaresWhatIsInSight`, `scrolledUpKeepsItsPlaceAsHeightsAreMeasured`: virtualised layout and held place.
- Manual: fill the transcript past the area; the panel meets the divider with rounded upper corners.

### 4.3.1
- `replyMeasureLeavesCodeWholeAndTakesPlainReplies`, `replyParagraphsAndBulletsShareTheMeasure`, `longReplyFirstLineSitsOnTheBubble`, `growingTextShowsAfterTheTranscript`, `aLinkCompletingLateDoesNotJump`, `overlongWordKeepsTheLayoutsBreaks`.
- tests/window/test_reply_orphan.cpp: `orphanPullsAWord`, `pullThatCannotFitStays`, `singleWordLineStays`, `longLastWordStays`, `normalLastLineStays`, `replyOrphanBreakAddsNoLine`, `replyOrphansInTheWindow`.

### 4.3.2
- `sentQuoteGeometry`, `sentBalanceMeasuresOnce`, `sentImageStandsInFromTheCorner`.
- Manual: the shipped `message_inks` is {}.

### 4.3.3
- `driverErrorShowsItsDetailOneClickAway`, `cleanNoticePresentation`.
- Manual: with a driver-error notice in view and no pointer, select it and toggle Details by key.

### 4.3.4
- `signInNoticeEndsOnTheNextKey` (tests/window/test_frame_host.cpp) for the end-on-next-key rule.

### 4.3.5
- `signInNoticeEndsOnTheNextKey`. Manual: sign in successfully; no progress caption appears.

### 4.3.6
- `cutLineStaysWithItsTabAndDraft`, `promptCutKeepsWholeCharacters`.

### 4.3.7
- `switchNoticeBubble`, `switchRunIsOneBubble`.

### 4.3.8
- `compactionBubble`, `compactionRunIsOneBubble`, `compactionStyleIsPolicy`.
- Manual: `/compact` writes no line of its own.

### 4.3.9
- `outOfCreditsBubbleShowsInHideMode`, `switchChecksCreditsFrameByFrame`.

### 4.3.10
- `namedBusBubbles`, `busMessagesShowWhole`, `busLines` (tests/window/reading_test.cpp).

### 4.3.11
- `workGroupTranscript`, `workGroupsShowTheLatestThreeLines`, `workLinesClipAtReplyWidth`, `aDoubleClickOnAWorkGroupQuotesEveryLine`, `aDoubleClickOnAWorkGroupDrawsNoPopup`, `toolLinesShowLinks`, `toolLines` (tests/window/test_chat_links.cpp).

### 4.3.12
- `activeGoalOverlay`, `goalShowsOnThePress`.

### 4.4
- `markdownHeadingsHoldTheirContent`, `markdownListsAndLinks`, `listItemSelectionLeavesOutTheMarker`, `longInlineCommandWrapsInTheReply`.
- Quotes: `transcriptQuoteIsABarNotABox`, `transcriptQuoteLooksLikeThePrompts`, `quotes` (reading_test.cpp).
- Tables: `markdownTablesKeepColumns`, `markdownTableRowsMeetAndWrap`, `markdownTablesSizeColumnsToContent`, `markdownTablesKeepFormattingAndCopy`, `markdownTablesFitANarrowWindow`, `bigTable` (test_frames.cpp). Manual: a table's outer corners are rounded.
- Links: `linkShapes`, `markdownInTheSource`, `shownWhileGrowing` (test_chat_links.cpp).
- Images: `replyImagesShowThroughTheServer`, `imageNodes`, `pendingImagesAreTheirOwnBubbles`.

### 4.5
- `usageReportBubble`, `sessionInfoRows` (reading_test.cpp), `commandAnswersShowInHideMode`.
- Manual: `/agents` answers one bubble whose count equals the bar's lamps; bare `/name` answers one bubble with the name; `/name x` and `/name clear` add nothing to the transcript.

### 4.6
- `hideModeTranscript`, `hideModeKeepsOnlyProseKinds`, `hideModeClassificationIsPolicy`, `commandHTogglesHideMode`, `hideModeKeepsTheTopEntryInPlace`, `hideModeChangesWithoutFlicker`, `heldHideKeyNeverFlickers`, `peerTalkHiddenShowsNothing`, `peerShownDecides`.

### 4.7
- `findInTranscript`, `finds`, `findKeepsUnits`, `findMakesUnitsOverFrames` (reading_test.cpp), `findInALongTranscript` (test_frames.cpp).
- Manual: in hide mode search for a word only in folded peer talk: no match; search a tool line's shown label: it lights.

### 4.8
- `aRefusalShowsItsLineCentred` (test_disconnected.cpp), `connectingUsesWhiteCursorPulse`, `aFailedLinkShowsOnTheDashboard`, `noAIsShowsTheNotice`.

### 4.9
- Manual: on iPad, a reply and a person bubble take the column's whole width; a finger drag scrolls and selects nothing.

### 4.10
- `quoteSelectionIntoPrompt`, `outputParagraphSelection`, `copyMarkdownConversation`, `commandHTogglesHideMode`.
- Manual, no pointer: select the newest block with Shift-Up in an empty prompt, step to a notice, a bus message and a work group, quote each with Enter, open a link by key.

### 4.11
- `checkTranscriptStyleValidation`; Manual: compare each row with policy/rules/config.json.

## 05 Prompt entry

### 5.1
- `window_input` `nothingAroundTheOpenPrompt` (tests/window/test_input.cpp): the prompt box is the footer's only child, with no label or placeholder.
- `window_input --nudge` (the whole flow through the frame host, each sound on its press); `frame_host_unit` (the server's echo is silent).
- `window_input` `heldKey`: a held Enter acts once.
- `window_input` `pasteReturnsBeforeItsLoad`, `typingDuringALoadKeepsTheDraft`, `severalPastesInFlight`: a large paste never blocks typing.

### 5.2
- `window_input` `insertionCaretAndPromptMargins`: the left edge (23.4) and the room below (24.6) at k = 1.
- `window_input` `sendingKeepsBubbleOnScannerRow`: the state row is pinned beside the person's bubbles.
- `window_input` `promptReturnsToLatest`: Enter jumps the transcript to its end.
- Manual (target, R076): give an AI enough active agents that the bar passes half its row with a person's bubble at the foot; the bubble moves to the line above the bar, and comes back beside it once the bar is under half.
- Manual: a tablet layout gives `100 × (W - 2 × tablet_edge) / W` percent.

### 5.3
- `window_input` `checkPromptBox`, `promptIsARoundedBoxHoldingThePlus`: the box's fill, border and corners.
- `large_draft_round_trips` (tests/model/model_test.cpp): the byte limit and cut line.
- Manual: type nine lines; the box stops at 359.52 points (k = 1) and the text scrolls inside.

### 5.4
- `window_input` `promptShowsMarkdownAsTyped`, `promptDrawsEmphasisAsTyped`, `promptShowsLinksAsTyped`, `longMarkdownDraft`, `promptMarkdownLeavesQuotesImagesAndPastesAlone`: faces as typed, marker hiding, the 64-span cap.
- `scanner_glow_test` `caretIsTheOppositePip` (tests/window/scanner_glow_test.cpp): the caret's phase; `window_input` `promptSegmentTracksInsertionAndUsesHeadroom`: its place and HDR peak.
- Manual (S2): with the AI idle, the caret keeps pulsing; with Reduce Motion on, it is held fully lit.
- `arrowsStepOverAQuote` (tests/model/prompt_quotes_test.cpp); `window_input` `quoteSelectionIntoPrompt`: a quote is one unit.
- `sync_unit` `drafts_outlive_their_tabs`, `mirror_queue_keeps_draft`, `mirror_marks_entries_not_received` (tests/sync/sync_test.cpp): drafts and the held bubble are kept.
- Manual (target, R060): type a draft in a session the tab does not show, quit and relaunch; the draft is there.
- Manual: Command-Z in the prompt changes nothing (no undo).

### 5.5
- `window_input` `pendingImagesAreTheirOwnBubbles`, `sentImageStandsInFromTheCorner`: images are their own bubbles.
- Manual: hold two lines; the outline is dashed in `caret_ink`, marching clockwise one pattern per 2 s, the text dimming to 90% and back over 2.8 s.
- `sync_unit` `whitespace_drafts_are_refused`; `window_input` refusal cases: a refused send plays nothing and keeps the draft.

### 5.6
- `window_input` `sentBubblesBalanceTheirLines`, `sentParagraphsBalanceTogether`, `sentWrappedParagraphsBalanceTogether`, `sentQuoteBalancesWithItsReply`, `capturedQuoteReflowsAndBalances`, `sentBubblesBalanceShortWraps`, `sentBalanceMeasuresOnce`.

### 5.7
- `policy_unit_take_queue` (every row of the LOCKED table); `sync_unit` `take_prompt_rules` (tests/sync/sync_test.cpp).
- `window_input` `emptyEnterNudgeFlashesTheScanner`.
- Manual: each row of the table, pressed once, gives exactly the sound in its last column, on the press.
- Manual (target, R079): in an empty prompt Up recalls the newest sent message, Down returns to empty, with no sound.
- Manual (target, S14.6): with the session menu open, a letter key does nothing and reaches no prompt.
- Manual: a draft starting with `/` is never held; Command-Shift-Enter on it does nothing.

### 5.8
- `supervisor_unit_steer_place`, `ais_functional_steer_place`: a taken message stands below the AI's text shown then.
- Manual: while the AI works, send two messages (two sent bubbles at the foot), then empty Enter; both leave the foot and stand in the transcript as one message joined by a blank line.

### 5.9
- `window_input --nudge`: each sound on its press, once; `frame_host_unit`: the echo is silent.

## 06 Knight rider bar

### 6.2
- Manual: at k = 1 with an idle AI, measure 28.6 pt from the last text line's bottom to the grey cell's top; with a person's bubble last, measure 24.6 pt from the pinned row's bottom to the prompt line; the first cell's left edge lines up with the caret's.
- Manual: with the bar pinned, the first lamp's glow is not clipped on the left.

### 6.3
- tests/server/supervisor_test.cpp `testActivity` (states from the server), `testCreditsCursor`, `testOutOfCredits`, `testCreditsSwitch` (no cursor out of credits; back on switch).
- tests/server/grey_cursor_walk.cpp, models/GreyCursor.tla (grey only when stopped).
- tests/window/pressed_look_walk.cpp, models/PressedLook.tla `PressedIsNeverGrey` (pressed look); on main also `PendingIsActive` (Command-N).
- tests/window/test_input.cpp `busyStartsOnThePress`, `stopShowsNoGreyAheadOfTheServer`.
- tests/sync/disconnected_test.cpp `lostShowsAfterTheGrace`, `shownNeverBlinks` (Lost, then the card).
- models/Supervisor.tla `BrokenNeverBusy` on main (red in the step it breaks).
- Manual: break a driver; the cell goes red at once and stays red until the recovery's turn opens, then works.

### 6.4
- tests/window/scanner_glow_test.cpp `decaySettingDrivesTheGlow`, `noGlowBeforeTheSweep`, `sameTimeSameFrame`, `sweepNeverFlickers`, `aPipComesAndGoesWhole`, `caretIsTheOppositePip`, `motionIsTheSetting`, `aCountThatComesAndGoesDrawsNothing`, `aChangeThatHoldsShowsOnceWhole`.
- Manual: with more agents than fit, the lamps fill the row to its right edge and no caption is drawn; `/agents` answers with the number.
- Manual: leave a working tab and return; the head is where its clock puts it, not on the left.

### 6.5
- Manual: on an HDR display the head is brighter than SDR white; on SDR it peaks at white. The head's core is near white with a blue rim and bloom; passed lamps cool to dark blue in about a third of a second.

### 6.6
- tests/window/scanner_glow_test.cpp `aPipComesAndGoesWhole`, `aChangeThatHoldsShowsOnceWhole`, `nudgeResetsTheSweepWhereverItWas`, `secondNudgeRestartsTheSequence`.
- Manual, each case in 6.6: stop mid-sweep (freeze, pause, fold, fade); restart during the fold; nudge then stop; send to idle right after a cosmetic nudge (sweep starts at the restart); drop the link (one hollow cell) and restore; switch tabs mid-sweep; toggle Reduce Motion mid-sweep; hide and show the overlay.

### 6.7
- tests/window/scanner_glow_test.cpp `nudgeFlashesGoesDarkThenSweepsFromTheLeft`, `nudgeResetsTheSweepWhereverItWas`, `noNudgeNoFlash`, `secondNudgeRestartsTheSequence`.
- tests/window/test_input.cpp `emptyEnterNudgeFlashesTheScanner`, `emptyEnterWhileWorkingTakesTheQueue`, `sentWhileWorkingShowsQueuedThenTheSecondEnterNudges`, `commandEnterSendsTheHeldAndTheDraft`, `everyBindingRunsOncePerPress`.
- Manual: on a stopped AI, an empty Enter flashes the grey cell, fades it, darkens it, and returns it to grey, with the chime.

### 6.8
- tests/window/test_input.cpp `everyBindingRunsOncePerPress`, `copySoundsOncePerPress`, `refusedSendMakesNoBlip`, `blankDraftsSendNothing`, `emptyEnterWhileWorkingTakesTheQueue`.
- Manual: with nothing sent and unread, press empty Enter ten times; the server log shows no action from the window; ten chimes and flashes play.

### 6.9
- Manual: turn on Reduce Motion; the head stands mid-row, no afterglow, a single lamp and the caret are fully lit, the nudge plays its sound with no flash.

### 6.10
- Manual: narrow the window until one lamp remains; zoom in and out and watch the lamp count follow.

### 6.11
- Manual: open the session menu with sessions working (tools and child agents), stopped, down and lost; working rows are light blue, stopped grey, down red, lost a hollow ring; no light breathes; the shown session in a credits check has no light.

### 6.11 How the values reach the window

`ui_style` passes through as `config.json` has it; its built-in fallbacks are generated from `config.json`. The window
refuses a `scanner_spread` below 0.01, a `scanner_decay_seconds` above 3, a glow radius above 64, and a glow strength
or `scanner_core` above 1. `transcript_style` goes through the client policy, which adds `scanner_curve` and
`scanner_motion`; in vanilla `config.json` supplies `scanner_nudge_*` and `scanner_count_hold`, and the other
`scanner_*` keys take the built-in defaults given in 06. A person's layer or a fork may change every key (part 01).

### 6.12
- tests/window/test_input.cpp `everyBindingRunsOncePerPress`.

## 07 Cards, menus and bars

## 07 Conformance

Test names are v1.0.19's (tests/window/*). Where a target is not built in v1.0.19, the step is manual on a build that
has it.

### 7.1
- test_popups `everyKindWalked`, test_modal_escape `everyKindWalked`: every popup kind is drawn centred over the whole
  window. Manual: resize to the minimum and to full screen with each card up; its centre is the window's centre.

### 7.2
- test_popups `goldenOutlines`, `loginOutline`; test_help_overlay `modalOutlineIsTheCaret`, `popupOverADimmedWindow`.
- Manual: zoom into a screenshot of each card; no square corner on the card or on anything painted in it.

### 7.3
- test_modal_escape `help`, `secretAndServer`, `accountDialogs`, `choicePickers`, `accountSelector`, `noCancelNoCue`
  (one `sounds.cancel` on the Escape press, none for cards with no cancel).
- Manual: click outside an ask card; it closes with `sounds.cancel`.

### 7.4
- Set each `message_card.*` value out of range in a layer; the policy is refused and the last good look stays.

### 7.5
- test_disconnected: `lostShowsTheCardOnTheAITab`, `neverHeardShowsNoCard`, `reconnectClearsTheCard`,
  `dashboardYesTerminalNo`, `aTerminalIsNeverHeld`, `enterUnderTheCardSendsNothing`, `nothingElseReachesTheHeldTab`,
  `theStripAndItsKeysStillWork`, `noCaretUnderTheCard`, `stillFramesWhileDisconnectedAndConnected`,
  `goingInAndOutDrawsStillFrames`, `aRefusalShowsItsLineCentred`.
- Manual timing: stop the server: the Lost outline at once, the card 1 s later; pause the server (SIGSTOP): outline at
  6 s, card at 7 s. With animations on, the card's outline does not pulse.

### 7.6
- test_window_lock (all), test_input `lockedWindowDrawsOnlyTheLockScreen`, test_popups `lock`.
- Manual: rebind `ui_keys.confirm` to another key; it unlocks.

### 7.7
- test_popups `askCardLook`, `askTakesAllInput`, `askPasteGivesAtOnce`, `askHidesTheSelector`; test_input
  `askCardFillIsDark`. Manual: give a value; `sounds.confirm` plays.

### 7.8
- test_frames `storedVault`. Manual: on the Read page hold Enter; the value shows until release.

### 7.9
- test_modal_escape `secretAndServer`. Manual (iPhone): cancel with no server kept; the dialog returns next frame.

### 7.10
- Manual: Command-W on a dirty session of an AI with two live sessions: "Archive session?" with `sounds.modal_open`;
  Enter archives with `sounds.session_close` only; Escape keeps it with `sounds.cancel`. A clean session archives with
  no question. `/logout`: the question alone; Enter signs out with `sounds.confirm`.

### 7.11
- test_account_menu `accountCommandOpensTheSelector`, `arrowsSwitchNoAccount`, `selectWithAnAccountStartsItsSignIn`,
  `rowsFromTheRoster`, `helpOpensOverTheSignInCard`; test_input `accountPickerIsAnExplicitChoice`,
  `enterInThePromptLeavesSignInToTheAccountMenu`; test_frames `modelAndAccountPickers`.
- Manual: `/select` answers "Use /account <email>."; a pick in the `/account` card plays `sounds.confirm`.

### 7.12
- test_modal_escape `accountDialogs`. Manual: Tab to a row, Enter switches with `sounds.confirm`.

### 7.13
- Manual: with a limit offer up, Command-Shift-A switches and the card goes in the same frame.

### 7.14
- test_help_overlay (all), test_frames `helpSheet`.

### 7.15
- Manual: open the session menu; tab and menu are one shape, every inner and outer join rounded; lit end rows rounded.

### 7.16
- test_session_menu `clickOnTheSelectedTabOpensTheMenu`, `clickOnARowShowsIt`, `keysPickAndEscapeCloses`,
  `aClickOffTheMenuCloses`, `aSidewaysDragMovesTheTab`, `theMenuFitsANarrowWindow`, `oneSessionNoMenuNoName`.
- Manual: Command-Down opens with the shown session lit and `sounds.session_menu_open`; Down at the bottom is silent;
  Enter on the shown session plays `sounds.confirm`; Escape is silent; Command-N runs over the open menu; typing does
  nothing; holding Command, Command-Right moves the menu to the next AI tab.

### 7.17
- Manual: Command-L brings an archived session back.

### 7.18
- test_account_menu `pressOnTheActiveTabOpensTheMenu`, `pressSlideAndLiftSwitches`, `pressAndLiftClosesAndChangesNothing`,
  `downThenAcrossStaysTheMenu`, `pressThenSidewaysDragMovesTheTab`, `theCurrentAccountIsMarked`,
  `keyRowsDoWhatTheirKeysDo`, `signInRowRunsLogin`.

### 7.19
- test_modal_escape `choicePickers`; test_frames `modelAndAccountPickers`. Manual: Command-M twice lights the second
  model.

### 7.20
- Manual (phone, hardware keyboard): Tab reaches each row and the chevron; Enter activates.

### 7.21
- Manual: Command-F, type, Enter steps and wraps; Escape returns the focus to the prompt.

### 7.22
- tests/window/test_remote_terminals.cpp. Manual (iPhone): ctrl then c interrupts the shell.

### 7.23
- Manual: paste five images; four stamps and "+1 more"; a click on a stamp does nothing; Command-Delete clears all.

### 7.24
- tests/voice. Manual (iPhone): Talk asks permission once, then listens; a tap stops it.

## 08 Indicators, motion, scroll

## 08 Conformance

### 8.1
- Turn on macOS Reduce Motion (or Windows "Animation effects" off) with a window shown: the caret and the connecting line stand lit and nothing sweeps. Set `transcript_style.idle_animations` false: same. On Linux and Android toggling any system motion setting changes nothing.

### 8.2
- tests/sync/disconnected_test.cpp, tests/window/test_disconnected.cpp cover the link phases. Manual: start a window with its server stopped; the connecting label breathes once each `prompt_style.caret_seconds`, in the foot on an AI tab and centred on an empty Dashboard.

### 8.3
- Manual: with vanilla config, stream a reply on an HDR display: no glow. Set `transcript_style.glyph_peak` 4: new words glow and fade within `glyph_seconds`; quoted text does not glow; with Reduce Motion on, nothing glows.

### 8.4
- Manual: vanilla, send on an HDR display: no flash. Set `person_flash_peak` 4: a plain send flashes; a `/command` and a queue (held) press do not; Command-Enter on a held bubble does.

### 8.5
- origin/main: tests/model/toggle_motion_test.cpp, tests/model/toggle_motion_walk.cpp (ToggleMotion.tla); AGENTS.md@main names `window_functional_toggle_zoom` and `window_functional_launch_shows_nothing`. Manual: press the hotkey on macOS: zoom from 0.98 and fade in over 0.12 s; press again: zoom and fade out, the keyboard back at once; press during the fade: it zooms back from where it is. Escape hides at once. Launch shows nothing.

### 8.6
- Manual (macOS): `log stream` / Instruments shows a user-interactive activity around each show and hide, ending at least 0.35 s later; none with `ui_flags.foreground_priority` false.

### 8.7
- Manual on a touch screen: dragging in the transcript scrolls and selects nothing; a double tap selects and quotes.

### 8.8
- tests/window/edit_keys_test.cpp and tests/window/model_effort_keys_test.cpp bind ScrollTranscript. Manual: scroll up while the AI writes: the view holds; send: it jumps to the end; switch tabs and back: the place is kept; Command-H: the top entry stays.

### 8.9
- Manual: step output selection to an off-screen block: its entry lands at the view's top. Find a match out of view: it lands a third down.

### 8.10
- tests/window/test_help_overlay.cpp. Manual: open /help in a short window; Page Down keeps one line of the old page; Escape alone closes it.

### 8.11
- tests/window/test_scroll_glide.cpp; tests/model/glide_walk.cpp. Manual: on the Dashboard hold Down (runs at 2000 px/s after 80 ms), tap Down (one line), press End then Down (bounces 24 px and springs back); a trackpad scroll mid-glide stops it.

### 8.12
- tests/voice/test_finger_scroll.cpp. Manual on an iPhone: drag past 10 px cancels the row's press; fling and catch; past an end springs back. For the targets: change `ui_scroll.spring_omega` live and see the list's spring change; scroll the list with a hardware keyboard and a wheel.

### 8.13
- tests/android/touch_pan_unit.cpp; tests/model/touch_pan_walk.cpp.

### 8.14
- Manual on a tablet with no keyboard: a tap outside the prompt lowers the software keyboard; a drag does not; a tap on a tab does not.

## 09 Sound

## 09 Conformance

Test names are v1.0.19's (tests/window/*) unless marked @main. Where a target is not built in v1.0.19, the step is
manual on a build that has it. `nexus_ui_audio_cue_tests --wav DIR` (@main) writes every cue as WAV files, playing
nothing, for listening.

### 9.0
- window_input --nudge: each press's sound on its press. test_ui_audio_session `theNewestCueWins`.
- Manual: leave an AI working and let a reply arrive; nothing sounds.

### 9.1
- Manual: set `sounds.tab.gain 0` in a layer; tab changes are silent at once. Set `sounds.tab.gain 2`; the policy is
  refused and the last good one stays. Set `sounds.tabs.gain 0`; nothing changes.

### 9.2
- test_ui_audio_cue `notesAreAWholeNumberFromOneToFour`, `oneNoteRendersAsBefore`; @main `partsReadAsSaid`
  (2 to 4 parts, named parts, each audible).

### 9.3
- test_ui_audio_cue `notesStepCleanly`; @main `shapedPartsRenderAsSaid` (attack, -60 dB at decay, sweep, gap, noise).

### 9.4
- test_ui_audio_cue `shippedNudgeIsSlightlyLouderThanTheBlip`, `shippedNudgeDarkIsTheNudgeSound`; @main
  `cancelLetsGo`, `closeCueIsDistinct`, `sessionNewIsTheAhAlone`, `noTwoCuesAreTheSame`.
- Manual: compare the shipped config.json `sounds` with the table in 9.4, value by value.

### 9.5
- test_modal_escape `help`, `secretAndServer`, `accountDialogs`, `choicePickers`, `accountSelector`, `noCancelNoCue`
  (one `cancel` per Escape; none for a card with no cancel); @main `modalCues` (one accept or cancel; `own_cue`
  plays only its own).
- @main test_session_menu `everyCloseRequestsTheCloseCueOnce`, `commandNRequestsTheNewSessionCueOnce`,
  `heldCommandNMakesOne`, `enterOnTheShownSessionPlaysSelect`, `escapeAbortsAndHidesNothing`,
  `tabStepAtTheEndsIsQuiet`.
- frame_host_unit: the server's echo of a prompt sent here is silent.
- Manual: Command-W a terminal tab: one close cue, no tab blip. Open the session menu: the tink; Up at the top row:
  silence; Enter on the shown session: confirm; Escape: silence. Click outside an ask card: cancel.

### 9.6
- test_ui_audio_session `aCueOpensPlaysAndDrains`, `theNewestCueWins`, `aRefusalDropsOnlyItsCue`,
  `aLostOutputIsLetGoAndReopened`, `aDeadOutputDoesNotSpin`, `silenceWithNothingInHandDrains`.
- Manual: press Enter fast on an empty prompt ten times; no crackle, later cues quieter.

### 9.7
- test_ui_audio_aaudio `opensAndPlays`, `takesTheStreamsFormat`, `refusals`; test_ui_audio_pcm; test_ui_audio_output.
- Manual on each platform: nexus.log names the output; on macOS no microphone prompt appears.

### 9.8
- test_window_lock `silentWhileLocked`; test_ui_audio_session `quietNeverLatches`, `aCueAfterLoudSurvivesTheQuietClose`;
  test_sound_choices.
- Manual: `/quiet` in one AI tab; its cues stop and another tab's still play; `/loud` brings them back. @main: run a
  window with `NEXUS_SILENT=1`; nothing sounds.

### 9.9
- Manual: with `ui_flags.notification_sound` off, a notification posts with no sound; on Linux the hint
  `suppress-sound` is set.

## 10 Keys and behaviour

## 10 Conformance

Test names are v1.0.19's (tests/window/*, tests/model/*, tests/policy/*, tests/sync/*). Where a target is not built in
v1.0.19, the step is manual on a build that has it.

### 10.1
- edit_keys_test `fieldKeys`, `outputCopy`, `policyKeys` (mac mode on and off); test_input `capsLockKeepsTheBindings`,
  `everyBindingRunsOncePerPress`, `heldKey`, `heldHideKeyNeverFlickers`.
- Manual: bind `"Command+Option+ArrowUp"` in a layer; it binds (refused in v1.0.19). Give `ui_keys` an unknown name; the
  answer is refused and the last good keys stay.

### 10.2
- test_input `commandDigitSelectsATabAndTypesNothing`, `commandZeroSelectsTheTenthTab`, `commandDigitsWorkFromTheSprintTab`,
  `commandOneWithCapsLockSelectsTheSprintTab`, `textKeysScaleTheTranscriptAndThePrompt`, `textScaleIsClamped`,
  `textKeysWorkWithCapsLock`, `commandTAddsAndShowsATerminal`, `commandHTogglesHideMode`, `escapeHidesAndCommandEscapeStops`;
  travel_keys_test; keystroke_rules_test.
- Manual: from an AI tab with the board scrolled away from home, press Command-1; the board shows its home. On Linux,
  Alt-Shift-= zooms in.

### 10.3
- model_effort_keys_test; keystroke_rules_test `hasTabCompletion`; test_input `fableLimitOffersKeyboardAndMouseChoices`,
  `accountPickerIsAnExplicitChoice`.
- Manual: Command-Down on an AI tab opens the session menu lit on the shown session; on the board and in a terminal it
  reaches the page and the shell. Command-N: the new page is typable in the press's frame with no line, one cue, one
  session per press however long held. Command-W on a clean session archives at once; on a dirty one asks "Archive
  session?". Command-L opens Load.

### 10.4
- test_input `copyMarkdownConversation`, `copyButtons`, `quoteSelectionIntoPrompt`, `outputParagraphSelection`,
  `findInTranscript`, `aFingerDragSelectsNothing`, `doubleClick`, `copySoundsOncePerPress`.
- Manual: Command-Option-Up and Control-Up go to the oldest entry; Shift-Down with a selection steps; Enter quotes it.

### 10.5
- test_input `clickSelectsATab`, `clickBelowThresholdSelects`, `dragMovesATab`, `dragsStayInTheirZone`,
  `dragWithOneTabDoesNothing`, `escapeCancelsADrag`, `choosingTheSprintTabGoesHome`.
- Manual: one click on the selected AI tab with two live sessions opens the menu; a double tap on a tablet opens the
  account menu.

### 10.6
- test_input `escapeOnATerminalHidesNothing`, `commandWClosesTheTerminal`, `anEndedTerminalCloses`,
  `aTerminalTakesTheFocusFromTheAITabBefore`.

### 10.7
- test_input `sprintTabTakesNoText`, `sprintTabKeysCloseNothing`, `textKeysZoomTheBoard`.
- Manual: on the board, Space pages down, Command-Down goes to the bottom, Tab reaches a link and Enter opens it.

### 10.8
- overlay_toggle_test; key_forward_test (Command-Escape and Command-H on macOS); test_input `forwardedCommandEscapeStops`;
  overlay_test `theAppSwitcherHides`, `theAppSwitcherKeysPerPlatform`, `linuxSwitchIsTheLossWithAltOrSuper`.
- Manual: Command-Q with the overlay shown hides it and nexus keeps running; on Windows Alt-F4 does the same.

### 10.9
- touch_keys_test; test_keyboard_frames `hardwareKeyboardFirst`, `tapOutside`, `notATapOutside`, `keyboardDown`;
  tests/ios/keyboard_unit.cpp; tests/android/keys_unit.cpp, soft_keyboard_unit.cpp.

### 10.10
- Manual: Command-L on an AI tab opens Load. Every other action listed in 10.10 has no key; check that no binding
  names it, and that each one marked with an AI path can be done by asking the AI.
- Review: every action named in the spec has exactly one tier (R212): a hotkey in part 10's tables, a slash command in
  10.15, or a row of 10.10.

### 10.11
- tests/window/dialog_guard_scan.cmake (guard test refusing `prKitDialog`, `prKitSheet`, `dialogCard`); test_popups; test_account_menu; test_modal_escape `help`, `secretAndServer`, `accountDialogs`, `choicePickers`, `accountSelector`, `noCancelNoCue`,
  `everyKindWalked`; test_input `escapeWhileComposingDoesNotHide`, `enterWhileComposingCommitsOnly`,
  `problemStaysWithItsTab`, `lockedWindowDrawsOnlyTheLockScreen`.
- Manual: Escape in the open session menu closes it with no sound.

### 10.12
- test_input `arrowsFollowTheActiveTab`, `eachTabKeepsItsDraft`; test_keyboard_frames `openOnPrompt`.

### 10.13
- test_modal_escape `choicePickers` (keys over a picker); Manual: click outside a picker; it stays and nothing under it
  acts. With the account dialog open, press Command-2; nothing happens.

### 10.14
- overlay_test `losingTheKeyboardHides`, `refusedShowIsHiddenByTheKeyCheck`, `lossBeforeAnyFrameIsCaughtByTheKeyCheck`,
  `dismissGivesTheKeyboardBack`, `windowsHandBackGoesToTheRightWindow`, `theAppSwitcherGivesNoKeyboardBack`,
  `aListedLauncherHides`, `launcherIdsCompareWithoutCase`.

### 10.15
- tests/policy/window_commands.cpp, close_command.cpp, quit_command.cpp; test_input
  `logoutRequiresAnExplicitEnterAndNeverBecomesChat`, `typedStopTargetsActiveTurn`, `quitCommandQuitsTheClientOnly`,
  `slashRestartRestartsTheWindowOnly`, `commandAnswersShowInHideMode`, `usageReportBubble`.
- Manual: `/agents` answers one bubble with the count; `/name` alone answers the name; `/name x` and `/name clear` print
  nothing; `/select a@b` answers "Use /account <email>.".

### 10.16
- tests/policy/window_commands.cpp (each command's operations); test_input `enterInThePromptLeavesSignInToTheAccount`.

### 10.17
- tests/window/test_terminal_undo.cpp, tests/window/test_terminal_rekey.cpp, tests/window/test_remote_terminals.cpp (desktop Command-W undo close, Command-Shift-T reopen, server terminal immediate close); test_input `commandWOnAAIDoesNothing` (v1.0.19; replaced by the archive check of 10.3), `commandWDrainsTheConsoleGroup`,
  `anEndedTerminalElsewhereKeepsTheSelection`, `aDoubleClickQuotesEveryKindOfBlock`, `commandRReloadsOnlyTheDashboard`,
  `hideModeTranscript`, `helpIsASheet`, `stopShowsNoGreyAheadOfTheServer`.

### 10.18
- test_input `attachmentsNeverWaitAndLoadOnce`, `stagingStaysInsideTheBudget`, `severalPastesInFlight`; Manual: compare
  each limit with the Fixed values index row.

### 10.19
- tests/sync/attention_test.cpp (all); desktop_notify_test `notificationSound`, `notificationWhenActive`,
  `postReplaceWithdraw`, `clicks`; test_input `noAttentionDotOnTabs`.
- Manual: with two sessions of one AI, click a notification about the one not shown; that session shows.

### 10.20
- overlay_test `hotkeyToggles`, `hotkeyOnAnOverlayWithoutTheKeyboardShows`, `escapeHides`, `showStartsAgain`;
  test_input `escapeWindowedHidesNothing`; hotkey_portal_test; test_launch_paths.
- Manual: launch shows nothing and takes no focus; hold the hotkey elsewhere first and launch: stderr names the key and
  the overlay shows.
