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
Windows. Option is the key left of that: Option on a Mac, the Windows (Super) key on a PC. Control never moves. Build
this: the chord parser takes `Option` by position, so `"Command+Option+ArrowUp"` binds. So in every table the
Linux/Windows chord is the macOS one with Command pressed as Alt and Option as the Windows key; only OS conventions are
translated (R163). The help sheet names keys as each keyboard prints them (7.14).

**One press, one act** (R165). A binding runs once per physical press. A held key's repeats are taken by the binding and
do nothing, so they reach nothing under it. Only chords in `repeating_keys` run again on each repeat: shipped, every
chord bound to `select_tab` this frame (the tab numbers and `tab_navigation`) (R166). Typing and editing in a field
repeat as the system repeats them.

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
| `repeating_keys` | every chord bound to `select_tab` this frame |
| `ui_flags.mac_mode` | true |
| `ui_keys.copy`, `cut`, `paste` | `"Command+C"`, `"Command+X"`, `"Command+V"` |

## 10.2 Keys on every tab

These work from any tab, whatever has the focus, a terminal's shell included: they are captured on the window's
outermost node ahead of every claim (11.3). A person rebinds one by giving the whole map. "Touch" is a phone or tablet
with no keyboard; with one attached it takes the macOS chords (R017).

| macOS | Linux/Windows | touch | action | key |
|---|---|---|---|---|
| Command-1 ... 9, 0 | Alt-1 ... 0 | tap the tab | `tab_1`..`tab_10`: select the tab at that place in strip order; a number with no tab does nothing; repeats run. Command-1 selects the sprint tab and takes its board home, from any tab (R169) | `window_keys` |
| Command-Left, Right | Alt-Left, Right | tap the tab | the tab before or after, across groups; stops at the ends; repeats run (R168) | `tab_navigation`, `tab_navigation_wrap` |
| Command-Shift-PageUp, PageDown | Alt-Shift-PageUp, PageDown | drag the tab | `move_tab` one place, within a group that accepts it | `tab_reorder` |
| Command-=, Command-Shift-+ | Alt-=, Alt-Shift-= | none | `zoom_in`: every tab's text one step larger (R171) | `window_keys` |
| Command-- | Alt-- | none | `zoom_out` | `window_keys` |
| Command-T | Alt-T | iOS strip "+"; phone list "New terminal" | `open_terminal` (R170) | `window_keys` |
| Command-W | Alt-W | iOS key row "close" (7.22) | `close_tab`: a terminal closes (R170); on an AI tab, archive (10.3) | `window_keys` |
| Command-N | Alt-N | none | `new_session` (10.3) | `window_keys` |
| Command-Up, Down | Alt-Up, Down | none | `previous_session`, `next_session`: the session menu (10.3) | `window_keys` |
| Command-L | Alt-L | none | Load (R152; 7.17) | `window_keys` |
| Command-Escape | Alt-Escape | type `/stop` | `stop` (R158; 10.17) | `window_keys` |
| Command-H | Alt-H | Hide mode row (7.18, 7.20) | `hide_mode`: toggle hide mode for every AI tab (R097) | `hide_mode_keys` |
| Command-Shift-/ (shown ⌘⇧?) | Alt-Shift-/ | type `/help` | `help`: open the help sheet; never closes it | `help_keys` |
| none shipped | none | none | `reload_dashboard`: reload the sprint tab's page | `reload_dashboard_keys` |

Build this: Command-Shift-+ zooms in on Linux as on the other desktops.

| key | value |
|---|---|
| `window_keys` | the chords and actions of the rows above marked `window_keys` |
| `tab_navigation` | {"Command+ArrowLeft": -1, "Command+ArrowRight": 1} |
| `tab_navigation_wrap` | false |
| `tab_reorder` | {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1} |
| `hide_mode_keys` | ["Command+H"] |
| `reload_dashboard_keys` | [] |

## 10.3 An AI tab: sessions, pickers, accounts

**Command-Up, Command-Down** open the session menu under the tab with the shown session lit, then move the light
(R130); the menu's keys are 7.16. Build this: they are bound on an AI tab only; on the sprint tab and a terminal tab
they keep reaching the board (10.7) and the shell (10.6).

**Command-N** makes one session of the AI on the press, never on repeat (R146), with the shown session's account,
model and effort, and shows it at once, typable, with no line and no wait for the server or the driver (R145). The
press plays `sounds.session_new` (R182), the new page shows the AI at work (R094, 6.3), and the session is sent
`ui_text.session_new_prompt` as its first prompt (R147). A server refusal (its session limit) shows as the window's
line.

**Command-W** on an AI tab whose AI has two live sessions or more archives one: the lit session while the menu is open,
else the shown one. A new session the server has not made yet closes at once (R151). A clean session (no draft, held
bubble, or sent and unread) is archived at once; a dirty one asks `archive_session` first (7.10) (R148, R149). With
fewer than two live sessions it does nothing in vanilla.

**Command-L** is Load: it brings an archived session back (R152). Its surface is 7.17's.

**Pickers and accounts.** Bound while the prompt is open:

| macOS | Linux/Windows | touch | action | key |
|---|---|---|---|---|
| Command-M, Command-E | Alt-M, Alt-E | account menu rows (7.18) | model, effort picker; no account picker open (R140; 7.19) | `model_effort_keys` |
| Tab | Tab | none | after `/model `, `/effort `, `/model <model> ` or `/account `: the next matching value, cycling; no match does nothing | (fixed) |
| Enter | Enter | none | on exactly `/model` or `/effort`: that picker; the word goes | (fixed) |
| Command-Shift-A, Command-Shift-O | Alt-Shift-A, Alt-Shift-O | the offer's buttons | while the out-of-credits offer shows: the other account, the other model (7.13) | `limit_choice_keys` |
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
| Command-C or Control-C | Alt-C (mac mode on), Ctrl-C (off) | none | copy the AI selection as Markdown; copy cue once; repeats nothing | (fixed) |
| drag; click on AI text | the same | none: a finger drag scrolls (R015) | select text; a click makes an AI selection and the prompt loses the focus | (fixed) |
| double-click | the same | double tap | quote the paragraph (10.17, R064) | (fixed) |
| click on a link | the same | tap | open an `http` or `https` link | (fixed) |

Typing or pasting drops an AI selection. Starting a selection by key: 4.10.

**Find** (7.21). The open chord is bound on an AI tab with its prompt open and no picker. Once the bar is open its keys
are bound last, so they win over holding and sending, the selection's Enter and the overlay's Escape, and every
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
  the first (3.7). Escape cancels a drag. On a tablet a finger's drag reorders when `reorder_tabs` is on (11.6).
- One click (not the second of a double-click) on the selected AI tab opens the session menu when its AI has two live
  sessions or more (R139). A finger never opens it; a double tap opens the account menu (7.18).

## 10.6 Terminal tabs

Every key that is not one of nexus's chords goes to the shell, Escape included (R161). nexus's chords are captured
first, so Command-T, Command-W, Command-1 and the rest work in a terminal. On a PC, Alt chords nexus does not hold reach
the shell as Meta. The terminal's own keys (copy, paste, scrollback, Command-Up/Down to the previous or next prompt on a
Mac) are 11.14. Command-Escape is taken and does nothing. `exit` or Control-D ends the shell and the tab closes (10.17).

## 10.7 The sprint tab

Keys no binding holds go to the board's page, which scrolls as Safari does: Up, PageUp and Home up, Down, PageDown and
End down (no Option held); Space a page down, Shift-Space up (nothing with Command or Control); Command-Up, Down to the
top and bottom (sent as Home, End). A held Up or Down scrolls while held, by its down and up, never the system's repeat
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
double-click quote, and a finger on the help sheet's close box for its Escape.
The account menu's key rows run exactly what the key runs and show only while it is bound, in the fixed order hide
mode, model, effort. The phone list's rows are New terminal (while terminals can open), then Hide mode (fixed). A tap
outside the prompt, not on a tab, ends editing and lowers the software keyboard; the next key, text or paste gives the
prompt the focus again unless the find bar has it. Escape with nothing open does nothing: there is no overlay. The
phone form hides the strip, turns reordering off and does not focus the prompt (10.12). Before the policy's first
answer, tap-ends-editing is true and the window is a touch screen (fixed).

| key | value |
|---|---|
| `ui_flags.mobile_tap_ends_editing` | true |

## 10.10 Keys still to build

Every action has a key first (R019, R159). Build this: a key path (key not ruled) for each of these, which today only
a pointer or finger reaches:

- opening a link in the transcript (4.10);
- a transcript control (a bus message's first line) and a notice's or driver error's Details (4.3.3);
- quoting one table cell (4.10);
- revealing a value on a vault page (7.8);
- the phone's "Change server" (7.9) and microphones (7.24);
- resetting the text scale (3.10);
- reloading the sprint tab's page (`reload_dashboard_keys` ships empty).

## 10.11 Who gets a key first

One key event is offered in this order; the first that takes it ends its journey:

1. **Notices end.** On an AI tab a key that is not a modifier alone clears the window's line under the transcript and
   ends the sign-in notice; a line the key itself writes still shows.
2. **The lock card** (iOS): only plain Enter (`ui_keys.confirm`, unlock) and plain Escape (`ui_keys.dismiss`, hide)
   and the pointer (7.6).
3. **An open menu**: the session menu's keys and passes (7.16). A menu is not a modal; Escape closes it silently
   (R187).
4. **A modal's Escape.** `ui_keys.dismiss` closes the topmost modal with `sounds.cancel` on the press (R177), unless an
   input method is composing. Order: help; secret ask or vault; server dialog; account dialog or account card; account
   selector and the model and effort pickers; a policy modal, which also takes plain Enter as yes (7.3, 7.10). After a
   press closed a modal, that key's repeats and lift are taken.
5. **The help sheet** takes every input (7.14).
6. **The Disconnected card**: plain Escape, `select_tab`, `open_terminal`, `close_terminal`, `close_tab`, `stop` and the
   strip pass (7.5, R119).
7. **The account picker's rows**: `ui_keys.previous`, `next` step them, wrapping.
8. **The transcript's copy** (10.4).
9. **A picker or the account selector**: its bindings run; all else is taken.
10. **The frame's bindings**: the window's, then the AI tab's, the selection's and the find bar's; a later binding of a
    chord replaces an earlier one.
11. **The overlay's Escape** hides it when the tab is not a terminal, no picker, secret ask or account dialog shows, no
    tab is dragged (Escape cancels the drag), no input method composes, and the window is the overlay (R160).
12. **The focused field or page**: the prompt (5.7), a dialog's field, the board, a shell.

| key | value |
|---|---|
| `ui_keys.dismiss`, `confirm`, `previous`, `next` | `"Escape"`, `"Enter"`, `"ArrowUp"`, `"ArrowDown"` |
| (fixed) dismiss fallback | Escape when `ui_keys.dismiss` is empty |

## 10.12 The prompt's focus

On an AI tab the prompt takes the focus every frame, so the person can always type, unless a picker is the prompt's
input, the secret ask or account dialog shows, the find bar is open, the person put the focus elsewhere (a tap outside
on a touch screen, a click on AI text), or `focus_prompt` is false (the phone form, fixed). It comes back with a
double-click quote, the selection's dismiss, the find bar's close and, on a touch screen, the next key typed. Tab from
the prompt therefore moves nothing for long (11.3).

## 10.13 What passes over a modal

What each card lets through is 7.3. While the account dialog, the secret ask or the server dialog shows, no window
binding runs. While the account selector or a picker shows, only `SelectTab`, `AccountAction`, `AccountPicker`,
`AccountMenu` and `Help` bindings run (fixed), and only the picker and the strip take the pointer; a press outside it
is swallowed and closes nothing. A press outside a dialog backs out of it (7.3, 11.5); one outside the session menu
closes it; the help sheet ignores presses. The overlay hotkey always works. A dialog never moves native focus (R174).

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
