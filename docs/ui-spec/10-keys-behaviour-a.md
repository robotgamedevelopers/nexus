# 10a Keys, focus and dismissal

Every key on each surface that no other part owns, who gets a key first, focus and dismissal; 10b has commands,
actions, limits, notifications and launch. Owned elsewhere:
prompt keys (5.7), the transcript's key list (4.10), the strip's (3.7.3), keys inside cards (7.3 to 7.14) and inside
menus, pickers and bars (7.15 to 7.22), sounds (09), words (02), scroll motion (08), text scale values (3.10), toolkit
editing, routing and terminal keys (11.1, 11.3, 11.14). A fork or a person's layer may rebind, remove or add any key.

## 10.1 How keys are read

A **chord** is a key with its modifiers, modifiers first, joined by `+`: `"Command+Shift+C"`. Modifiers are `Command`,
`Option`, `Shift`, `Control`, `Alt` and `Super`; any other word makes the chord invalid and it binds nothing. The key is
one printable ASCII character (`"1"`, `"="`, `"?"`) or a key name (`Enter`, `Escape`, `ArrowUp`, `PageDown`,
`Backspace`, `Delete`, `Tab`, ...).

**By position** (R162). Command is the key directly left of the space bar: Command on macOS and iPad, Alt on Linux and
Windows. Option is the key left of that: Option on a Mac, the Windows (Super) key on a PC. Control never moves. The chord parser (`src/window_app.cpp:38`) takes `Option` by position, so `"Command+Option+ArrowUp"` binds (Build
this: separate `osKeyboardLayout` from `mac_mode` so Android under `defined(__linux__)` does not inherit
`kKeyboardPlatform = "linux"` and PC labels when a hardware keyboard is attached). So in every table the
Linux/Windows chord is the macOS one with Command pressed as Alt and Option as the Windows key; only OS conventions are
translated (R163). The help sheet names keys as each keyboard prints them (7.14).

**One press, one act** (R165). A binding runs once per physical press. A held key's repeats are taken by the binding and
do nothing, so they reach nothing under it. Only chords listed in `repeating_keys` repeat. The shipped list is
empty, including for tab numbers and navigation (supersedes R166). Typing and editing in a field repeat as the
system repeats them.

**Mac mode** (R164). On Linux and Windows, `ui_flags.mac_mode` makes every text field edit as a Mac's does, by
position. It changes nothing on macOS and iPad. nexus's bindings and the prompt's captures (`ui_keys` paste, copy, cut,
submit, queue, force send, remove attachment) are looked at first and never remapped. With it off, `ui_keys.copy`,
`cut` and `paste` are rewritten from `Command+` to `Control+` on Linux and Windows.

| Held on a PC keyboard | mac mode on (shipped) | mac mode off |
|---|---|---|
| Alt + an editing key (A, C, X, V, Z, Y, arrows, Home, End, Backspace, Delete) | the Mac's Command | dropped |
| Windows key + an editing key | the Mac's Option: word moves | dropped |
| Ctrl + A, C, X, V, Z or Y | dropped | edits as on a PC; Ctrl+Y redoes (sent as Ctrl+Shift+Z) |
| Ctrl + an arrow, Backspace or Delete | passes on: steps by word | edits as on a PC |

On macOS, Control and a letter edit a field as Command does; Control-V there pastes text only (11.1). The text fields
have no undo (11.1).

**Refused answers.** A policy answer whose `ui_keys` or `ui_flags` holds a name the build does not know is refused
whole, and the last good one stays (R200). The retired flag `hide_on_blur` is accepted and ignored.

| key | value |
|---|---|
| `repeating_keys` | [] |
| `ui_flags.mac_mode` | true |
| `ui_keys.copy`, `cut`, `paste` | `"Command+C"`, `"Command+X"`, `"Command+V"` |

## 10.2 Keys on every tab

These work from any tab, whatever has the focus, a terminal's shell included: they are captured on the window's
outermost node ahead of every claim (11.3). A person rebinds one by giving the whole map. "Touch" is a phone or tablet
with no keyboard; with one attached it takes the macOS chords (R017).

| macOS | Linux/Windows | touch | action | key |
|---|---|---|---|---|
| Command-1 ... 9, 0 | Alt-1 ... 0 | tap the tab | `tab_1` through `tab_10` select by strip position. A missing tab does nothing. Command-1 takes the sprint board home (R169) | `window_keys` |
| Command-Left, Right | Alt-Left, Right | tap the tab | step across groups and wrap at the ends, once per press (supersedes R168) | `tab_navigation`, `tab_navigation_wrap` |
| Command-Shift-PageUp, PageDown | Alt-Shift-PageUp, PageDown | drag the tab | `move_tab` one place, within a group that accepts it | `tab_reorder` |
| Command-=, Command-Shift-+ | Alt-=, Alt-Shift-+ (`Alt-Shift-=` not separately bound) | none | `zoom_in`: every tab's text one step larger (R171) | `window_keys` |
| Command-- | Alt-- | none | `zoom_out` | `window_keys` |
| Command-T | Alt-T | iOS strip "+"; phone list "New terminal" | `open_terminal` (R170) | `window_keys` |
| Command-Shift-T | Alt-Shift-T | none | reopen the most recently closed desktop terminal (10.6) | `window_keys` |
| Command-W | Alt-W | iOS key row "close" (7.22) | `close_tab` parks a desktop terminal (10.6). On an AI tab it archives or clears (10.3) | `window_keys` |
| Command-N | Alt-N | none | `new_session` (10.3) | `window_keys` |
| Command-Up, Down | Alt-Up, Down | none | `previous_session`, `next_session`: the session menu on AI tabs (10.3; note: v1.0.35 still routes `step_session` globally ahead of Sprint and Terminals) | `window_keys` |
| Command-L | Alt-L | type `/load` | `archived_sessions`: Load, on an AI tab only; `/load` is the same (R152, R219; 7.17) | `window_keys` |
| Command-Escape | Alt-Escape | type `/stop` | `stop` (R158; 10.17) | `window_keys` |
| Command-H | Alt-H | Hide mode row (7.18, 7.20) | `hide_mode`: toggle hide mode for every AI tab in this window, including server-side transcript filtering (4.6, R097) | `hide_mode_keys` |
| none shipped | none | none | `reload_dashboard`: reload the sprint tab's page | `reload_dashboard_keys` |

Build this: Command-Shift-+ zooms in on Linux as on the other desktops.

No key opens the help sheet; `/help` does (R228). Command-Shift-/ is unbound, and there is no `help` action or
`help_keys` setting.

| key | value |
|---|---|
| `window_keys` | the chords and actions of the rows above marked `window_keys` |
| `tab_navigation` | {"Command+ArrowLeft": -1, "Command+ArrowRight": 1} |
| `tab_navigation_wrap` | true |
| `tab_reorder` | {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1} |
| `hide_mode_keys` | ["Command+H"] |
| `reload_dashboard_keys` | [] |

## 10.3 An AI tab: sessions, pickers, accounts

**Command-Up, Command-Down** open the session menu under the tab with the light one step from the shown session, Down
the next row and Up the previous, wrapping at the ends, the shown session keeping its mark; each press after moves the
light one row, wrapping (R130, R227); the menu's keys are 7.16. Build this: scope `previous_session` / `next_session` (`step_session`) to AI tabs only so Sprint (`10.7`) and Terminals
(`10.6`, `11.14`) keep receiving `Command-Up/Down` (in v1.0.35 `window.star:811, 816-820` still emits them globally
in `windowApp.shortcuts`, and `FrameHost::route` intercepts them ahead of `board->event` and terminals). In the
open session menu, `Command-Enter` picks and `Command-Escape` restores the opening tab and session even while `Command` stays held (`#1049`).

**Command-N** makes one session of the AI on the press, never on repeat (R146), with the shown session's account,
model and effort, and shows it at once, typable, with no line and no wait for the server or the driver (R145). The
press plays `sounds.session_new` (R182), the new page shows the AI at work (R094, 6.3), and `ui_text.session_new_prompt` is sent as a hidden opening prompt (never drawn on screen and never restored to
`held` if creation fails, `#1011`). A server refusal (its session limit) shows as the window's
line.

**Command-W** on an AI tab whose AI has two live sessions or more archives one: the lit session while the menu is open,
else the shown one. A new session the server has not made yet closes at once (R151). A clean session (no draft, held
bubble, queued send or unread work) is archived at once. A dirty one asks `archive_session` first (7.10).
On the last live session Command-W runs `/clear`, asking `clear_session` first if dirty (supersedes R149).
Typed `/close` skips the question. Typed `/new [name]` follows Command-N and optionally names the session.

**Command-L**, or `/load` typed, opens Load, the AI's archived sessions, to bring one back (R152, R219; 7.17). A load
and a Command-N's create of the same tab never cross: one is with the server at a time, and one pressed while the other
is out waits and goes once that one is answered, made or refused. Command-L on a pending page (Command-N's or a load's),
or Command-N on a load's, leaves it as a pick from the session menu does: a create or load already sent still makes or
loads its session, which stays open and is not shown; one held back is not sent; what was entered there goes back to
the held bubble. Command-W on a load's page closes it at once, and the session its load brings back is archived again.

**Pickers and accounts.** Bound while the prompt is open:

| macOS | Linux/Windows | touch | action | key |
|---|---|---|---|---|
| Command-M, Command-E | Alt-M, Alt-E | account menu rows (7.18) | model, effort picker; no account picker open (R140; 7.19) | `model_effort_keys` |
| Tab | Tab | none | after `/model `, `/effort `, `/model <model> ` or `/account `: the next matching value, cycling; no match does nothing | (fixed) |
| any send key | any send key | send | exactly `/model` or `/effort` opens that picker and removes the word | (fixed) |
| Command-Shift-A, Command-Shift-O | Alt-Shift-A, Alt-Shift-O | the offer's two rows | while the out-of-credits offer shows: the other account, the other model (7.13) | `limit_choice_keys` |
| Escape | Escape | none | cancel the signed-out card (7.11) | (fixed) |
| none shipped | none | none | an account command; open or step the account picker | `account_shortcuts`, `account_picker_shortcuts` |
| none | none | none | switch account: no key does (R080) | `account_switch_keys` |

Completion reads the server's catalog and the AI's linked accounts at the press. An open model or effort picker drops
every binding but `select_tab`; an open account picker takes Up, Down, Enter and Escape.

| key | value |
|---|---|
| `account_shortcuts`, `account_picker_shortcuts`, `account_switch_keys` | {} each |

## 10.4 The transcript and find

The scroll keys are bound on an AI tab whose prompt is open, unless an account binding holds the same chord; the
selection keys while an AI selection exists. A selection's keys win over the draft's: Enter quotes even while the draft
holds a command.

| macOS | Linux/Windows | touch | action | key |
|---|---|---|---|---|
| Command-Option-Up, Down; Control-Up, Down | Alt-Super-Up, Down; Ctrl-Up, Down | finger drag (08) | to the oldest, to the newest (R167) | `transcript_scroll_keys` |
| PageUp, PageDown | the same | finger drag | a page (`ui_style.scroll_page_fraction`, 08) | `transcript_scroll_keys` |
| Shift-Up, Shift-Down, Escape, Enter | the same | none | previous, next AI message; drop the selection, prompt focused; quote it at the caret | `output_selection_keys` |
| Command-Shift-C | Alt-Shift-C | none | copy the selected AI message, else the newest reply, as Markdown (a reply arriving: as far as it came) | `copy_message_keys` |
| Command-C or Control-C | Alt-C (mac mode on), Ctrl-C (off) | none | copy the AI selection (Build this, R237: for selections crossing text + image + text, rich clipboard gets reading-order text & images; plain text gets readable text with image description in place); copy cue once; repeats nothing | (fixed) |
| drag; click on AI text | the same | none: a finger drag scrolls (R015) | select text (and spanned images); a click makes an AI selection and the prompt loses the focus | (fixed) |
| double-click | the same | double tap | quote the paragraph or work group (10.17, R064); Build this (R237, #1098; v1 PR #1298 `89992205`): double-clicking / double-tapping a displayed reply image attaches its original bytes to the draft like a paste (not a `> ` line), leaving draft text and clipboard untouched, focusing the prompt, and not moving the transcript (`ui_flags.image_quote`; iOS cannot attach files yet) | (fixed) / `ui_flags.image_quote` |
| right-press on an image | the same | long press (`1000 ms`, `ui_style.image_long_press_ms`) | Build this (R237, #1098; v1 PR #1298 `89992205`): desktop opens a one-row right-press menu (`ui_text.image_copy`, styled like the session menu; click, press-slide, or `Enter` copies; `Escape`, press elsewhere, or scroll closes; keys on press only; model: `models/ImageMenu.tla`); touch long-press copies directly (moving past slop or lifting early does nothing new). Always original bytes via `sync.blob`, background full-size decode; feedback: `sounds.select` once + `ui_colors.image_copy_flash` (`0.25` peak, `150 ms`, in-frame) | `ui_flags.image_copy`, `ui_style.image_long_press_ms` |
| click on a link | the same | tap | open an `http` or `https` link | (fixed) |

Typing or pasting drops an AI selection. Starting a selection by key: 4.10.

**Find** (7.21). The open chord is bound on an AI tab with its prompt open and no picker. Once the bar is open its keys
are bound last, so they win over holding and sending and the selection's Enter (Escape: 10.11), and every
account-switch binding is dropped. There is no find on the sprint tab or a terminal tab.

| key | value |
|---|---|
| `transcript_scroll_keys` | {"Command+Option+ArrowUp": "top", "Command+Option+ArrowDown": "bottom", "Control+ArrowUp": "top", "Control+ArrowDown": "bottom", "PageUp": "page_up", "PageDown": "page_down"} |
| `output_selection_keys` | {"Shift+ArrowUp": "previous", "Shift+ArrowDown": "next", "Escape": "dismiss", "Enter": "quote"} |
| `copy_message_keys` | ["Command+Shift+C"] |

## 10.5 The tab strip by pointer

- A click selects a tab. A click on the sprint tab, selected or not, takes its board home.
- The tab cue (09) plays whenever the selected tab changes, whatever changed it.
- A drag moves a tab within its group; a drop on another group is refused unless that group's `accepts_from` names
  the first (3.7). Escape cancels a drag (10.11). On a tablet a finger's drag reorders when `reorder_tabs` is on (11.6).
- One click (not the second of a double-click) on the selected AI tab opens the session menu when its AI has two live
  sessions or more (R139). A finger never opens it; a double tap opens the account menu (7.18).

## 10.6 Terminal tabs

Every key that is not one of nexus's chords goes to the shell, Escape included (R161). nexus's chords are captured
first, so Command-T, Command-W, Command-1 and the rest work in a terminal. On a PC, Alt chords nexus does not hold reach
the shell as Meta. The terminal's own keys (copy, paste, scrollback, Command-Up/Down to the previous or next prompt on a
Mac) are 11.14. Command-Escape is taken and does nothing. `exit` or Control-D ends the shell and the tab closes (10.17).

On desktop Command-W removes the terminal tab immediately. The shell and scrollback stay available for
`terminal_undo_close_seconds` (600 by default). Command-Shift-T restores the newest surviving terminal in its
previous place. Keep the newest `terminal_undo_close_kept` (16 by default). Expiry or eviction ends the shell.
A shell that exits on its own cannot be reopened this way.

## 10.7 The sprint tab

Keys no binding holds go to the board's page, which scrolls as Safari does: Up, PageUp and Home up, Down, PageDown and
End down (no Option held); Space a page down, Shift-Space up (nothing with Command or Control); Command-Up, Down to the
top and bottom (`board.cpp:1179-1187` `forPrax` rewrites `Alt+ArrowUp/Down` on Windows/Linux to `Home`/`End`, blocked
in v1.0.35 by global `step_session` until 10.3's `Build this:` fix). A held Up or Down scrolls while held, by its down and up, never the system's repeat
(motion 08.11). Tab and Shift-Tab move among the page's links and buttons; Enter activates, Space presses a button
(11.8). A page that failed to load tries again by itself (`ui_style.dashboard_retry_seconds`, 03).

## 10.8 The overlay: keys the system sees

Show and hide nexus from any app; nexus keeps running and its link stays up.

| macOS | Linux/Windows | touch | action | key |
|---|---|---|---|---|
| Command-` | Windows: Alt-`; Linux: the desktop's shortcut running `nexus --toggle`, or the portal (10.20) | none | show or hide the overlay, system-wide (R004) | `overlay_hotkey` |
| Command-Q | Alt-F4 | none | hide the overlay (only while it has the keyboard); repeats nothing (R172) | (fixed) |
| Command-Tab | Alt-Tab, Win-Tab, Super-Tab | none | hides a shown overlay at once; the switcher gives the keyboard where it goes (R008) | (fixed) |

On macOS the toolkit's application menu sees Command chords first (11.12): Command-Q arrives as a quit request, which
hides; Option-Command-H stays the menu's Hide Others; nexus removes the menu's Command-H so it is hide mode's. AppKit
never gives Command-Escape (with any of Shift, Control, Option) to the view, so it is taken ahead and pressed in the next
frame. The help sheet lists Command-Q on macOS only.

| key | value |
|---|---|
| `overlay_hotkey` | {"code": "Backquote", "modifiers": "Command"} |

## 10.9 Phones and tablets

A hardware keyboard is the input when attached, on the desktop's rules (R017). Without one, the touch column of
10.2 to 10.4 gives each key's touch form: a tap on a tab or a phone list row for the tab keys, the account menu's rows
(7.18), the phone list's rows (7.20), the iOS strip's "+" and terminal key row (7.22), a double tap for the
double-click quote, and a finger on the help sheet's close box for its Escape. A key's row runs what the key runs.
A tap outside the prompt, not on a tab, ends editing and lowers the software keyboard; the next key, text or paste
gives the prompt the focus again unless the find bar has it. Escape with nothing open: 10.11. The phone form hides the
strip, turns reordering off and does not focus the prompt (10.12). Before the policy's first answer, tap-ends-editing
is true and the window is a touch screen (fixed). Note v1.0.35 parity gaps (`Build this:`): wire `view.hide` on iOS
and Android (`main_ios.cpp` / `main_android.cpp` leave it unset, breaking Escape-to-list on iPhone and Escape-to-hide
on iOS lock), hide the iOS `RemoteTerminals` touch key row when a hardware keyboard is attached (and swallow keys while
waiting/ended), and bring Android up to parity on `RemoteTerminals`, `ClientLock`, `VoiceWindow`, `FontPrefetch`,
`warmShaper` and `DisplaysChanged` refresh updates.

| key | value |
|---|---|
| `ui_flags.mobile_tap_ends_editing` | true |

## 10.10 Actions with no key

Every action sits on one tier of the keyboard-first ladder (R212; 0.2.12): tier 1, a hotkey, for the common actions
(the tables of this part); tier 2, a slash command typed in the prompt (10.15); tier 3, asking the person's AI, which
acts through nexus's own tools and commands. The actions below have no key, by the owner's choice (R210). "Needs an AI
path" marks a gap to fill, not a key to add.

| action (section) | tier | how the person reaches it |
|---|---|---|
| show a driver error's Details (4.3.3) | 3, ask your AI | needs an AI path |
| open a transcript link (4.10) | 3, ask your AI | needs an AI path |
| select part of a message (4.10) | 3, ask your AI | the AI repeats that part; its answer is a block to select and quote |
| quote one table cell (4.10) | 3, ask your AI | the AI repeats that cell; as above |
| the phone's "Change server" (7.9) | 3, ask your AI | needs an AI path |
| the phone's microphones and voice turn (7.24) | 3, ask your AI | needs an AI path |
| reset the text scale to its default (3.10) | 3, ask your AI | needs an AI path; Command-= and Command-- still reach every size |
| reload the sprint page (10.7) | 3, ask your AI | needs an AI path |
| prompt the person to store a vault secret (7.7, 7.8) | 3, AI tool (`nexus_secrets(action="set", name=...)`) | opens the masked AskCard in the calling AI's tab bound to `vault/<ai>/<account>`, returning only `stored` or `cancelled`/`refused` (R241) |
| reveal a vault secret (7.8) | none | the pointer only, by the secrets exception: a secret never passes through an AI |

Only the person opens a new session, by Command-N or `/new [name]` (10.3). The AI tool `nexus_session_open`
was retired in v1.0.52, PR #1136 (R267, superseding R242).

## 10.11 Who gets a key first

**Escape**, top wins: the first of these that is open takes it, and it goes no further. Escape is `ui_keys.dismiss`
(Escape when that is empty, fixed). It acts on the press; once it closed something, its repeats and lift are taken
(R165). It never touches the draft. Command-Escape stops the AI except when dismissing the open session menu (10.3).

1. An input method composing in the focused field: the composition is cancelled.
2. The lock card (iOS): it hides the window (7.6; Build this: wire `view.hide` on iOS and honour `ui_keys.confirm`/`dismiss` in `lockScreenTakes`).
3. The session menu: it closes silently, back to the tab and session shown when it opened (R187; 7.16).
4. A modal, the topmost (R177): `sounds.cancel`, then it closes. Order: the help sheet; a policy modal (its no;
   7.10); Load (7.17); the secret ask or vault; the server dialog; the accounts list or account card; the account selector
   (signed-out card, account picker) or the model or effort picker.
5. A tab drag: cancelled, the tab where it was (R160; Build this: cancel drag ahead of `captureShortcuts` in `view.cpp:7349`).
6. The find bar: it closes, the prompt focused (7.21).
7. An AI selection: dropped, the prompt focused (10.4).
8. A prompt history browse: it ends, the text staying, and Escape goes on down this list (5.7).
9. A terminal tab: the shell (R161).
10. The Disconnected card has no cancel and is passed (R119).
11. The overlay hides (R160; Build this: fall back to Escape at `view.cpp:7864` when `ui_keys.dismiss` is empty). In `--windowed` nothing (R173); on a phone, back to the phone list (3.2.4); on a tablet,
    nothing.

**Every other key** goes in this order; the first that takes it ends its journey. Build this: drop input while locked
ahead of clearing `signInFeedback_` / `view->problem` (`frame_host.cpp:2891-2898`), check `selectorVisible()` (Load)
ahead of `disconnectedHolds` (`2940` vs `2987`), and swallow unbound `windowApp.shortcuts` while `selectorVisible()`
(`3015-3020`, `view.cpp:7340-7343`). On an AI tab (when unlocked) any key but a modifier alone first clears the
window's line under the transcript and ends the sign-in notice; a line the key writes still shows. Then: the lock card
(7.6); the session menu (7.16); the help sheet, which takes every input (7.14); a policy modal (plain Enter answers it;
7.10); Load (7.17), which uses `accountSelector` (7.11); the Disconnected card (7.3, R119); the account picker's rows
(`ui_keys.previous`, `next`, wrapping); the transcript's copy (10.4); a picker or the account selector (its bindings;
all else taken); the frame's bindings (the window's, then the AI tab's, the selection's and the find bar's; a later
binding of a chord replaces an earlier one); the focused field or page (the prompt 5.7, a modal's field, the board, a shell).

| key | value |
|---|---|
| `ui_keys.dismiss`, `confirm`, `previous`, `next` | `"Escape"`, `"Enter"`, `"ArrowUp"`, `"ArrowDown"` |
| (fixed) dismiss fallback | Escape when `ui_keys.dismiss` is empty |

## 10.12 The prompt's focus

On an AI tab the prompt takes the focus every frame, so the person can always type, unless a picker is the prompt's
input, the secret ask, the server dialog or the accounts list shows, the find bar is open, the person put the focus elsewhere (a tap outside
on a touch screen, a click on AI text), or `focus_prompt` is false (the phone form, fixed). It comes back immediately upon a successful secret save in AskCard (closing with no follow-up confirmation dialog,
R240), with a double-click quote, the selection's dismiss, the find bar's close and, on a touch screen, the next key typed. Tab from
the prompt therefore moves nothing for long (11.3).

## 10.13 What passes over a modal

What each card lets through, keys and pointer, is 7.3 (the account selector's binding list is fixed). A press outside
the session menu closes it. The overlay hotkey always works. A modal never moves native focus (R174; Build this: remove `.leavesFocus = true` and `prUiSetFocus` from `accountRows`
at `view.cpp:1973, 1993`).

## 10.14 The overlay hides by itself

The overlay is for a quick look and hides, with no setting, when the person leaves it (R007): when it had the keyboard
and loses it; when it lacks the keyboard `kKeyCheckSeconds` (08) after a show; at the system's app switcher, giving no
keyboard back (on Linux, a loss of the keyboard while Alt or Super is held); on macOS when another app activates, on
Windows when another program comes to the front (not while a show is being prepared); and on macOS when an app in
`hide_when_apps_open` opens a window over it (R009). A hide gives the keyboard back to the app the person was in
(R010), except after a hand-off: the app switcher or a browser opened for sign-in.

| key | value |
|---|---|
| `hide_when_apps_open` | ["com.blacktree.Quicksilver"] |
