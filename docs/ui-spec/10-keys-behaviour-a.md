# 10a Keys, focus and dismissal

This part says what every key does on each surface of vanilla nexus's window that no other part owns, which surface
gets a key first, how the keyboard focus moves, and how each thing on the screen is dismissed. Its second half,
`10-keys-behaviour-b.md`, has the commands typed in the prompt, the window's actions, limits, notifications, and
launch and the overlay.

Line numbers: v1.0.19 (tag 8ed00239, the build installed on the owner's machine on 2026-12-04). `window.star` is
`policy/rules/client/window.star`, `config.json` is `policy/rules/config.json`, `client.star` is
`policy/rules/client.star`; C++ paths are under `src/`. AGENTS.md is quoted from origin/main, where the owner's newest
words are; its line numbers are origin/main's. Where origin/main has merged a change that is not in v1.0.19, a "Merged,
not yet live" note follows the item.

Vanilla means the shipped defaults. A fork or a person's own layer may rebind, remove or add any key here.

Owned elsewhere and named here by key only:
- Every key in the prompt (submit, queue, force send, hold, paste, attachments, Command-Delete, select to start or end,
  prompt history, Escape and Command-Escape as the prompt sees them, the LOCKED prompting and sending table): 05.
- Keys inside a card, dialog, menu, picker or bar (the account card, the model and effort pickers, the session menu
  once open, the find bar once open, the help sheet, the lock card, the Disconnected card, the limit offer, the vault,
  the terminal key row, the phone list): 07a and 07b.
- Every sound (`sounds.*`): 09. Every sentence (`ui_text.*` and literals): 02. Scroll motion (`ui_scroll.*`,
  `ui_style.scroll_page_fraction`): 08. Text scale steps (`ui_style.zoom_*`): 03. What hide mode hides: 04.

This part draws no shapes: every corner radius is in 03, 04, 05 and 07.

## Terms

- **Chord**: a key with the modifiers held with it, written modifiers first and joined by `+`, as `"Command+Shift+C"`.
- **Command**: the key directly left of the space bar. On macOS and iPad it is the Command key. On Linux and Windows
  it is the Alt key. **Option** is the key left of that: Option on a Mac, the Windows (Super) key on a PC. Control is
  never moved.
- **Binding**: a chord the policy ties to a window action for this frame (window.star's `window` event answers a list
  of them, `shortcuts`).
- **Overlay**: the nexus window. It covers the whole screen over other apps, shows on a hotkey and hides again.
- **Tab kinds**: the **sprint tab** (the dashboard, the board page; always first); an **AI tab** (one per AI, with a
  transcript above and a prompt below); a **terminal tab** (a shell).
- **Prompt**: the text field at the foot of an AI tab. **Transcript**: the conversation column above it.
- **Output selection** (AI selection): text selected in an AI's reply, in the transcript.
- **Modal**: a card that takes every key until it is closed (07a lists them).
- **Session**: one conversation with an AI. An AI tab shows one session at a time.
- **Hide mode**: a view of the transcript that leaves out the AIs' working chatter (04).
- **Press, repeat**: a key going down once is a press; a held key's further key-downs, sent by the system, are
  repeats.

## 1. How keys are read

### 1.1 Chords and key position

A chord is parsed by `chord` (`window_app.cpp:27-51`). Its modifiers may be `Command`, `Shift`, `Control`, `Alt` and
`Super`. Any other word makes the chord invalid, and an invalid chord binds nothing. Its key is one printable ASCII
character (`"1"`, `"="`, `"+"`, `"?"`) or a Prax key name (`Enter`, `Escape`, `ArrowUp`, `PageDown`, `Backspace`,
`Delete`, `Tab`, ...).

`Command` is read by key position, so the same chord sits under the same fingers on every keyboard:

| key | value | source | configurable |
|---|---|---|---|
| `const:src/style.h:92:kCommand(macOS, iPad)` | `PrAppModifierFlag_Super` (the Command key) | `style.h:92` | not yet configurable (C++ at style.h:92) |
| `const:src/style.h:93:kOption(macOS, iPad)` | `PrAppModifierFlag_Alt` (the Option key) | `style.h:93` | not yet configurable (C++ at style.h:93) |
| `const:src/style.h:100:kCommand(Linux, Windows)` | `PrAppModifierFlag_Alt` (the Alt key) | `style.h:100` | not yet configurable (C++ at style.h:100) |
| `const:src/style.h:101:kOption(Linux, Windows)` | `PrAppModifierFlag_Super` (the Windows key) | `style.h:101` | not yet configurable (C++ at style.h:101) |

So in every table below the Linux/Windows chord is the macOS chord with Command pressed as Alt. In v1.0.19 a chord
written with `Option` is invalid. The help sheet names keys as each keyboard prints them (07a).

Owner (AGENTS.md:342): "Command is chosen by position: the key directly left of the space bar. That is Command on macOS
and iPad, and Alt on Windows and Linux keyboards (never Control, which terminals need)".

Merged, not yet live (#941, 5ff8dba6): the parser takes `Option` too, by position (`style::kOption`), so
`"Command+Option+ArrowUp"` binds.

### 1.2 One press, one act

Every binding runs once per physical press (`View::uiKey`, `view.cpp:1234-1240`; `captureShortcuts`,
`view.cpp:7092-7093`). A held key's repeats are still taken by the binding, so they reach nothing under it, and they do
nothing. The one exception is the list `repeating_keys`: its chords run again at each repeat. Typing and editing inside
a text field are the field's own and repeat as the system repeats them.

Owner (AGENTS.md:180, LOCKED 2026-12-02): "One sound per press, never on key repeat." Owner (window.star:1082-1084,
2026-12-04): "it really should be keyed only on PRESS"; "for tab switching, it's OK to let them race".

| key | value | source | configurable |
|---|---|---|---|
| `repeating_keys` | every chord bound to `select_tab` this frame (the tab number keys and `tab_navigation`) | `window.star:1086` | configurable: `repeating_keys` |

### 1.3 Mac mode: text fields on a PC keyboard

On Linux and Windows, `ui_flags.mac_mode` makes every text field (the prompt, the find bar, a dialog's field) edit as a
Mac's does, by key position (`edit_keys.h:64-84`, applied by `editKeyTaken`, `frame_host.cpp:2472-2503`). It changes
nothing on macOS and iPad. Nexus's own bindings and the prompt's own captures (`ui_keys` paste, copy, cut, submit,
queue, force_send, remove_attachment) are looked at first and are never remapped (`frame_host.cpp:2485-2493`).

| Held on a PC keyboard | mac mode on (shipped) | mac mode off |
|---|---|---|
| Alt + an editing key (A, C, X, V, Z, Y, the arrows, Home, End, Backspace, Delete) | reaches the field as the Mac's Command | dropped |
| Windows key + an editing key | reaches the field as the Mac's Option: word moves | dropped |
| Ctrl + A, C, X, V, Z or Y | dropped | edits as on a PC; Ctrl+Y redoes (sent on as Ctrl+Shift+Z) |
| Ctrl + an arrow, Backspace or Delete | passes on to the field, which steps by word | edits as on a PC |

With mac mode off, `_ui_keys` (`window.star:291-299`) rewrites `ui_keys.copy`, `ui_keys.cut` and `ui_keys.paste` from
`Command+` to `Control+` on Linux and Windows before the window reads them.

| key | value | source | configurable |
|---|---|---|---|
| `ui_flags.mac_mode` | `true` | `config.json:623` | configurable: `ui_flags.mac_mode` |
| `ui_keys.copy` | `"Command+C"` | `config.json:602` | configurable: `ui_keys.copy` |
| `ui_keys.cut` | `"Command+X"` | `config.json:603` | configurable: `ui_keys.cut` |
| `window.star:_mac_mode` fallback | `True` | `window.star:287` | configurable: `ui_flags.mac_mode` |

What `ui_keys.copy` and `ui_keys.cut` do inside the prompt is 05's.

Owner (window.star:278-285, AGENTS.md:343, 2026-12-02): "I would like a mode personally (mac mode), where on windows
and PC, all editing uses ALT instead of CTRL", "so it feels the same", "Make it on by default."

### 1.4 The keys the window refuses

The window refuses a whole policy answer whose `ui_keys` or `ui_flags` holds a name the build does not know
(`window_app.cpp:748-768`), and keeps the last good answer. The C++ fallbacks of both groups are generated from
config.json (`cmake/ui_defaults.cmake` writes `nexus_ui_defaults.inc`), so they hold the same values. The retired flag
`hide_on_blur` is accepted and ignored (`window_app.cpp:762-764`).

## 2. Keys, by surface

Each surface starts with what the person does and what happens, then a table:
macOS chord | Linux/Windows chord | iOS/Android touch equivalent | action | configurable key | source.
"None" in the touch column means a phone or tablet with no keyboard has no way to do it; with a hardware keyboard
attached, a tablet or phone takes the macOS chords (Command is the Command key there too).

### 2.1 Every tab: the window's own keys

The person switches tabs, opens a terminal, makes a new session, stops the AI, toggles hide mode, opens help and
changes the text size from anywhere, whatever has the focus, a terminal's shell included. These chords are captured
ahead of every other claim (`view.cpp:7493-7504`), so a terminal never sees them. They are bound by the `window` event
(`window.star:796-812`) from `window_keys`, `hide_mode_keys`, `help_keys`, `tab_navigation` and `tab_reorder`. A
person rebinds them by giving the whole map in their config.

Order of priority for a key on any tab: the lock screen, an open session menu, a modal's Escape, the help sheet, the
Disconnected card, an open picker, then these bindings, then the focused field or page (section 3.1 has the whole
order).

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| `"Command+1"` ... `"Command+9"`, `"Command+0"` | Alt+1 ... Alt+0 | a tap on the tab | `tab_1` ... `tab_10`: select the tab at that place in the strip's order; a number with no tab does nothing; repeats run | `window_keys` | `window.star:655` |
| `"Command+="` | Alt+= | none | `zoom_in`: every tab's text one step larger | `window_keys` | `window.star:656` |
| `"Command+Shift++"` | Alt+Shift+= | none | `zoom_in` | `window_keys` | `window.star:657` |
| `"Command+-"` | Alt+- | none | `zoom_out`: one step smaller | `window_keys` | `window.star:658` |
| `"Command+T"` | Alt+T | iOS: the strip's `+` (`view.cpp:2169-2173`, `main_ios.cpp:407`); phone: the list's "New terminal" row | `open_terminal`: a terminal tab at the end of the terminals, shown | `window_keys` | `window.star:659` |
| `"Command+N"` | Alt+N | none | `new_session`: a new session of the AI in front, shown in its tab (AI tab only; elsewhere nothing) | `window_keys` | `window.star:662` |
| `"Command+W"` | Alt+W | iOS terminal: the key row's "close" (07b) | `close_tab`: close the front tab if its group is closable (in vanilla, terminals only); nothing on the sprint tab or an AI tab | `window_keys` | `window.star:663` |
| `"Command+Escape"` | Alt+Esc | type `/stop` | `stop`: send a stop for the session the AI tab shows; nothing on another tab | `window_keys` | `window.star:664` |
| `["Command+H"]` | Alt+H | the account menu's Hide mode row; on the phone the list's Hide mode row | `hide_mode`: toggle hide mode for every AI tab | `hide_mode_keys` | `window.star:205` |
| `["Command+Shift+?", "Command+Shift+/"]` | Alt+Shift+/ | type `/help` | `help`: open the help sheet; it never closes it | `help_keys` | `window.star:239` |
| `{"Command+ArrowLeft": -1, "Command+ArrowRight": 1}` | Alt+Left, Alt+Right | a tap on the tab | `select_tab` the tab before or after, across every group; bound only while there is a tab; repeats run | `tab_navigation` | `window.star:804` |
| `False` | | | the step stops at the strip's ends; `True` wraps | `tab_navigation_wrap` | `window.star:806` |
| `{"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}` | Alt+Shift+PgUp, Alt+Shift+PgDn | drag the tab | `move_tab`: move the selected tab one place, only within a group that accepts it (`model.cpp:315-321`) | `tab_reorder` | `window.star:808` |
| `[]` | | | none shipped; a chord bound here reloads the sprint tab's page (sprint tab only) | `reload_dashboard_keys` | `window.star:212` |

There is no config.json entry for any of these maps: the values are window.star's. `tab_navigation` and `tab_reorder`
are also written as the help sheet's fallbacks (`window.star:493`, `:501`), and agree.

What each action does in full (the text scale's clamp, which tab a closed terminal leaves selected, what a stop sends)
is in 10b, section 2.

Owner rules:
- AGENTS.md:117: "Command-1 to Command-0 select tabs 1 to 10 in the strip's current order. Command-1 is the sprint tab,
  and pressing it also takes the board back home. A key with no tab does nothing." (Disagreement 3: v1.0.19 takes the
  board home only when the sprint tab is already selected.)
- AGENTS.md:122: "Command-plus (with or without Shift) and Command-minus change the text scale for every tab at once, in
  steps of 0.1 from 0.5 upward."
- AGENTS.md:127: "Command-Escape stops the AI's work. Escape alone does not stop".
- AGENTS.md:136 (2026-11-30): "Command-H toggles hide mode, on by default".
- AGENTS.md:371: "Command-Left/Right select the tab to the left or right: navigation, on every tab."

Merged, not yet live:
- #941 (5ff8dba6) and #996 (21ec30c5): `window_keys` gains `"Command+ArrowUp": "previous_session"` and
  `"Command+ArrowDown": "next_session"`, bound on every tab: on an AI tab they open its session menu with the shown
  session lit and then move the light (07b); on any other tab they do nothing. The transcript's ends move to
  Command-Option-Up/Down (2.3). On the sprint tab the board then never gets Command-Up/Down (2.7).
- #944 (04523ae9) and #1003 (0aa69434): on an AI tab the `close_tab` chord is bound to `archive_session` instead:
  Command-W archives the session shown (after the `archive_session` modal, unless the session is clean); with the AI's
  last live session it does what `close_tab` did. 10b, section 2.4.
- #996: Command-N plays `sounds.session_new` on the press, and sends `ui_text.session_new_prompt` into the new session.
- #996: `session_menu_passes` (`["new_session", "archive_session", "help", "select_tab"]`) lists the bindings that still
  run while the session menu is open; every other key is the menu's.
- In progress (#986, open): `"Command+L": "archived_sessions"` on an AI tab: Load, a modal of the AI's archived
  sessions to load one back.

### 2.2 An AI tab, outside the prompt's own keys

On an AI tab the person opens the model and effort pickers, completes a typed model, effort or account, and answers
the out-of-credits offer, without leaving the prompt. These bindings are added by the `window` event when the tab is an
AI's (`window.star:813-825`, `:880-903`, `:959-1036`). The prompt's own keys come from 05.

Order of priority on an AI tab: an open model or effort picker drops every binding but `select_tab` and takes Up, Down,
Enter, Escape and the picker keys (`window.star:968-994`; 07b); an open account picker takes Up, Down, Enter and Escape
(`window.star:899-903`; 07a); the find bar's keys, once it is open, are bound last and win (2.4); an output selection's
keys win over the draft's (2.3); then the prompt.

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| `{"Command+M": "model", "Command+E": "effort"}` | Alt+M, Alt+E | the account menu's Model and Effort rows (07b) | open the model or effort picker; bound while the prompt is open and no account picker is | `model_effort_keys` | `config.json:20` |
| `{}` | | | none shipped; a chord to an account command | `account_shortcuts` | `window.star:820` |
| `{}` | | | none shipped; a chord that opens or steps the account picker | `account_picker_shortcuts` | `config.json:18` |
| `{}` | | | none shipped; a chord to `-1` or `1` switches to the previous or next signed-in account, on an empty prompt only | `account_switch_keys` | `config.json:19` |
| `"Tab"` | Tab | none | with the draft starting `/model `, `/effort `, `/model <model> ` or `/select `, replace the value with the next matching choice, cycling | not yet configurable (window.star:1012) | `window.star:995-1012` |
| `"Enter"` | Enter | none | with the draft exactly `/model` or `/effort`, open that picker; the typed word is dropped | not yet configurable (window.star:966-967) | `window.star:966-967` |
| `"Enter"`, `"Command+Enter"` | Enter, Alt+Enter | none | with a draft starting `/select`: `/select <email or name>` switches to that account; `/select` alone opens the /select card. With a draft starting `/account`: the account dialog | not yet configurable (window.star:1028-1035) | `window.star:1024-1035` |
| `limit_choice_keys` (07a) | | the offer's buttons | while the out-of-credits offer shows: take the other account or the other model | `limit_choice_keys` | `window.star:884-894` |
| `"Escape"` | Esc | | while the signed-out card shows (`centered_account_menu`): cancel it | not yet configurable (window.star:898) | `window.star:897-898` |

`model_effort_keys` is also written as window.star's fallback (`window.star:200`); they agree.

The `/model`, `/effort` and `/select` completions read the server's catalog and the AI's linked accounts at the time of
the press; Tab with no match does nothing.

Owner rules:
- AGENTS.md:129: Command-M opens the selected AI's model picker and Command-E its effort picker, on its open prompt; "a
  repeat of a picker's key steps to its next choice, wrapping, and the other key changes picker."
- AGENTS.md:350 (Glenn, 2026-12-02): "I want to remove the fast up/down switching. It's too easy for a casual user to
  accidentally do it, unintended." (`account_switch_keys` ships empty.)

Merged, not yet live (#973, 04d96d4d): `/select` is removed and answers "Use /account <email>." (02); `/account
<email>` switches account, `/account` alone opens the card of every linked account, and Tab completes after
`/account `. 10b, section 1.4.

### 2.3 The transcript and the output selection

The person reads the conversation: pages it, jumps to its start or end, selects an AI reply and steps between replies,
quotes text into the prompt, and copies a reply. The transcript keys are bound only on an AI tab whose prompt is open
(`window.star:1014-1019`); the selection keys only while an AI selection exists (`window.star:1052-1054`).

Order of priority: an open picker; the find bar's keys; the selection's keys (they win over the draft: Enter quotes
even while the draft holds a command); the transcript keys, unless an account binding holds the same chord this frame
(`window.star:1018`); then the prompt.

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| `{"Command+ArrowUp": "top", "Command+ArrowDown": "bottom", "Control+ArrowUp": "top", "Control+ArrowDown": "bottom", "PageUp": "page_up", "PageDown": "page_down"}` | Alt+Up/Down, Ctrl+Up/Down, PgUp/PgDn | a finger's drag scrolls (08) | `scroll_transcript`: to the oldest, to the newest, or a page (`ui_style.scroll_page_fraction` of the view, 08) | `transcript_scroll_keys` | `window.star:1015-1018` |
| `{"Shift+ArrowUp": "previous", "Shift+ArrowDown": "next", "Escape": "dismiss", "Enter": "quote"}` | the same | none | while an AI message is selected: select the previous or next AI message; drop the selection and give the prompt the focus; quote the selection into the prompt at its caret | `output_selection_keys` | `config.json:25` |
| `["Command+Shift+C"]` | Alt+Shift+C | none | copy the selected AI message, or else the newest AI reply, as its Markdown source (a reply still arriving, as far as it has come) | `copy_message_keys` | `config.json:28` |
| C with Command or Control | C with Alt (mac mode on) or Ctrl (off) | none | copy the transcript's AI selection as Markdown; plays the copy cue once; held repeats do nothing | not yet configurable (C++ at edit_keys.h:90-94) | `frame_host.cpp:2590-2598` |
| (pointer) drag | drag | none: a finger's drag scrolls | select text | not yet configurable | `frame_host.cpp:2656-2666` |
| (pointer) click on AI text | click | | an AI selection; the prompt loses the focus | not yet configurable | `frame_host.cpp:2681-2687` |
| (pointer) double-click | double-click | double tap | quote the paragraph into the prompt (10b, 2.9) | not yet configurable | `frame_host.cpp:2670-2680` |
| (pointer) click on a link | click | tap | open an `http` or `https` link | not yet configurable | `frame_host.cpp:2665-2666` |

Typing or pasting while an AI selection exists drops the selection (`frame_host.cpp:2599`). The default map of
`transcript_scroll_keys` lives in window.star only, written twice (`window.star:509-511` for the help sheet,
`:1015-1018` for the binding); the two agree. `output_selection_keys` and `copy_message_keys` are also window.star
fallbacks (`window.star:645`, `:647`) and agree with config.json.

No key starts an AI selection, and no key opens a link: both are pointer-only (Disagreements 6 and 7).

Owner rule (AGENTS.md:371, 2026-12-02): "we cant use cmd-up/down because that top/bottom of output window". Owner
(window.star:558-559, 2026-12-02): "cmd-H and double click are the only real things to do in output window mate".

Merged, not yet live (#941): the two Command entries become `"Command+Option+ArrowUp"` and `"Command+Option+ArrowDown"`
(Alt+Super+Up/Down on a PC), since Command-Up/Down open the session menu; the help sheet lists them again.

### 2.4 Find

The person presses the find chord on an AI tab, types, and steps through the matches. `find_keys` and
`find_bar_keys`, their values and the bar itself are 07b's. Two things about priority are this part's: the open chord
is bound on an AI tab with its prompt open and no picker (`window.star:1063-1065`); once the bar is open its keys are
bound last, so they win over holding and sending, over the selection's Enter and over the overlay's Escape, and every
account-switch binding is dropped (`window.star:1066-1071`). There is no find on the sprint tab or a terminal tab.

### 2.5 The tab strip and sessions

The person picks a tab by its number, by stepping, or by clicking it; drags a tab to reorder it; and, on an AI tab
whose AI has two live sessions or more, clicks the selected tab to drop its session menu. The keys are in 2.1.

- A click on a tab selects it. A click on the sprint tab, selected or not, takes its page back to the board's home
  (`view.cpp:7541-7544`).
- The tab cue (09) plays whenever the selected tab changes, whatever changed it (`view.cpp:7546-7548`).
- A drag moves a tab within its group; a drop on another group is refused unless that group's `accepts_from` names the
  first (`model.cpp:315-321`; `tab_groups`, 03).
- The session menu, in v1.0.19, opens only by the pointer: one click (not the second click of a double-click) on the
  AI tab that is already selected, when its AI has two live sessions or more (`view.cpp:9351-9389`). Once open, its
  keys are its own (07b). No key opens it (Disagreement 4).
- On a touch screen the session menu never shows (`view.cpp:9301`); a double tap on the selected AI tab opens the
  account menu (07b).

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| (pointer) click | click | tap | select the tab; on the sprint tab, home | not yet configurable | `view.cpp:7541-7548` |
| (pointer) click on the selected AI tab | click | none (double tap: account menu) | open the session menu | not yet configurable (C++ at view.cpp:9351) | `view.cpp:9351-9389` |
| (pointer) drag | drag | drag | reorder within the group | `tab_groups`, `reorder_tabs` (03) | `model.cpp:315-321` |

Merged, not yet live:
- #941 and #996: Command-Up/Down open the session menu from the keyboard, lit on the shown session, on every desktop
  and on a tablet with a keyboard; with the menu open, the tab keys select their tab and the menu follows to an AI's tab
  while Command is held (`ui_flags.session_menu_follows_tab_step`, shipped `true`). #996 also fixes a Prax fault: a
  modifier's own key-down no longer counts as a repeat (Prax pinned to 77764d7c), so holding Command is seen.
- #996: the tab cue no longer plays when the selection changes because the selected tab closed.

### 2.6 Terminal tabs

The person types into a shell. Every key that is not one of nexus's own chords goes to the shell; Escape is the
shell's, for vim and agents. Nexus's chords are captured ahead of the terminal, so Command-T, Command-W, Command-1 and
the rest still work in a terminal tab (`view.cpp:7493-7504`). On Linux and Windows Command is Alt, and Prax's terminal
gives every Alt chord nexus does not hold to the shell as Meta.

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| `"Escape"` | Esc | the key row's "esc" (iOS, 07b) | goes to the shell; never hides the overlay | not yet configurable (C++ at view.cpp:7514-7517) | `view.cpp:7514-7517` |
| Command chords nexus holds | Alt chords nexus holds | | nexus's | 2.1 | `view.cpp:7493-7504` |
| every other key | every other key, Alt chords as Meta | the software keyboard; the key row (iOS) | goes to the shell | not yet configurable | Prax |
| `"Command+Escape"` | Alt+Esc | | taken, does nothing | `window_keys` | `view.cpp:7512-7513` |
| `exit`, Control-D typed | the same | the same | the shell ends; the tab closes and the tab selected before it shows | not yet configurable | AGENTS.md:120 |

Owner (AGENTS.md:96): "On a terminal tab, Escape always goes to the terminal: vim, shells and agents need it."

### 2.7 The sprint tab (the board)

The person reads the board and scrolls it. Keys that no window binding holds go to the board's page
(`frame_host.cpp:2690-2698`). The board scrolls with the keys as Safari does (`board.cpp:1143-1188`). A held Up or Down
scrolls for as long as it is held, driven by the key going down and up, never by the system's repeat (motion: 08).

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| Up, PageUp, Home (no Option held) | the same | a finger's drag (08) | scroll up | not yet configurable (C++ at board.cpp:1149) | `board.cpp:1149` |
| Down, PageDown, End (no Option held) | the same | a finger's drag | scroll down | not yet configurable (C++ at board.cpp:1150) | `board.cpp:1150` |
| Space; Shift+Space | the same | | a page down; a page up; nothing with Command or Control held | not yet configurable (C++ at board.cpp:1151) | `board.cpp:1151-1152` |
| Command+Up, Command+Down | Alt+Up, Alt+Down (sent to the page as Home, End) | | to the top, to the bottom | not yet configurable (C++ at board.cpp:1182) | `board.cpp:1176-1188` |
| `reload_dashboard_keys` (none shipped) | | | reload the page | 2.1 | `window.star:810-812` |
| `"Command+1"` | Alt+1 | a tap on the sprint tab | select it; already selected, take the page home | `window_keys` | `view.cpp:1971-1984` |

A page that failed to load tries again by itself (`ui_style.dashboard_retry_seconds`, 03). Links and buttons on the
board's page are the page's own (Undetermined 2).

Merged, not yet live (#941, #996): `Command+ArrowUp` and `Command+ArrowDown` become window bindings on every tab, so
they no longer reach the board, and on the sprint tab they do nothing (Disagreement 8).

### 2.8 Cards, menus, the help sheet, the lock card and the Disconnected card

Their keys are 07a's and 07b's. What this part owns is the order in which they get a key (3.1) and what passes over
them (3.3).

### 2.9 The overlay: keys the system sees

The person shows and hides nexus from any app with one hotkey, and hides it with the system's own quit or close key;
nexus keeps running. These keys are handled outside the window's bindings.

| macOS chord | Linux/Windows chord | iOS/Android touch | action | configurable key | source |
|---|---|---|---|---|---|
| `{"code": "Backquote", "modifiers": "Command"}` | Windows: Alt+backquote. Linux: the desktop's shortcut running `nexus --toggle`, and the GlobalShortcuts portal (10b, 4.2) | none (no overlay) | show or hide the overlay, system-wide | `overlay_hotkey` | `config.json:108-111` |
| Command+Q | none | none | hide the overlay (only while it is the key window); repeats do nothing; nexus keeps running | not yet configurable (C++ at platform_mac.mm:286-293) | `platform_mac.mm:286-293` |
| | Alt+F4 (the system's close) | | hide the overlay; nexus keeps running | not yet configurable (C++ at main.cpp:1215-1218) | `main.cpp:1212-1218` |
| Command+Escape (with or without Shift, Control, Option) | | | AppKit never gives it to the view: taken ahead of it and pressed in the next frame, so `stop` works on macOS | not yet configurable (C++ at key_forward_mac.mm:10-27) | `main.cpp:727-737` |
| Command+H | | | the application menu's Hide loses its key, so Command-H is hide mode's | not yet configurable | `main.cpp:739-740`, `key_forward_mac.mm:32-48` |
| Command+Tab (the app switcher) | Alt+Tab, Win+Tab (Windows); Alt+Tab, Super+Tab (Linux) | | hides a shown overlay at once; the switcher gives the keyboard where it goes | not yet configurable | `main.cpp:706-714`, `:927-932` |

`overlay_hotkey` is also window.star's fallback (`window.star:455`, `:793`) and the C++ fallback
`style::kOverlayHotkey` (03); all three agree. The help sheet lists Command-Q only on macOS (`window.star:550-551`).

Owner rules:
- AGENTS.md:89: "Command-Q hides the macOS overlay, and Alt+F4 the Windows one (Windows' key for the same act), and it
  keeps its server connection active."
- AGENTS.md:93: "The hotkey is Command-backtick, the key left of 1, chosen by key position. It hides an overlay that is
  visible and has the keyboard, and shows it in every other case".

### 2.10 Phones and tablets

On a phone or tablet with no keyboard attached, the person taps instead. Some keys have a touch form: the account menu
under the selected AI tab (opened by a double tap) has a row for each of these keys, which runs exactly what the key
runs and shows only while the key is bound (`touch_keys.h:24-29`, `view.cpp:9280-9297`):

| key | value | source | configurable |
|---|---|---|---|
| `const:src/touch_keys.h:25:kTouchMenuKeys` | `{"hide_mode", HideMode}`, `{"picker:model", AccountAction "picker:model"}`, `{"picker:effort", AccountAction "picker:effort"}`, in that order | `touch_keys.h:25-29` | not yet configurable (C++ at touch_keys.h:25); a row goes when its key is unbound |
| `window.star:_phone:menu_rows` | `{"title": "New terminal", "command": "open_terminal"}` (while the window can open terminals), then `{"title": "Hide mode", "command": "hide_mode"}` | `window.star:771-775` | not yet configurable (window.star:771-775) |

| Key | Touch form | source |
|---|---|---|
| Command-H | the account menu's Hide mode row; the phone list's Hide mode row | `touch_keys.h:26`, `window.star:774` |
| Command-M, Command-E | the account menu's Model and Effort rows | `touch_keys.h:27-28` |
| Command-T | the strip's `+` (iOS); the phone list's New terminal row | `view.cpp:2169-2173`, `window.star:773` |
| Command-W on a terminal | the key row's "close" (iOS) | `remote_terminals.cpp:243-249` |
| Escape in the help sheet | a tap on its "esc" cap | `view.cpp:9686-9708` |
| Double-click quote | double tap | AGENTS.md:290 |
| Command-1 ... Command-0, Command-Left/Right | a tap on a tab; on the phone a row of its list (07b) | |

A hardware keyboard attached to a tablet or phone is the input, and the keys follow the desktop's rules
(`frame_host.cpp:2337`). Without one, a tap outside the prompt and not on a tab ends editing and lowers the software
keyboard; the next key, text or paste gives the prompt the focus again unless the find bar has it
(`frame_host.cpp:2335-2380`; tap slop `kTapSlop`, 08). On iOS and Android Escape with nothing open does nothing: there
is no overlay to hide (`main.cpp:1882-1883` sets the hide only for the desktop overlay).

First-frame values, set before the policy answers and replaced by it from the next frame
(`main_ios.cpp:452-454`, `main_android.cpp:629-631`):

| key | value | source | configurable |
|---|---|---|---|
| `const:src/main_ios.cpp:755:tapEndsEditing` | `true` | `main_ios.cpp:755` | replaced by `ui_flags.mobile_tap_ends_editing` |
| `const:src/main_android.cpp:804:tapEndsEditing` | `true` | `main_android.cpp:804` | replaced by `ui_flags.mobile_tap_ends_editing` |
| `const:src/main_ios.cpp:761:touchScreen` | `true` (never replaced) | `main_ios.cpp:761` | not yet configurable (C++ at main_ios.cpp:761) |
| `const:src/main_android.cpp:628:touchScreen` | `true` (set each frame) | `main_android.cpp:628` | not yet configurable (C++ at main_android.cpp:628) |
| `ui_flags.mobile_tap_ends_editing` | `true` | `config.json:617` | configurable: `ui_flags.mobile_tap_ends_editing` |

The phone form (`_phone`, `window.star:757-784`) hides the strip, turns tab reordering off and sets `focus_prompt`
false (3.2).

Owner (AGENTS.md:292, 2026-12-03): "i'd want to actually have the real keyboard used preferentially for any tablet, or
phone vs. text input, got it?"

Merged, not yet live (#975, 364baad1): on a touch screen, a finger's tap outside a picker's card (the model, effort,
account and sign-in pickers) closes it as Escape does.

## 3. Focus and dismissal

### 3.1 Who gets a key first

One key event is offered to these, in this order, and the first that takes it ends its journey (`FrameHost::route`,
`frame_host.cpp:2523-2720`; then the frame's bindings, `view.cpp:7504`, and the overlay's Escape, `view.cpp:7526-7529`):

1. **Notices end.** On an AI tab, a key that is not a modifier alone first clears the window's problem line and ends
   the session's sign-in notice; a line the key itself writes still shows (`frame_host.cpp:2529-2535`).
2. **Lock screen** (iOS): only plain Enter, plain Escape and the pointer reach it (`frame_host.cpp:2538`,
   `:2290-2305`). Enter (`ui_keys.confirm`) asks to unlock; Escape (`ui_keys.dismiss`) hides (`view.cpp:7162-7164`).
3. **Session menu, open** (opened by the pointer): plain Up, Down, Enter and Escape are its own; any other key closes
   it and goes on (`frame_host.cpp:2541`; `view.cpp:9317-9348`; 07b).
4. **A modal's Escape.** `ui_keys.dismiss` closes the topmost modal, with the cancel cue on the press
   (`frame_host.cpp:2545-2557`, `dismissModal` at `view.cpp:9599-9626`), unless an input method is composing in a
   field. The order, from `openModal` (`view.cpp:9589-9597`): the help sheet; the secret ask or vault; the server
   dialog; the account dialog or /select card; the account selector, the model picker and the effort picker. After a
   press closed a modal, that key's repeats and its lift are taken, so they close nothing under it.
5. **Help sheet**: every input is its own (`frame_host.cpp:2560`; 07a).
6. **Disconnected card**: only plain Escape, the bindings of `select_tab`, `open_terminal`, `close_terminal`,
   `close_tab` and `stop`, and the strip's presses pass (`frame_host.cpp:2384-2417`; 07a).
7. **The account dialog's list**: `ui_keys.previous` and `ui_keys.next` step its rows, wrapping
   (`frame_host.cpp:2567-2586`).
8. **The transcript's copy** (C with the copy modifier, 2.3) (`frame_host.cpp:2590-2598`).
9. **A picker or the account selector**: its bindings run; all other keys are taken (`frame_host.cpp:2611-2627`).
10. **The frame's bindings** (`captureShortcuts`, `view.cpp:7069-7110`): the window's keys, then the AI tab's, the
    selection's and the find bar's, each later binding of the same chord replacing an earlier one
    (`_bind`, `window.star:683-684`).
11. **The overlay's Escape**: `ui_keys.dismiss` hides the overlay when all of these hold (`view.cpp:7514-7529`): the
    tab is not a terminal; no picker; no secret ask; no account dialog; no tab is being dragged (then Escape cancels
    the drag); no input method is composing; and the window is the overlay (not `--windowed`, not iOS or Android).
12. **The focused field or page**: the prompt (05), a dialog's field, the board's page, a terminal's shell.

| key | value | source | configurable |
|---|---|---|---|
| `ui_keys.dismiss` | `"Escape"` | `config.json:606` | configurable: `ui_keys.dismiss` |
| `ui_keys.confirm` | `"Enter"` | `config.json:605` | configurable: `ui_keys.confirm` |
| `ui_keys.previous` | `"ArrowUp"` | `config.json:607` | configurable: `ui_keys.previous` |
| `ui_keys.next` | `"ArrowDown"` | `config.json:608` | configurable: `ui_keys.next` |
| `const:src/frame_host.cpp:2510:dismiss-fallback` | `"Escape"` when `ui_keys.dismiss` is empty | `frame_host.cpp:2510` | configurable: `ui_keys.dismiss` |

Where they act in v1.0.19: `ui_keys.dismiss` in steps 2, 4 and 11 and the help sheet; `ui_keys.confirm` on the lock
card, the vault list, the ask card and the server dialog (`view.cpp:6974`, `:7011`, `:7162`, `:7615`);
`ui_keys.previous`/`next` in the vault list and the account dialog's list (`view.cpp:6968-6969`,
`frame_host.cpp:2577-2578`). The session menu in v1.0.19 reads plain Up, Down, Enter and Escape from C++, not
`ui_keys` (Not yet configurable).

Owner rules:
- AGENTS.md:346: "Escape always backs out one context: a pop-up, the session menu, a drag. The last context is the
  overlay itself, so only with nothing else open does Escape hide it. Terminal tabs still give Escape to the terminal."
- AGENTS.md:96: "Escape dismisses an open account menu. With no menu or dialog open, Escape hides the overlay on the
  sprint tab and on an AI's tab."
- frame_host.cpp:2543-2544 (Glenn, 2026-12-03): "Feels like we should have a consistent sound when you esc backout of a
  modal popup".

Merged, not yet live:
- #996: the session menu opens by keys too, and its keys become `ui_keys.previous`, `next`, `confirm` and `dismiss`;
  while it is open only `session_menu_passes` pass. The policy modals (`archive_session`, `logout`) join the modal list
  and take plain Enter as yes and `ui_keys.dismiss` as no.
- #996: in an empty prompt, Up and Down step through the prompt history (05); Escape ends a browse and goes on.

### 3.2 The prompt's focus

On an AI tab the prompt takes the keyboard focus each frame, so the person can always type (`view.cpp:6824-6827`),
unless one of these holds: a picker is the prompt's input; the secret ask shows; the account dialog shows;
`focus_prompt` is false (the phone form); the person put the focus elsewhere (a tap outside on a touch screen, a click
on AI text); the find bar is open. The focus comes back with a double-click quote, the selection's dismiss, the find
bar's close, and, on a touch screen, the next key typed.

| key | value | source | configurable |
|---|---|---|---|
| `window.star:_phone:focus_prompt` | `False` (phone only; elsewhere the window's own default, true) | `window.star:763` | not yet configurable (window.star:763) |

### 3.3 What passes over a modal

While the account dialog, the secret ask or the server dialog shows, no window binding runs at all
(`view.cpp:7074-7076`). While the account selector or a picker shows, only bindings of these commands run
(`view.cpp:7083-7086`), and only the picker and the tab strip take the pointer (`frame_host.cpp:2611-2620`):

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:7083:over-selector` | `SelectTab`, `AccountAction`, `AccountPicker`, `AccountMenu`, `Help` | `view.cpp:7083-7086` | not yet configurable (C++ at view.cpp:7083) |

While the help sheet shows, nothing else runs (step 5). While the Disconnected card holds the tab, step 6 lists what
passes. The overlay hotkey is the system's and always works.

Owner (AGENTS.md:259): "Opening a dialog must not transfer native keyboard focus and trigger hiding."

### 3.4 Presses outside a card or menu

| Surface | Mouse press outside | Finger tap outside | source |
|---|---|---|---|
| Account selector, model and effort pickers | taken; closes nothing | taken; closes nothing | `frame_host.cpp:2611-2620` |
| Secret ask, vault, server dialog, account dialog | closes it (Prax's modal) | closes it | 07a |
| Help sheet | nothing | nothing (only its "esc" cap) | `view.cpp:9686-9708` |
| Session menu | closes it | (never shown) | `session_menu.h:7-14` |

Merged, not yet live: #975 (a finger's tap outside a picker closes it, as Escape); #996 (a press outside a policy
modal is no).

### 3.5 The overlay hides by itself

The overlay is for a quick look. It hides, without any setting, when the person leaves it:
- when it had the keyboard and loses it (`OverlayRules::observe`, `overlay.cpp:21-32`);
- when, `kKeyCheckSeconds` (08) after a show, it does not have the keyboard (`OverlayRules::keyCheck`,
  `overlay.cpp:34-40`);
- on the system's app switcher, at the switch, giving no keyboard back (`main.cpp:927-932`); on Linux the switch is
  seen as the loss of the keyboard while Alt or Super is held (`overlay.cpp:46-62`, `main.cpp:924-925`);
- on macOS, when another app activates while it shows (`platform_mac.mm:186-194`); on Windows, when another program
  comes to the front, except while a show is still being prepared (`main.cpp:934-940`);
- on macOS, when an app named in `hide_when_apps_open` opens a window over it (`main.cpp:715-724`).

A hide gives the keyboard back, on macOS and Windows, to the app the person was in, unless it is a hand-off: the app
switcher, a browser opened for sign-in (`overlay.cpp:68-70`, `main.cpp:336-340`).

| key | value | source | configurable |
|---|---|---|---|
| `hide_when_apps_open` | `["com.blacktree.Quicksilver"]` | `config.json:81` | configurable: `hide_when_apps_open` |

`hide_when_apps_open` is also window.star's fallback (`window.star:928`) and agrees.

Owner (AGENTS.md:95, 2026-12-02): "i would settle for just hide" ("This is not a setting"); (2026-12-03) "whenever I
launch quicksilver via control-space, can you please hide the nexus window."

## Disagreements

1. `/select` vs the ruling: the owner's newest word (AGENTS.md, 2026-12-04: "change \"/switch\" to \"/account\" which
   is a much better name") makes `/account <email>` the account command; v1.0.19 binds `/select` (`window.star:1028`)
   and opens the account dialog for `/account` (`window.star:1032-1035`). Merged on main (#973).
2. Command-W on an AI tab: the ruling (AGENTS.md:359-360, 2026-12-04: "Archive session?", "press enter, yes. cancel
   no.", "on not dirty.") archives the shown session; v1.0.19 does nothing there (`view.cpp:8002-8012`, AI group not
   closable at `window.star:689`). Merged on main (#944, #1003).
3. Command-1 and the board's home: AGENTS.md:117 says pressing Command-1 "also takes the board back home"; v1.0.19
   calls `Board::home` only when the sprint tab is already selected (`view.cpp:1974-1981`); from another tab the page
   shows as it was left.
4. No key opens the session menu in v1.0.19 (`view.cpp:9351-9389`, pointer only), against AGENTS.md:339 ("Every action
   has a key; the mouse is never required") and the ruling of 2026-12-04 (AGENTS.md:352: "cmd-up/down should show the
   menu under the AI"). Merged on main (#941, #996).
5. Command-Up/Down in v1.0.19 scroll the transcript to its ends (`window.star:1015-1016`); the newest ruling
   (AGENTS.md:350, 352, 2026-12-04) gives them to the session menu and the ends to Command-Option-Up/Down. Merged on
   main (#941).
6. No key starts an output selection: it starts only with a pointer drag or click in AI text
   (`frame_host.cpp:2656-2687`), against AGENTS.md:339.
7. No key opens a link in the transcript: only a click or tap (`frame_host.cpp:2665-2666`, `view.openLink`), against
   AGENTS.md:339.
8. Board Command-Up/Down on main: `board.cpp` maps them to the page's top and bottom (v1.0.19 `board.cpp:1176-1188`),
   but #941/#996 bind `Command+ArrowUp`/`Down` on every tab, so on main they never reach the board and do nothing on the
   sprint tab. Live in v1.0.19 they work; this becomes live with those merges.
9. A transcript control (a bus message's first line) acts only on a pointer press and lift
   (`frame_host.cpp:2630-2651`); no key reaches it, against AGENTS.md:339.
10. Command-N plays no cue in v1.0.19 (`view.cpp:8043-8046`); the ruling (AGENTS.md:98, 2026-12-04: "cmd-n should have
    a sound too", "rising in tone") gives it `sounds.session_new`. Merged on main (#996).

## Merged, not yet live

Inline under each item. Pointers: 1.1 (Option modifier, #941); 2.1 (Command-Up/Down, archive on Command-W,
Command-N cue and opening prompt, `session_menu_passes`, Command-L in progress #986); 2.2 (`/account`, #973); 2.3
(Command-Option-Up/Down, #941); 2.5 (keyboard session menu, following, Prax modifier fix, tab cue on close, #941 and
#996); 2.7 (board loses Command-Up/Down); 2.10 and 3.4 (tap outside a picker, #975); 3.1 (session menu on `ui_keys`,
policy modals, prompt history, #996).

## Not yet configurable

- Command and Option by key position: `style.h:92-101`.
- Which modifiers a chord may name: `window_app.cpp:27-37`.
- Mac mode's mapping: `edit_keys.h:64-84`.
- The transcript copy's modifiers (ignores `ui_keys.copy`): `edit_keys.h:90-94`, `frame_host.cpp:2590-2598`.
- Tab completion's key and commands: `window.star:995-1012`.
- Enter on `/model`, `/effort`: `window.star:966-967`.
- Enter and Command-Enter on `/select`, `/account`: `window.star:1028-1035`.
- Escape on the signed-out card: `window.star:897-898`.
- Click, double-click, drag and link presses in the transcript: `frame_host.cpp:2656-2687`.
- The session menu's opening click: `view.cpp:9351-9389`; its keys in v1.0.19: `view.cpp:9321-9326`.
- Escape in a terminal tab: `view.cpp:7514-7517`.
- The board's scroll keys: `board.cpp:1149-1152`, `:1176-1188`.
- Command-Q's hide: `platform_mac.mm:286-293`. Alt+F4's hide: `main.cpp:1215-1218`.
- Command-Escape forwarding and Command-H's release on macOS: `main.cpp:727-740`.
- The app switcher's hide: `main.cpp:706-714`, `:924-932`.
- The touch rows: `touch_keys.h:25-29`; the phone list's rows: `window.star:771-775`.
- First-frame `touchScreen`: `main_ios.cpp:761`, `main_android.cpp:628`.
- The key order of 3.1: `frame_host.cpp:2523-2720`.
- What passes over a selector: `view.cpp:7083-7086`.
- The phone's `focus_prompt`: `window.star:763`.
- The overlay's hide on blur, key check and app activation: `overlay.cpp:21-40`, `platform_mac.mm:186-194`,
  `main.cpp:934-940`.

## Undetermined

1. What Prax's text area does with each editing key (word steps on Option and Control, line moves, select all, undo),
   and which keys its terminal claims: Prax is not in this repository; looked at `edit_keys.h`, `window.star:533-539`.
2. Whether the board's page (HTML) has a keyboard path to its links and buttons (Tab focus, Enter): it is Prax's HTML
   view; looked at `board.cpp:1143-1260`.
3. Whether Prax kit buttons (the strip's `+`, the find bar's buttons, "show details" under a driver error at
   `view.cpp:1995-2003`) take keyboard focus by Tab and act on Enter or Space: Prax internals; looked at `view.cpp`.
4. Whether a finger's drag on a tab reorders it on iPad: the drag is Prax's tab strip; looked at `view.cpp:2134-2180`,
   `model.cpp:315-330`.
