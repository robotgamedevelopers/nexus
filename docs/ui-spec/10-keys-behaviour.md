# 07 Keys and behaviour

This part covers what each key does on each surface (B1), focus and dismissal (B3), the window's own commands and
actions (B4), limits (B5), notifications (B6), and the overlay's launch and show/hide behaviour. It describes vanilla
nexus as `policy/rules/config.json`, `policy/rules/client/window.star` and `policy/rules/client/accounts.star` ship it,
read at commit 9e91ef29. A fork or a person's layer may change any of it.

Not here, except by key: the keys inside a card or a menu popup (the account card, the `/account` picker, the model and
effort pickers' look, the vault, the secret ask, the server dialog, the limit-offer card's look) are in the cards part;
every cue (`sounds.*`) is in the sounds part; motion timings (`ui_style.overlay_*_seconds`, `ui_scroll.*`) are in the
motion part; words in `ui_text` other than the notification words are in the words part.

## Conventions

### How a chord is written and read

A chord is written as modifiers then a key, joined by `+`: `"Command+Shift+Enter"`. The parser is `chord`
(`src/window_app.cpp:27-53`). It accepts the modifiers `Command`, `Shift`, `Control`, `Alt`, `Super` and `Option`, and a
key that is one printable ASCII character (`"1"`, `"="`, `"+"`, `"?"`) or a Prax key name (`Enter`, `Escape`,
`ArrowUp`, `PageDown`, `Backspace`, `Delete`, `Tab`, ...). Any other modifier word makes the chord invalid, and an
invalid chord binds nothing.

`Command` and `Option` are read by key position, so the same chord sits under the same fingers on every keyboard:

| key | value | source |
|---|---|---|
| `const:src/style.h:92:kCommand(macOS, iPad)` | `PrAppModifierFlag_Super` (the Command key) | `src/style.h:92` |
| `const:src/style.h:93:kOption(macOS, iPad)` | `PrAppModifierFlag_Alt` (the Option key) | `src/style.h:93` |
| `const:src/style.h:100:kCommand(Linux, Windows)` | `PrAppModifierFlag_Alt` (the Alt key, left of space) | `src/style.h:100` |
| `const:src/style.h:101:kOption(Linux, Windows)` | `PrAppModifierFlag_Super` (the Windows key, left of Alt) | `src/style.h:101` |
| `const:src/style.h:97:kKeyboardPlatform(macOS, iPad)` | `"macos"` | `src/style.h:97` |
| `const:src/style.h:104:kKeyboardPlatform(Windows)` | `"windows"` | `src/style.h:104` |
| `const:src/style.h:106:kKeyboardPlatform(Linux)` | `"linux"` | `src/style.h:106` |

So in the tables below the "Linux/Windows" column is the macOS chord with Command pressed as Alt, Option as the
Windows (Super) key, and Control as Ctrl. `Control` is never remapped: terminals need it. `window.star:_pc_keys`
(`window.star:328-330`) is true for `"linux"` and `"windows"`; the help sheet and the limit-offer buttons then name keys
as a PC keyboard prints them ("Alt+Shift+/"), and macOS and iPad name them with Mac symbols ("⌘⇧/"). The help sheet
part owns those name tables.

### Press only, never repeat

A binding runs once per physical press (`View::uiKey`, `src/view.cpp:1230-1236`; `captureShortcuts`,
`src/view.cpp:7092-7097`). A held key's repeats are still captured, so they reach nothing under the binding, and they
do nothing. The exceptions are the chords listed in `repeating_keys`, the held Up/Down of the prompt history
(`ui_flags.prompt_history_repeat`), and the held Up/Down of an open session menu (`ui_flags.session_menu_repeats`).
Typing and editing in a text field are the field's own and repeat as the OS repeats them.

Owner rule (AGENTS.md:174, LOCKED 2026-12-02): "One sound per press, never on key repeat."

| key | value | source |
|---|---|---|
| `repeating_keys` | every chord bound to `select_tab` (the tab number keys and `tab_navigation`) | `window.star:1179` |

### Mac mode (text fields on a PC keyboard)

On Linux and Windows, `ui_flags.mac_mode` makes every text field (the prompt, the find bar, a dialog's field, a native
tab's text area) edit as a Mac's does, by key position (`src/edit_keys.h:64-84`, applied by `editKeyTaken`,
`src/frame_host.cpp:2657-2689`). It changes nothing on macOS and iPad. Nexus's own bindings and the prompt's own
captures (`ui_keys` paste, copy, cut, submit, queue, force_send, remove_attachment) go first and are never remapped.

| Held on a PC keyboard | mac mode on (shipped) | mac mode off |
|---|---|---|
| Alt + an editing key (A, C, X, V, Z, Y, arrows, Home, End, Backspace, Delete) | reaches the field as Command (Super) | dropped |
| Windows key + an editing key | reaches the field as Option (Alt): word moves | dropped |
| Ctrl + A, C, X, V, Z or Y | dropped | edits as on a PC; Ctrl+Y redoes (rewritten to Ctrl+Shift+Z) |
| Ctrl + an arrow, Backspace or Delete | steps by word (Prax) | edits as on a PC |

With mac mode off, `window.star:_ui_keys` (`window.star:345-352`) rewrites `ui_keys.copy`, `ui_keys.cut` and
`ui_keys.paste` from `Command+` to `Control+` on Linux and Windows before the window reads them. Configurable:
`ui_flags.mac_mode`.

Owner rule (window.star:332, 2026-12-02): "I would like a mode personally (mac mode), where on windows and PC, all
editing uses ALT instead of CTRL", "Make it on by default."

### Validation

The window refuses a policy answer whose `ui_keys` or `ui_flags` holds a name the build does not know
(`src/window_app.cpp:880-899`). The C++ fallbacks for both groups are generated from `config.json`
(`cmake/ui_defaults.cmake` writes `nexus_ui_defaults.inc`), so they hold the same values. The retired flag
`hide_on_blur` is accepted and ignored (`src/window_app.cpp:893-896`).

## B1 Keys, by surface

Each table's first column is the configurable key, the second the chord as the source writes it.

### Every tab (the window's own keys)

Bound by the `window` event (`window.star:883-899`) from `window_keys`, `hide_mode_keys`, `help_keys`,
`tab_navigation` and `tab_reorder`. They are captured ahead of every claim, a terminal's included
(`src/view.cpp:7493-7496`). A person rebinds them with the whole map in their config (configurable: `window_keys`,
`hide_mode_keys`, `help_keys`, `tab_navigation`, `tab_reorder`).

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `window_keys["Command+1"]` ... `window_keys["Command+0"]` | `"Command+1"` ... `"Command+9"`, `"Command+0"` | Alt+1 ... Alt+0 | `"tab_1"` ... `"tab_10"`: select the tab at that place in the strip's order; a number with no tab does nothing | `window.star:720` |
| `window_keys["Command+="]` | `"Command+="` | Alt+= | `"zoom_in"`: text scale up one step | `window.star:721` |
| `window_keys["Command+Shift++"]` | `"Command+Shift++"` | Alt+Shift+= (named so by the help sheet) | `"zoom_in"` | `window.star:722` |
| `window_keys["Command+-"]` | `"Command+-"` | Alt+- | `"zoom_out"`: text scale down one step | `window.star:723` |
| `window_keys["Command+T"]` | `"Command+T"` | Alt+T | `"open_terminal"`: a terminal tab at the end of the terminals, shown | `window.star:724` |
| `window_keys["Command+N"]` | `"Command+N"` | Alt+N | `"new_session"`: a new session of the AI in front (AI tab only) | `window.star:727` |
| `window_keys["Command+ArrowUp"]` | `"Command+ArrowUp"` | Alt+↑ | `"previous_session"`: open the session menu, or move its light up (AI tab only) | `window.star:736` |
| `window_keys["Command+ArrowDown"]` | `"Command+ArrowDown"` | Alt+↓ | `"next_session"`: open the session menu, or move its light down (AI tab only) | `window.star:737` |
| `window_keys["Command+W"]` | `"Command+W"` | Alt+W | `"close_tab"`: close a closable tab; on an AI tab rebound to `archive_session` (below) | `window.star:738` |
| `window_keys["Command+Escape"]` | `"Command+Escape"` | Alt+Esc | `"stop"`: send a stop for the AI's session (AI tab only; nothing on the sprint tab or a terminal) | `window.star:739` |
| `hide_mode_keys` | `["Command+H"]` | Alt+H | `hide_mode`: toggle hide mode for every AI tab | `window.star:214` |
| `help_keys` | `["Command+Shift+?", "Command+Shift+/"]` | Alt+Shift+/ | `help`: open the help sheet (it does not close it) | `window.star:293` |
| `tab_navigation` | `{"Command+ArrowLeft": -1, "Command+ArrowRight": 1}` | Alt+← / Alt+→ | `select_tab` the tab before or after; bound only while there is a tab | `window.star:891` |
| `tab_navigation_wrap` | `False` | | the step stops at the strip's ends; true wraps | `window.star:893` |
| `tab_reorder` | `{"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}` | Alt+Shift+PgUp / PgDn | `move_tab`: move the selected tab one place within its group | `window.star:895` |
| `reload_dashboard_keys` | `[]` | | none shipped; bound, it reloads a dashboard tab's page (dashboard tabs only) | `window.star:221` |
| `ui_keys.dismiss` | `"Escape"` | Esc | hide the overlay, after every inner context has had it (B3, "Escape priority") | `config.json:660` |

Owner rules:
- AGENTS.md:111: "Command-1 to Command-0 select tabs 1 to 10 in the strip's current order. Command-1 is the sprint tab,
  and pressing it also takes the board back home. A key with no tab does nothing." (See Disagreements: the board goes
  home only when the sprint tab is already selected.)
- AGENTS.md:116: "Command-plus (with or without Shift) and Command-minus change the text scale for every tab at once, in
  steps of 0.1 from 0.5 upward." The step and range are `ui_style.zoom_step`, `ui_style.zoom_min`, `ui_style.zoom_max`
  (look part); the clamp is `client.star:decide("text_zoom")` (`policy/rules/client.star:4-7`).
- AGENTS.md:130 (2026-11-30): "Command-H toggles hide mode, on by default ... On macOS Command-H never hides nexus".
- AGENTS.md:121: "Command-Escape stops the AI's work. Escape alone does not stop".
- AGENTS.md:194: "Command-Escape always sends a stop to the server, whatever the window shows".
- AGENTS.md:109: "Click-drag or Command-Shift-PageUp/PageDown reorders a tab within its group."

The text scale's change runs through `client.star:decide`, which clamps the step count between the window's minimum and
maximum.

### An AI tab

Bound by the `window` event when the tab is an AI's (`window.star:900-912`, `:1042-1171`).

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `prompt_selection_shortcuts` | `{"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}` | Alt+Shift+← / → | `select_prompt`: extend the prompt's selection to its start or end | `window.star:901` |
| `model_effort_keys` | `{"Command+M": "model", "Command+E": "effort"}` | Alt+M / Alt+E | open the model or effort picker; bound while the prompt is open and no account picker is | `config.json:20` |
| `account_shortcuts` | `{}` | | none shipped; a chord to an account command | `window.star:907` |
| `account_picker_shortcuts` | `{}` | | none shipped; a chord that opens or steps the account picker | `config.json:18` |
| `account_switch_keys` | `{}` | | none shipped; a chord to -1 or 1 cycles signed-in accounts, on an empty prompt only | `config.json:19` |
| `window_keys` chord of `close_tab` on an AI tab | (the `close_tab` chord) | | `archive_session` (B4, "Command-W") | `window.star:1105-1108` |
| `transcript_scroll_keys` | `{"Command+Option+ArrowUp": "top", "Command+Option+ArrowDown": "bottom", "Control+ArrowUp": "top", "Control+ArrowDown": "bottom", "PageUp": "page_up", "PageDown": "page_down"}` | Alt+Super+↑/↓, Ctrl+↑/↓, PgUp/PgDn | `scroll_transcript`: to the oldest, the newest, or a page (`ui_style.scroll_page_fraction` of the view); bound while the prompt is open, unless an account binding holds the chord | `window.star:1110-1113` |
| `clear_draft_keys` | `["Command+Backspace", "Command+Delete"]` | Alt+Backspace / Alt+Del | `clear_composer`: clear the draft, the held bubble and every waiting attachment, and cancel a goal being typed | `window.star:1148` |
| `limit_choice_keys.account` | `"Command+Shift+A"` | Alt+Shift+A | `resolve_limit account`: while the Fable limit offer shows and offers an account | `window.star:975` |
| `limit_choice_keys.model` | `"Command+Shift+O"` | Alt+Shift+O | `resolve_limit model`: while the offer shows and offers a model | `window.star:980` |
| `window.star:1101:Tab` | `"Tab"` | Tab | `replace_draft`: complete `/model `, `/effort `, `/model <m> ` and `/account ` drafts to the next matching choice, cycling | `window.star:1087-1101` |
| `window.star:1055:Enter` | `"Enter"` | Enter | with the draft exactly `/model` or `/effort`, open that picker (the typed word is dropped, `src/view.cpp:1356-1357`) | `window.star:1054-1055` |
| `window.star:1126:/account` | `"Enter"`, `"Command+Enter"` | Enter, Alt+Enter | with a draft starting `/account`, `account_menu select`: `/account <email or name>` switches to it, `/account` alone opens the account card | `window.star:1125-1127` |

The model and effort pickers, once open, own Up, Down, Enter, Escape and the `model_effort_keys` chords, and every other
binding but `select_tab` is dropped (`window.star:1056-1083`); their keys are in the cards part. The account card's keys
(`account_picker_keys`, default `{"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}`
at `window.star:989` and `accounts.star:64`) are in the cards part.

Owner rules:
- AGENTS.md:123: "Command-M opens the selected AI's model picker and Command-E its effort picker, on its open prompt; a
  repeat of a picker's key steps to its next choice, wrapping, and the other key changes picker."
- docs/policy.md:98 quoting Glenn, 2026-12-02: "I want to remove the fast up/down switching. It's too easy for a casual
  user to accidentally do it, unintended." (`account_switch_keys` ships empty.)
- AGENTS.md:178 (LOCKED 2026-12-02, rule 8): "Command-Delete also takes away every attachment waiting above the prompt,
  images and files, with the draft, whether or not there is text, on the key".

### The prompt

The prompt's own keys are captured on the prompt's box (`src/view.cpp:6631-6656`), not bound by the policy. A press is
detected with the `ui_keys` chord, and then reported to the policy's `prompt_key` event under a literal name
(`src/view.cpp:6891-6896`): `"Enter"`, `"Command+Enter"` or `"Command+Shift+Enter"`, whatever `ui_keys` binds.

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `ui_keys.submit` | `"Enter"` | Enter | reported as `"Enter"` to `prompt_key` (with `hold_on_enter`: hold, or release when empty) | `config.json:652` |
| `ui_keys.queue` | `"Command+Enter"` | Alt+Enter | reported as `"Command+Enter"` (with `hold_on_enter`: send the queue) | `config.json:653` |
| `ui_keys.force_send` | `"Command+Shift+Enter"` | Alt+Shift+Enter | reported as `"Command+Shift+Enter"` (force full send) | `config.json:654` |
| `ui_keys.paste` | `"Command+V"` | Alt+V (Ctrl+V with mac mode off) | paste: text under the paste threshold goes into the draft; text at or over it, an image or a file becomes an attachment (B5) | `config.json:655` |
| `ui_keys.copy` | `"Command+C"` | Alt+C (Ctrl+C with mac mode off) | copy the prompt's selection; a quote is copied whole | `config.json:656` |
| `ui_keys.cut` | `"Command+X"` | Alt+X (Ctrl+X with mac mode off) | cut the prompt's selection | `config.json:657` |
| `ui_keys.remove_attachment` | `"Backspace"` | Backspace | with the caret at the prompt's start and nothing selected, remove the newest waiting attachment | `config.json:658` |
| `ui_keys.history_previous` | `"ArrowUp"` | ↑ | in an empty, focused prompt with nothing over it: recall the next older prompt sent in this session | `config.json:663` |
| `ui_keys.history_next` | `"ArrowDown"` | ↓ | while browsing: the next newer, then the empty prompt | `config.json:664` |
| `window.star:589:newline` | `"Shift+Enter"` | Shift+Enter | new line (the text area's own key; listed by help) | `window.star:589` |
| `window.star:602:word` | `"Alt+ArrowLeft"`, `"Alt+ArrowRight"`, `"Alt+Backspace"`, `"Alt+Delete"` | Super+arrows (mac mode), Ctrl+arrows (off) | move or delete by word (Prax's text area; the help row names the chord per platform) | `window.star:602-604` |

The prompt's text never takes a key a window binding holds (`editKeyTaken`, `src/frame_host.cpp:2669-2670`). While the
prompt is a picker's input (`pickerInput`), Enter, Command-Enter, paste and the history keys do nothing in it
(`src/view.cpp:6636-6641`). While an input method composes, Enter and Escape are the input method's.

Prompt history (`routePromptHistory`, `src/view.cpp:9379-9433`) runs only on an AI tab with `ui_flags.prompt_history`,
the prompt focused and empty (or holding the recalled entry unedited, caret at its end), and no find bar, account
selector, account picker or model/effort picker. Escape ends a browse and goes on to what Escape does. No step plays a
cue. A repeat steps only with `ui_flags.prompt_history_repeat`.

Owner rule (AGENTS.md:122, 2026-12-04): "In the prompt window, if the prompt is empty, can you plesae make up/down
select through a list (with repeat) of things I have typed", "no wrap".

### The transcript and the output selection

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `output_selection_keys` | `{"Shift+ArrowUp": "previous", "Shift+ArrowDown": "next", "Escape": "dismiss", "Enter": "quote"}` | same | bound only while an AI message is selected: move the selection to the previous or next AI message, drop it (the prompt takes the focus), or quote it into the prompt at the caret | `config.json:25` |
| `copy_message_keys` | `["Command+Shift+C"]` | Alt+Shift+C | copy the selected AI message, or else the newest AI reply, as its Markdown source (a reply still growing as far as it has come) | `config.json:28` |
| `const:src/edit_keys.h:89:outputCopyModifiers` | C with Command or Control | C with Alt (mac mode on) or Ctrl (off) | copy the transcript's AI selection; plays `sounds.copy` once; ignores `ui_keys.copy` | `src/edit_keys.h:89-94`, `src/frame_host.cpp:2790-2797` |

Pointer and touch:
- A drag selects text (mouse, trackpad). On a touch screen a finger's drag scrolls and never selects (AGENTS.md:283).
- A click on AI text makes an AI selection and takes the focus from the prompt (`src/frame_host.cpp:2899-2905`).
- A double-click (a double tap on a touch screen) quotes the paragraph under it into the prompt (B4, "Double-click
  quotes").
- Typing or pasting while an AI selection exists drops the selection (`src/frame_host.cpp:2799`).
- Only `http` and `https` links open (link part).

Window.star's selection map and config.json's agree (`window.star:710` repeats `config.json:25`; `window.star:712`
repeats `config.json:28`).

### The find bar

Bound on an AI tab with its prompt open, no account picker and no model/effort picker (`window.star:1155-1164`).

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `find_keys` | `{"Command+F": "open", "Command+G": "next", "Command+Shift+G": "previous"}` | Alt+F, Alt+G, Alt+Shift+G | open the find bar (or focus it); next and previous bind only while it is open | `config.json:26` |
| `find_bar_keys` | `{"Enter": "next", "Shift+Enter": "previous", "Escape": "close"}` | same | while open: next match, previous match, close the bar | `config.json:27` |

While the bar is open its keys are bound last, so they win over holding, sending, the selection's Enter and the
overlay's Escape, and every `account_action switch:` binding is dropped (`window.star:1158-1159`). The find bar is on AI
tabs only. Its matching rules (wrap, case, start) are in the transcript part. `window.star:714-715` repeat
`config.json:26-27` and agree.

### Tabs and the strip (pointer)

- A click on a tab selects it. A click on the sprint tab, selected or not, takes its page home (`src/view.cpp:7538-7541`).
- A single click on the selected AI tab whose AI has two live sessions or more opens the session menu; a press on a tab
  not selected only selects it, and a double-click opens nothing (`src/view.cpp:9845-9873`). On a touch screen the
  double tap on the tab opens the account menu instead (cards part).
- A drag moves a tab within its group; a cross-group drop leaves it in place (`accepts_from` lets a fork allow it).
- The tab blip (`sounds.tab`) plays when the selection changes, but not when it changes because the selected tab closed
  (`src/view.cpp:7543-7551`).

### The session menu (keys)

The session menu's look and rows are in the cards part. Its key routing is `routeSessionMenu`
(`src/view.cpp:9708-9916`); while open it is modal for keys.

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `ui_keys.previous` | `"ArrowUp"` | ↑ | move the light up (also the `previous_session` chord) | `config.json:661` |
| `ui_keys.next` | `"ArrowDown"` | ↓ | move the light down (also the `next_session` chord) | `config.json:662` |
| `ui_keys.confirm` | `"Enter"` | Enter | show the lit session, close the menu, play `sounds.confirm` even for the session already shown | `config.json:659` |
| `session_menu_passes` | `["new_session", "archive_session", "help", "select_tab"]` | | these bindings still run: the menu closes on the press and the key acts on the tab the menu was under; Command-W asks about the lit session | `window.star:751` |

- `ui_keys.dismiss` closes the menu, silent unless `sounds.menu_close` is set, and selects again the tab the menu first
  opened on (`src/view.cpp:9833-9842`).
- Plain Left and Right, every other key, text, paste and composition are taken and do nothing.
- Each step plays the step cue; a repeat steps only with `ui_flags.session_menu_repeats` (`src/view.cpp:9824`).
- The light stops at the ends; `ui_flags.session_menu_wrap_sessions` wraps it.
- With `ui_flags.session_menu_follows_tab_step`, a `select_tab` chord pressed with the menu open selects its tab and the
  menu follows: it opens under that tab if it is an AI's with sessions, else none shows. Letting go of the Meta key ends
  the following (`src/view.cpp:9752`; see Disagreements for Linux and Windows).
- On a touch screen the menu opens by the keys only, and any press closes it (`src/view.cpp:9711-9724`).

### Terminal tabs

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `const:src/view.cpp:7514:terminal-escape` | Escape | Esc | goes to the terminal's program; never hides the overlay | `src/view.cpp:7512-7514` |
| `const:src/terminals.cpp:claimKeys` | every Alt chord not captured by nexus | every Alt chord not captured by nexus | goes to the shell as Meta (Prax's terminal claims them) | `src/view.cpp:7493-7496` |
| `window_keys["Command+Escape"]` on a terminal | | | captured, does nothing | `src/view.cpp:7512-7513` |

- Nexus's own chords (Command on macOS, Alt on Linux and Windows) are captured ahead of the terminal, so they keep
  working in a terminal tab.
- `exit` or Control-D in the shell closes the tab, and the tab selected before it shows (AGENTS.md:114).
- A remote terminal (the server's shell, shown on a phone or tablet) has a key row under its screen
  (`src/remote_terminals.cpp:224-248`):

| key | value | source |
|---|---|---|
| `const:src/remote_terminals.cpp:227:key-row` | `{"esc", Escape}, {"tab", Tab}, {"ctrl", (toggles Control)}, {"←", Left}, {"↓", Down}, {"↑", Up}, {"→", Right}` | `src/remote_terminals.cpp:227-229` |
| `const:src/remote_terminals.cpp:245:close-cap` | `"close"`: ends the shell, as Command-W does | `src/remote_terminals.cpp:245-247` |
| `const:src/remote_terminals.cpp:197:remote-scrollback` | `0` | `src/remote_terminals.cpp:197` |

Owner rule (AGENTS.md:90): "On a terminal tab, Escape always goes to the terminal: vim, shells and agents need it."

### The sprint tab (board, dashboard)

Keys not held by a window binding go to the board's page (`src/frame_host.cpp:2911-2918`). The board scrolls them
itself, like Safari (`src/board.cpp:1143-1236`):

| key | value | source |
|---|---|---|
| `const:src/board.cpp:1149:scroll-up-keys` | Up, PageUp, Home (no Option held) | `src/board.cpp:1149` |
| `const:src/board.cpp:1150:scroll-down-keys` | Down, PageDown, End (no Option held) | `src/board.cpp:1150` |
| `const:src/board.cpp:1151:space` | Space: a page down; Shift+Space a page up; nothing with Command or Control | `src/board.cpp:1151-1152` |
| `const:src/board.cpp:1180:command-arrows` | Command+Up/Down to the top/bottom; on Linux and Windows sent to the page as Home/End | `src/board.cpp:1176-1188` |

A held Up or Down scrolls by key-down and key-up, never by the OS repeat (AGENTS.md:264-267). The hold speed and tap
time are `ui_scroll.hold_pixels_per_second` and `ui_scroll.hold_tap_seconds` (motion part). Command-Up and Command-Down
never reach the board in the shipped profile (see Disagreements). With no binding in `reload_dashboard_keys` the board
has no reload key; a page that failed retries by itself.

Owner rule (AGENTS.md:264): "Up and Down scroll for as long as the key is held, driven by key-down and key-up, never by
key repeat."

### The help sheet

Open, the sheet is modal over the whole window (`helpInput`, `src/view.cpp:10133-10197`):

| key | value | source |
|---|---|---|
| `const:src/view.cpp:10149:help-close` | `ui_keys.dismiss` (`"Escape"` when it is empty): closes the sheet, `sounds.cancel` | `src/view.cpp:10149-10157` |
| `const:src/view.cpp:10159:help-line` | Up / Down (no modifier): one row up or down | `src/view.cpp:10159-10160` |
| `const:src/view.cpp:10161:help-page` | PageUp; PageDown or Space; Shift+Space: a page (the view less one row) | `src/view.cpp:10161-10163` |
| `const:src/view.cpp:10164:help-ends` | Home or Command+Up: top; End or Command+Down: bottom | `src/view.cpp:10164-10165` |

The wheel scrolls it. Every other key, the help keys included, text, paste and every mouse press do nothing. On a touch
screen with no keyboard, a tap on the "esc" key cap in the card's corner is Escape; any other tap does nothing.

Owner rule (src/view.cpp:10152, 2026-12-02): "fully model. nothing until you esc."

### Lock screen

Live only on iOS: the iOS window is locked from its first frame and locks again after `lock_idle_minutes` without input
(`src/main_ios.cpp:832-842`). On macOS, Linux and Windows the lock exists only for the `--locked` screenshot fixture
(`src/main.cpp:250`). Android has no lock (`src/main_android.cpp:24-26`).

| key | value | source |
|---|---|---|
| `lock_idle_minutes` | `10` (whole minutes, 1 to 240; not in config.json) | `window.star:882` |
| `const:src/client_lock.cpp:7:idle-floor` | `1` second | `src/client_lock.cpp:7` |
| `const:src/frame_host.cpp:2474:lock-takes` | pointer events, and Enter or Escape with no modifier; nothing else reaches anything | `src/frame_host.cpp:2474-2489` |

While locked, `ui_keys.confirm` or a click on the card asks the system to unlock; `ui_keys.dismiss` hides the overlay
(`src/view.cpp:7165-7167`). It has no cancel and plays nothing on Escape.

Owner rule (AGENTS.md:96-97): "The desktop client does not ask for a separate nexus unlock." "nexus does not create a
live client lock, authenticator, idle-lock timer or session-lock watcher."

### The "Disconnected" card

While the card holds an AI or dashboard tab, only these pass (`disconnectedPasses`, `src/frame_host.cpp:2568-2600`):

| key | value | source |
|---|---|---|
| `const:src/frame_host.cpp:2573:disconnected-escape` | Escape with no modifier: hides the overlay; never takes the card down | `src/frame_host.cpp:2573` |
| `const:src/frame_host.cpp:2578:disconnected-bindings` | the bindings of `select_tab`, `open_terminal`, `close_terminal`, `close_tab`, `archive_session`, `stop` | `src/frame_host.cpp:2574-2588` |
| `const:src/frame_host.cpp:2590:disconnected-strip` | presses, moves and lifts of a press begun in the tab strip | `src/frame_host.cpp:2590-2600` |

Everything else (typing, Enter, paste, clicks, double-clicks, scrolls, hide mode, help, find) is taken and does
nothing. Terminal tabs are never held. The overlay hotkey is the system's and always works.

Owner rule (AGENTS.md:205, 2026-11-30): "Modal within the current tab. I can still switch to other tabs, cmd-t, cmd-w",
"ESC", "cmd-~", "but nothing else really.", "oh and teh ESC doesn't dismiss the modal, in this case, it has no cancel.
ESC = hide overlay".

### Policy modals (archive session, log out)

Enter with no modifier, on its press, is yes (`src/frame_host.cpp:2752-2762`); `ui_keys.dismiss` is no
(`dismissModal`); a press outside the card is no (`src/view.cpp:7693-7698`). No other key reaches anything. The cards
part has the rest.

### The overlay (system keys)

| key | chord (macOS) | chord (Linux/Windows) | action | source |
|---|---|---|---|---|
| `overlay_hotkey` | `{"code": "Backquote", "modifiers": "Command"}` | Alt+` (Windows); Linux: see "The hotkey" | show or hide the overlay, system-wide | `config.json:108-111` |
| `const:src/platform_mac.mm:286:command-q` | Command+Q | (none) | hides the overlay; repeats do nothing; only while the overlay is the key window | `src/platform_mac.mm:286-296` |
| `const:src/main.cpp:1284:close-requested` | | Alt+F4 (Windows' close) | hides the overlay; nexus keeps running | `src/main.cpp:1281-1287` |
| `const:src/key_forward_mac.mm:16:command-escape-monitor` | Command+Escape (with any of Shift, Control, Option) | | taken ahead of AppKit, which never gives it to the view, and pressed in the next round; repeats dropped | `src/key_forward_mac.mm:10-27`, `src/main.cpp:782-793` |
| `const:src/key_forward_mac.mm:35:release-hide-key` | Command+H | | the application menu's Hide loses its key, so Command-H is hide mode's | `src/key_forward_mac.mm:31-50`, `src/main.cpp:794-795` |
| (the OS app switcher) | Command+Tab | Alt+Tab, Win+Tab (Windows); Alt+Tab, Super+Tab (Linux) | hides a shown overlay at once; the keyboard goes where the switcher sends it | `src/main.cpp:761-769`, `:979-987` |

The help sheet lists Command-Q ("Hide nexus (keeps running)") on macOS only (`window.star:613-615`).

Owner rules:
- AGENTS.md:83: "Command-Q hides the macOS overlay, and Alt+F4 the Windows one (Windows' key for the same act), and it
  keeps its server connection active."
- AGENTS.md:87: "The hotkey is Command-backtick, the key left of 1, chosen by key position. It hides an overlay that is
  visible and has the keyboard, and shows it in every other case".
- AGENTS.md:89 (2026-12-02): "When ctrl-tab is pressed (handled by OS), please hide nexus overlay", "cmd-tab", "same
  for other platforms (e.g alt-tab on windows)".

### Phones and tablets (touch)

Touch forms of the keys (`src/touch_keys.h:24-29`): on a touch screen with no keyboard, the account menu's rows run
exactly what the key runs, and show only while the key is bound.

| key | value | source |
|---|---|---|
| `const:src/touch_keys.h:25:touch-rows` | `{"hide_mode", HideMode}`, `{"picker:model", AccountAction "picker:model"}`, `{"picker:effort", AccountAction "picker:effort"}`, in that order | `src/touch_keys.h:25-29` |
| `window.star:_phone:menu_rows` | `{"title": "New terminal", "command": "open_terminal"}` (while the window can open terminals), then `{"title": "Hide mode", "command": "hide_mode"}` | `window.star:858-862` |

Touch equivalents:

| Key | Touch equivalent | source |
|---|---|---|
| Command-H | the account menu's Hide mode row; on the phone also the list's Hide mode row | `src/touch_keys.h`, `window.star:861` |
| Command-M, Command-E | the account menu's Model and Effort rows | `src/touch_keys.h` |
| Command-T | the strip's "+" (iOS), the phone list's New terminal row | `src/view.cpp:7976-7977` |
| Command-W on a remote terminal | the key row's "close" | `src/remote_terminals.cpp:245` |
| Escape in a picker or selector | a finger's tap outside the card | `src/frame_host.cpp:2814-2834` |
| Escape in the help sheet | a tap on the "esc" cap | `src/view.cpp:10176-10195` |
| Double-click quote | double tap | AGENTS.md:283 |
| Session menu | Command-Up/Down only (with a hardware keyboard); a press anywhere closes it | `src/view.cpp:9711-9724` |

A hardware keyboard attached to a tablet or phone is the input, and the keys follow the desktop's rules: a tap in the
transcript keeps the prompt editing (`src/frame_host.cpp:2520-2521`). Without one, a tap outside the prompt (and not on a
tab) ends editing and lowers the software keyboard; the next key, text or paste gives the prompt the focus again unless
the find bar has it (`src/frame_host.cpp:2519-2566`). A press that moves more than the tap slop is no tap:

| key | value | source |
|---|---|---|
| `const:src/frame_host.cpp:2509:kTapSlop` | `10` (logical px) | `src/frame_host.cpp:2509` |
| `const:src/frame_host.cpp:2821:kTapSlop(outside-tap)` | `10` (logical px) | `src/frame_host.cpp:2821` |

First-frame flags, set before the policy answers and replaced by it at the next frame:

| key | value | source |
|---|---|---|
| `const:src/main_ios.cpp:754:dialogsAtTop` | `true` | `src/main_ios.cpp:754` |
| `const:src/main_ios.cpp:755:tapEndsEditing` | `true` | `src/main_ios.cpp:755` |
| `const:src/main_ios.cpp:761:touchScreen` | `true` (never replaced: the double-tap account menu, not the pointer's session menu) | `src/main_ios.cpp:761` |
| `const:src/main_android.cpp:803:dialogsAtTop` | `true` | `src/main_android.cpp:803` |
| `const:src/main_android.cpp:804:tapEndsEditing` | `true` | `src/main_android.cpp:804` |
| `const:src/main_android.cpp:628:touchScreen` | `true` (set each frame) | `src/main_android.cpp:628` |

From the policy, each frame: `dialogsAtTop` from `ui_flags.mobile_top_dialogs`, `tapEndsEditing` from
`ui_flags.mobile_tap_ends_editing`, `fullWidthMessages` from `ui_flags.mobile_full_width_replies`
(`src/main_ios.cpp:452-454`, `src/main_android.cpp:629-631`). The phone form (`window.star:_phone`, `:844-870`) sets
`focus_prompt` false, hides the strip and disables tab reordering.

Owner rule (AGENTS.md:285, 2026-12-03): "i'd want to actually have the real keyboard used preferentially for any tablet,
or phone vs. text input, got it?"

## B3 Focus and dismissal

### Escape priority

One press of `ui_keys.dismiss` does exactly one of these, the first that applies (`FrameHost::route`,
`src/frame_host.cpp:2708-2764`; then the round's bindings and `build`, `src/view.cpp:7511-7526`):

1. The lock screen is up: Escape hides the overlay.
2. The session menu is open: it closes, back to the tab it opened on.
3. A modal is open, and no input method is composing in a field: `dismissModal` (`src/view.cpp:10085-10114`) plays
   `sounds.cancel` on the press and closes the topmost, in the order of `openModal` (`src/view.cpp:10074-10083`):

| key | value | source |
|---|---|---|
| `const:src/view.cpp:10074:modal-priority` | help sheet, policy modal, secret ask, server choice, account modal or account dialog, account selector (also the model and effort pickers) | `src/view.cpp:10074-10083` |

4. The help sheet: closed above; nothing else reaches.
5. The "Disconnected" card: Escape passes to the hide (step 8).
6. A binding that holds Escape this round wins: the find bar's close, the output selection's dismiss, an open account
   picker's cancel, the sign-in card's cancel (`window.star:985`).
7. Prompt history: Escape ends a browse and goes on.
8. Escape hides the overlay, when all hold (`src/view.cpp:7511-7526`): the tab is not a terminal; no picker input; no
   secret ask; no account dialog; no tab is being dragged (then Escape cancels the drag); no input method is composing;
   and the window has a hide (not `--windowed`).

Held Escape: once a press closed a modal, its repeats are taken until the key's lift, so they close nothing under it
(`src/frame_host.cpp:2733-2746`).

Owner rules:
- AGENTS.md:90: "Escape dismisses an open account menu. With no menu or dialog open, Escape hides the overlay on the
  sprint tab and on an AI's tab."
- AGENTS.md:93 (2026-12-03): "Feels like we should have a consistent sound when you esc backout of a modal popup";
  "a popup with no cancel (the Disconnected card, the lock screen) plays nothing".
- AGENTS.md:81-82: "`--windowed` gives an ordinary opaque window instead, in which Escape does nothing."

### The prompt's focus

The prompt takes the focus each round (`src/view.cpp:6819-6823`) unless any holds: it is a picker's input; the secret
ask shows; the account dialog shows; `focus_prompt` is false (the phone form); it is already focused; the person
dismissed it (a tap outside, a click on AI text); the find bar is open. A double-click quote, the output selection's
dismiss, and the next typed key after a touch dismissal give it back.

| key | value | source |
|---|---|---|
| `window.star:_phone:focus_prompt` | `False` (phone only; elsewhere the C++ default applies) | `window.star:850` |

### Outside presses

| Surface | Mouse press outside | Finger tap outside | source |
|---|---|---|---|
| Account selector, model/effort picker | taken, closes nothing | does what Escape does (past `kTapSlop`, nothing) | `src/frame_host.cpp:2811-2834` |
| Policy modal | no | no | `src/view.cpp:7693-7698` |
| Secret ask, vault | cancels the request | cancels the request | `src/view.cpp:6923`, `:6997` |
| Help sheet | nothing | nothing (only the "esc" cap) | `src/view.cpp:10176-10195` |
| Session menu | closes it | closes it | `src/view.cpp:9711-9718` |

### What passes over a modal

While the account dialog, the secret ask or the server choice shows, no window binding runs at all
(`src/view.cpp:7076-7078`). While the account selector or a picker shows, only these bindings run
(`src/view.cpp:7086-7090`), and only the picker and the tab strip take pointer input:

| key | value | source |
|---|---|---|
| `const:src/view.cpp:7086:over-selector` | `SelectTab`, `AccountAction`, `AccountPicker`, `AccountMenu`, `Help` | `src/view.cpp:7086-7090` |

While a policy modal or the help sheet shows, no binding runs (`src/frame_host.cpp:2748-2762`). The open session menu
lets `session_menu_passes` through.

Owner rule (AGENTS.md:252): "Opening a dialog must not transfer native keyboard focus and trigger hiding."

### Notices end on the next key

On an AI tab, the next key that is not a modifier alone clears the window's problem line and ends the session's
sign-in notice before the key is handled, so a line the key itself writes still shows (`src/frame_host.cpp:2711-2720`).

### Hide on blur, the app switcher and launchers

The overlay hides, never by setting:
- when it had the keyboard and loses it (`OverlayRules::observe`, `src/overlay.cpp:21-32`);
- when, `kKeyCheckSeconds` after a show, it does not have the keyboard (`OverlayRules::keyCheck`,
  `src/overlay.cpp:34-40`);
- on the OS app switcher, on the switch, with no keyboard handed back (`src/main.cpp:979-987`). On Linux the switch is
  seen as the loss of the keyboard while Alt or Super is held (`src/overlay.cpp:51-68`);
- on macOS, when another app activates while it shows (`src/platform_mac.mm:187-194`); on Windows, when another program
  comes to the front, except during a reveal (`src/main.cpp:988-995`);
- on macOS, when an app named in `hide_when_apps_open` opens a window over it (`src/main.cpp:771-779`).

| key | value | source |
|---|---|---|
| `hide_when_apps_open` | `["com.blacktree.Quicksilver"]` | `config.json:81` |
| `const:src/main.cpp:296:kKeyCheckSeconds` | `0.5` | `src/main.cpp:296` |

A hide gives the keyboard back, on macOS and Windows, to the app the person was in, unless it is a hand-off (the app
switcher, a browser opened for sign-in) (`src/overlay.cpp:74-76`).

Owner rule (AGENTS.md:89, 2026-12-02): "i would settle for just hide" ("This is not a setting"); 2026-12-03: "whenever
I launch quicksilver via control-space, can you please hide the nexus window."

## B4 Client commands and actions

### The command table

`window.star:_COMMANDS` (`window.star:174-202`) names every nexus slash command, where it is answered and whether it
needs the model. None needs the model, so every one runs in every state (out of credits, signed out, mid-turn) and never
goes to the AI as a prompt (`_NEXUS_COMMANDS`, `window.star:205`; configurable: `prompt_commands`). A line starting with
`/` that is not in the table goes to the AI as a prompt.

| key | value | source |
|---|---|---|
| `window.star:_COMMANDS` | `{"/help": ("window", False), "/info": ("server", False), "/usage": ("server", False), "/account": ("window", False), "/logout": ("window", False), "/model": ("server", False), "/effort": ("server", False), "/goal": ("server", False), "/name": ("server", False), "/compact": ("server", False), "/clear": ("server", False), "/quiet": ("window", False), "/loud": ("window", False), "/secrets": ("window", False), "/stop": ("window", False), "/close": ("window", False), "/restart": ("window", False), "/quit": ("window", False)}` | `window.star:174-202` |
| `window.star:_REMOVED_COMMANDS` | `{"/select": "Use /account <email>.", "/switch": "Use /account <email>.", "/login": "Use /account <email>."}` | `window.star:105-106` |
| `window.star:_UNLISTED_COMMANDS` | `["/secrets"]` (works typed, not on the help sheet) | `window.star:99` |

A "server" command goes up as the person's text; the server answers it, marks the answer so hide mode shows it, and
never hands it to a driver. Owner rule (AGENTS.md:131, 2026-11-30): "you should think about all the slash commands and
which ones MUST wowrk even when out of credits."

### How the window runs a typed line (`prompt_key`)

On Enter or Command-Enter in the prompt, the policy's `prompt_key` (`window.star:1182-1263`) answers with operations,
in this order of tests:

| Draft (trimmed) and key | Operations | source |
|---|---|---|
| `/help ...`, Enter or Command-Enter | `help`: the sheet opens, the draft is cleared, a sign-in card is dismissed | `window.star:1186-1187`, `src/view.cpp:5776-5784` |
| `/restart`, Enter or Command-Enter | `restart`: this window restarts (never the server or a session) | `window.star:1188-1189` |
| `/restart <anything>` | notice | `window.star:1190-1191` |
| `/quiet`, `/quiet on`, `/quiet off`, `/loud` | `quiet` or `loud` (`/quiet off` and `/loud` are loud) | `window.star:1192-1193` |
| `/stop ...` | `stop`: a stop is sent (AI tab only) | `window.star:1194-1195` |
| `/quit` | `quit`: the window quits | `window.star:1196-1197` |
| `close_session.confirm`, Enter only | `close_session`: the window asks the server to close the session | `window.star:1199-1200` |
| `/close`, Enter or Command-Enter | the draft becomes `close_session.confirm`, and `close_session.ask` shows | `window.star:1201-1202` |
| `/close <anything>` | notice | `window.star:1203-1204` |
| `/clear`, Enter, signed out | `clear_local`: the window's own copy of the transcript and the draft clear; a sign-in card is dismissed | `window.star:1205-1206`, `src/view.cpp:5786-5793` |
| exactly `/logout`, Enter | `sign_out`: the log-out modal asks, naming the account (cards part) | `window.star:1207-1209`, `src/view.cpp:5796-5807` |
| exactly `/logout`, any other key | notice | `window.star:1210` |
| a removed command | notice (`_REMOVED_COMMANDS`) | `window.star:1215-1216` |
| another "window" command with words after it | notice (`_COMMAND_PROBLEMS`, or the usage line); never sent, draft kept | `window.star:1217-1219` |
| empty, nothing held, Command-Enter | `nudge` (cosmetic) | `window.star:1232-1233` |
| empty, nothing held, Enter | `nudge`, plus `take_queue` when the AI works with prompts queued | `window.star:1234-1237` |
| with `hold_on_enter`, not starting `/`: see the LOCKED table below | `hold`, `release`, `nudge`, `interrupt` | `window.star:1238-1258` |
| otherwise, Enter | `send` | `window.star:1259-1260` |
| otherwise, Command-Enter | `queue` | `window.star:1261-1262` |

| key | value | source |
|---|---|---|
| `close_session.confirm` | `"/close confirm"` | `config.json:22` |
| `close_session.ask` | `"Press Enter to close this session. Its place under the session limit is freed, the server keeps its transcript and never reuses its id, and a new session with this AI starts. Clear the prompt to keep it open."` | `config.json:23` |
| `window.star:1191:restart-words` | `"/restart takes nothing after it. It restarts this window only, never the server or any AI's session."` | `window.star:1191` |
| `window.star:1204:close-words` | `"Type /close and press Enter: it asks before it closes this session."` | `window.star:1204` |
| `window.star:1210:logout-words` | `"Press Enter to sign out of the selected account."` | `window.star:1210` |
| `window.star:_COMMAND_PROBLEMS["/quiet"]` | `"/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on."` | `window.star:141` |
| `window.star:_COMMAND_PROBLEMS["/loud"]` | `"/loud takes nothing after it: it turns sounds back on."` | `window.star:142` |
| `window.star:_COMMAND_PROBLEMS["/quit"]` | `"/quit takes nothing after it: type /quit alone to quit this window."` | `window.star:143` |
| `window.star:_COMMAND_PROBLEMS["/logout"]` | `"/logout takes nothing after it: it signs out of this conversation's account."` | `window.star:144` |
| `window.star:_COMMAND_PROBLEMS["/secrets"]` | `"Use /secrets, /secrets NAME or /secrets set NAME."` | `window.star:145` |
| `window.star:154:account-problem` | `"Close the open picker first, then press Enter on " + name + "."` | `window.star:153-154` |
| `window.star:156:usage-problem` | `name + " takes nothing after it." + (" " + usage)` | `window.star:155-156` |

`window.star:225-228` (`_CLOSE_SESSION`) repeats `close_session` from config.json, and they agree. The server decides
whether the session closes; it refuses one the AI works in.

### Commands the C++ handles before the policy

`promptKey` (`src/view.cpp:5735-5935`):
- `/secrets`, `/secrets NAME`, `/secrets set NAME` open the vault on the names, a value or the write page
  (`src/view.cpp:5739-5753`). NAME is up to 128 letters, digits and underscores, not starting with a digit; anything
  else shows `ui_text.secrets_usage`. The vault is the cards part.
- `/logout` is never sent as a message, whatever the policy answers (`src/view.cpp:5810-5815`).
- `/restart` is the window's even when an older bundle answers it as a message (`src/view.cpp:5816-5828`).
- A `/goal <text>` send plays the send blip as any prompt does; no other slash command does (`View::goalSetText`,
  `src/view.h:867-878`; `src/view.cpp:5915-5921`).
- A plan whose text is over the prompt limit is refused with `ui_text.prompt_failure` (`src/view.cpp:5768-5771`).

### Prompting and sending (LOCKED 2026-12-02)

With `hold_on_enter` (shipped on), the window does this for a draft that does not start with `/`
(`window.star:1232-1258`; carried out at `src/view.cpp:5768-5935`). "Held" counts the held bubble and any ready
attachment (`src/view.cpp:5761`). "Busy" is the server's cursor: busy, working or checking credits.

| key | value | source |
|---|---|---|
| `hold_on_enter` | `true` | `config.json:91` |

| Prompt | Held | AI | Key | Operations | Sound and effect |
|---|---|---|---|---|---|
| text | any | any | Enter | `hold`: the text joins the held bubble | `sounds.hold` |
| empty | yes | any | Enter | `release`: the held bubble is sent | `sounds.send` |
| empty | no | busy, queued > 0 | Enter | `nudge`, `take_queue`: the real interrupt | `sounds.nudge` and the scanner flash |
| empty | no | busy with nothing queued, or idle | Enter | `nudge` (cosmetic) | `sounds.nudge` and the scanner flash |
| any | yes | busy | Command-Enter | `nudge`, `interrupt`, `release`: the full send | `sounds.nudge` and the flash; no send blip |
| any | yes | idle | Command-Enter | `nudge`, `release` | `sounds.nudge` and the flash; no send blip |
| text | no | any | Command-Enter | `release`: the draft is sent | `sounds.send` |
| empty | no | any | Command-Enter | `nudge` (cosmetic) | `sounds.nudge` and the flash |
| any | any | busy | Command-Shift-Enter | `nudge`, `interrupt`, `release`: the force full send | `sounds.nudge` and the flash |
| any | any | idle | Command-Shift-Enter | `nudge`, `release` | `sounds.nudge` and the flash |

Every sound plays on the press, before the work, and a send this window refuses makes none. A draft plus held bubble over
the prompt limit is refused with `ui_text.combined_message_limit` (`src/view.cpp:5874-5879`). Slash-command drafts skip
this table and run directly. Without `hold_on_enter` (a fork), Enter sends and Command-Enter queues.

Owner rule (AGENTS.md:145, LOCKED, Glenn, 2026-12-02): "the design is now locked. no more changes to prompting and
queing, knight rider, sounds, interrupt, nudge, and full send OK?" The code above matches the table at AGENTS.md:156-166
row for row.

### Tab selection, new session, session step

- `select_tab` (`src/view.cpp:8075-8084`, `select` at `:1974-1987`): selects the tab; a dashboard tab not selected has
  its latest frame prepared behind it; the sprint tab already selected goes home. With the session menu open or
  following, the menu follows (B1, "The session menu").
- `new_session` (`src/view.cpp:8210-8214`): on an AI tab, a new session of that AI copying the shown session's account,
  model and effort; `sounds.session_new` once, before the create goes (`src/frame_host.cpp:2085-2102`). A second press
  while the first waits does nothing.
- `step_session` (`src/view.cpp:8215-8220`): on an AI tab, opens the session menu with the shown session lit.

Owner rule (AGENTS.md:92, 2026-12-04): "cmd-n should have a sound too", "rising in tone".

### Command-W: close and archive

`close_tab` (`src/view.cpp:8167-8195`):
- Nothing on the sprint tab (the primary chat) or on a tab the policy says is not closable. Shipped groups
  (`window.star:774-778`): dashboards and AIs not closable, terminals closable.
- On a closable tab: `sounds.session_close` once on the press, then the tab closes. A terminal's tab gives the selection
  to the tab before it in its group, else the one after it in its group, else the model's choice; its shell ends.

`archive_session` (Command-W on an AI tab, `src/view.cpp:8221-8256`):
1. From the open session menu, the session lit there; otherwise the shown one.
2. A new session's page not yet made by the server closes at once, with no question.
3. With fewer than two live sessions: does what `close_tab` does (nothing, in the shipped profile).
4. If `ui_flags.archive_clean_session_without_asking` and the session looks clean and the tab has no draft, held bubble
   or queue: archived at once, `sounds.session_close`, no question.
5. Otherwise the `archive_session` modal asks (cards part); its yes archives with the close cue.
6. A tab showing no session that can be archived shows `"This tab shows no session that can be archived."`
   (`src/view.cpp:8240`).

Modal actions are a closed set in C++ (`window_app.h kModalActions`; dispatch at `src/view.cpp:9530-9536`):
`archive_session` and `logout`.

Owner rules:
- AGENTS.md:114: "On an AI's tab whose AI has two live sessions or more, Command-W archives the session it shows, after
  asking (Sessions, below); with one it does as before (nothing, unless the window description makes AI tabs closable);
  on the sprint tab it does nothing."
- `src/view.cpp:8244` (2026-12-04): "When is the cmd-w on dirty not going to prompt?" / "on not dirty."
- AGENTS.md:209: "A person closes a session with `/close` and its confirm (`/close confirm`, wording in
  `policy/rules`)".

### Double-click quotes

A double-click (double tap) on a block in an AI tab's transcript (`src/frame_host.cpp:2885-2894`, `quoteIntoPrompt` at
`src/view.cpp:9350-9377`): the whole paragraph (an AI block as its Markdown source, a code block as its lines, a table
as the cell) goes to the end of the draft as `> ` lines and two line feeds, a blank line after any text before it. The
caret goes to the end, the prompt takes the focus, nothing is sent, nothing stays selected, and the transcript does not
move. A quote past the prompt's room is cut, with the cut line. The output selection's Enter quotes at the caret instead
of the end. Owner rule (AGENTS.md:127, 2026-11-29): "Double click on text in the output window is supposed to add it to
the prompt window as a quote, and then move my input cursor below it \n\n".

### Copy

Three copies, each playing `sounds.copy` once on the press: the prompt's selection (`ui_keys.copy`), the transcript's
selection (`outputCopyModifiers`), and the message (`copy_message_keys`). The two transcript copies give Markdown source
(`selectedReplyParts`, `src/view.cpp:9296-9340`).

## B5 Limits

| key | value | source |
|---|---|---|
| `const:src/reply_images.h:56:kMaxPerMessage` | `8` images per message; past it one line (`ui_text.image_more`) | `src/reply_images.h:56`, `src/view.cpp:2969-2971` |
| `const:src/frame_host.h:259:kMaxAttachmentBytes` | `32 * 1024 * 1024` (32 MiB per attachment) | `src/frame_host.h:259` |
| `const:src/frame_host.h:260:kMaxAttachmentsHeld` | `4 * kMaxAttachmentBytes` (128 MiB waiting at once) | `src/frame_host.h:260` |
| `const:src/frame_host.h:262:kAttachmentReaders` | `4` reads at once | `src/frame_host.h:262` |
| `const:src/frame_host.h:273:pastePreviewBytes` | `4096`: a text paste of this many bytes or more becomes `pasted.txt` | `src/frame_host.h:273` |
| `const:src/frame_host.cpp:2944:paste-too-big` | `"The paste exceeds the 32 MiB attachment limit."` | `src/frame_host.cpp:2944` |
| `const:src/view.h:1100:kPromptBytes` | `32 * 1024` (the most a prompt holds; more is cut, with the cut line) | `src/view.h:1100` |
| `const:src/tab_order.h:187:kMaxSavedTerminals` | `32` terminals reopened at launch | `src/tab_order.h:187` |
| `const:src/view.h:576:kMaxSentPictures` | `32` sent pictures kept | `src/view.h:576` |
| `const:src/voice/voice_turn.h:64:kMaxListenSeconds` | `55` | `src/voice/voice_turn.h:64` |
| `const:src/voice/voice_turn.h:65:kFinishSeconds` | `4` | `src/voice/voice_turn.h:65` |
| `const:src/view.cpp:1091:kTail` | `280` bytes of a spoken reply shown on the phone list | `src/view.cpp:1091` |
| `const:src/board.cpp:48:kReloadHoldSeconds` | `5` | `src/board.cpp:48` |
| `const:src/terminal_launch.h:53:kWsl2ProbeTimeoutSeconds` | `60` | `src/terminal_launch.h:53` |
| `const:src/terminals.cpp:211:scrollback` | `kPrTerminalScrollbackDefault` (Prax; `10000` in the Prax copies on disk) | `src/terminals.cpp:211` |
| `const:src/native_tabs.cpp:13:rows` | `12` (a native tab's text area) | `src/native_tabs.cpp:13` |
| `const:src/window_app.h:118:kLockIdleMinutesDefault` | `10` | `src/window_app.h:118` |
| `const:src/window_app.h:119:kLockIdleMinutesMost` | `240` | `src/window_app.h:119` |
| `const:src/main.cpp:293:kLockTickSeconds` | `5` | `src/main.cpp:293` |
| `const:src/main.cpp:300:kTabWaitSeconds` | `20` (a `--tab` past the launch's tabs waits for the server's AIs) | `src/main.cpp:300` |

Owner rule (AGENTS.md:275, 2026-11-29): "it should load in background, and i should be able to type past it".

## B6 Notifications

When the server marks a session as needing the person (a question, a long finished turn, a failure) and the window is
not showing it, the window posts a system notification (`FrameHost::stepAttention`, `src/frame_host.cpp:2216-2264`):
- At most one per AI per `ui_style.notification_interval_seconds`.
- None when `ui_flags.notifications` is false, or for an AI named in `notification_quiet_ais`.
- The title and body are `ui_text`, with `{ai}` the AI's name, its first letter capitalised if it is a lowercase ASCII
  letter (`src/frame_host.cpp:2253-2254`). A text the server sent with the mark replaces the body
  (`src/frame_host.cpp:2258`).
- A click shows nexus on that AI's tab. A mark read anywhere withdraws the notification.
- How it shows (`noticeLook`, `src/notice_look.h:18-21`): while nexus is active and `notification_when_active` is
  false, no banner and no sound; otherwise a banner, with the system sound if `notification_sound`.

| key | value | source |
|---|---|---|
| `ui_flags.notifications` | `true` | `config.json:678` |
| `ui_flags.notification_sound` | `true` | `config.json:680` |
| `ui_flags.notification_when_active` | `true` | `config.json:681` |
| `ui_style.notification_interval_seconds` | `60` | `config.json:507` |
| `notification_quiet_ais` | `[]` | `config.json:80` |
| `ui_text.notification_question_title` | `"{ai} has a question"` | `config.json:590` |
| `ui_text.notification_finished_title` | `"{ai} finished"` | `config.json:591` |
| `ui_text.notification_failed_title` | `"{ai} needs you"` | `config.json:592` |
| `ui_text.notification_question_body` | `"{ai} asked you something."` | `config.json:593` |
| `ui_text.notification_finished_body` | `"{ai} finished a long turn."` | `config.json:594` |
| `ui_text.notification_failed_body` | `"{ai} ran into a problem."` | `config.json:595` |

Per platform:

| Platform | How | Values | source |
|---|---|---|---|
| macOS | UNUserNotificationCenter; asks permission at the first post; one notification per session (identifier `nexus-session-<id>`); while nexus is active, banner, list and sound unless `notification_when_active` is false (then list only) | sound: the system default | `src/platform_mac.mm:531-627` |
| Linux | `org.freedesktop.Notifications` over the session bus; replaces the session's earlier notice; default action | see rows below | `src/desktop_notify.cpp:401-422` |
| Windows | a balloon on a notification-area icon, shown as a toast; no banner: the icon stands without the balloon | see rows below | `src/platform_win.cpp:215-380` |
| iOS, Android | none | | |

| key | value | source |
|---|---|---|
| `const:src/desktop_notify.cpp:404:app_name` | `"nexus"` | `src/desktop_notify.cpp:404` |
| `const:src/desktop_notify.cpp:410:action` | `{"default", "Show"}` (no action for session 0) | `src/desktop_notify.cpp:410` |
| `const:src/desktop_notify.cpp:413:sound-name` | `"message-new-instant"`, else `suppress-sound` | `src/desktop_notify.cpp:413-414` |
| `const:src/desktop_notify.cpp:415:urgency` | `0` (low) when there is no banner | `src/desktop_notify.cpp:415` |
| `const:src/desktop_notify.cpp:417:expire_timeout` | `-1` (the server's own) | `src/desktop_notify.cpp:417` |
| `const:src/platform_win.cpp:282:tray-tip` | `"nexus: an AI needs you"` | `src/platform_win.cpp:282` |

Owner rule (AGENTS.md:136): "a "needs you" mark the person is not looking at posts a system notification, at most one
per AI per `ui_style.notification_interval_seconds`, off by `ui_flags.notifications` or per AI by
`notification_quiet_ais`, worded by `ui_text`; clicking it shows nexus on that AI's tab".

## Launch and the overlay

### Nothing shows at launch

Launch creates the overlay window hidden, sized to the screen, registers the hotkey, and shows nothing and takes no focus
(`start`, `src/main.cpp:1041-1131`). A registered hotkey plays `sounds.startup`. The link connects meanwhile. A
`/restart` that replaces a shown overlay shows the new one once the old has ended.

Owner rule (AGENTS.md:86): "At launch and relaunch nothing shows: no window, no single frame, and no change of focus.
... The one exception is a hotkey that fails to register, because then nothing else could show nexus."

### The hotkey

The policy's `overlay` event returns `overlay_hotkey` (`window.star:879-880`); `overlayBinding`
(`src/window_app.cpp:1292-1310`) reads it as a physical key code (a UI Events `code`) and modifiers, and falls back to
`kOverlayHotkey` with a logged reason when it cannot. The window reads the policy again every second and registers a
changed hotkey (`src/main.cpp:1227-1240`).

| key | value | source |
|---|---|---|
| `const:src/style.h:115:kOverlayHotkey` | `{.code = PrAppKeyCode_Backquote, .modifiers = kCommand}` | `src/style.h:115` |
| `const:src/hotkey_portal.cpp:27:kTrigger` | `"ALT+grave"` | `src/hotkey_portal.cpp:27` |
| `const:src/hotkey_portal.cpp:25:kDescription` | `"Show or hide nexus"` | `src/hotkey_portal.cpp:25` |
| `const:src/hotkey_portal.cpp:292:portal-skipped` | `"GNOME"`, `"KDE"` (desktops where the portal is not used) | `src/hotkey_portal.cpp:292` |

Per platform:
- macOS: Command-backtick, registered system-wide; it takes over macOS's "move focus to next window" key while nexus
  runs.
- Windows: Alt-backtick, registered system-wide.
- Linux (Wayland): no client can hold a global key. The registration reports not supported, and the window listens for
  `nexus --toggle`, which the desktop's own shortcut runs (`src/main.cpp:1087-1100`); each request is a press. Beside
  it, on a desktop that is not GNOME or KDE, the GlobalShortcuts portal binds `kTrigger`.
- iOS, Android: no hotkey.

The hotkey hides an overlay that is visible and has the keyboard, and shows it in every other case
(`OverlayRules::hotkey`, `src/overlay.cpp:13-15`). On macOS its show and hide zoom and fade (motion part); elsewhere they
are immediate (`src/main.cpp:349-351`).

### Hotkey failure

If the hotkey does not register (`src/main.cpp:1101-1110`): one line on stderr naming the key code and the reason
("another app or the system holds it" or "no global hotkeys") and pointing at `overlay_hotkey`; on Windows a message
box says the same (`src/platform_win.cpp:126-132`), on Linux a notification (`src/platform_linux.cpp:51-53`), on macOS
nothing more (`src/platform_mac.mm:257`). No startup cue plays, and the overlay shows at launch (`src/main.cpp:1125-1126`).

### Hiding and quitting

Command-Q (macOS) and Alt+F4 (Windows) hide the overlay and keep nexus and its server connection running (B1, "The
overlay"). A normal window's close is left to the system. `/quit` quits the window. A hide plays `sounds.close` when
the overlay was shown, closes the vault, and cancels any account picker (`src/main.cpp:360-369`).

### `--windowed`

`--windowed` gives an ordinary opaque window (`src/main.cpp:190`): no hotkey, no hide, so Escape, Command-Q's hide and
the hide on blur do nothing (`view.hide` is unset). Owner rule (AGENTS.md:81-82): "`--windowed` gives an ordinary opaque
window instead, in which Escape does nothing."

### Overlay flags

| key | value | source |
|---|---|---|
| `ui_flags.overlay_blur` | `false`: the overlay's backdrop is transparent; true blurs it | `config.json:667` |
| `ui_flags.overlay_accessory` | `true`: on macOS nexus runs as an Accessory app, no Dock icon | `config.json:668` |
| `ui_flags.protect_overlay_focus` | `true`: the overlay guards its keyboard focus while shown and keyed | `config.json:669` |
| `ui_flags.foreground_priority` | `true`: on macOS a show or hide runs as user-interactive activity, and the window is tracked for priority | `config.json:675` |

## Other ui_flags

The flags not described above, with where they act. Each is read live.

| key | value | source |
|---|---|---|
| `ui_flags.dashboard_background_updates` | `true`: the board's page keeps updating while not shown (`src/view.cpp:9159`) | `config.json:670` |
| `ui_flags.opaque_history_backdrop` | `false` (`src/view.cpp:527`) | `config.json:671` |
| `ui_flags.mobile_top_dialogs` | `true`: on a phone or tablet, dialogs stand at the top, above the software keyboard | `config.json:672` |
| `ui_flags.mobile_tap_ends_editing` | `true`: a tap outside the prompt lowers the software keyboard | `config.json:673` |
| `ui_flags.mobile_full_width_replies` | `true` | `config.json:674` |
| `ui_flags.notch_aware` | `true`: the strip keeps out of a display's notch (`src/view.cpp:2114`) | `config.json:676` |
| `ui_flags.performance_recording` | `true`: frame timing is recorded (`src/main.cpp:1329`) | `config.json:677` |
| `ui_flags.mac_mode` | `true` | `config.json:679` |
| `ui_flags.session_menu_wrap_sessions` | `false` | `config.json:682` |
| `ui_flags.session_menu_follows_tab_step` | `true` | `config.json:683` |
| `ui_flags.archive_clean_session_without_asking` | `true` | `config.json:684` |
| `ui_flags.session_menu_repeats` | `true` | `config.json:685` |
| `ui_flags.prompt_history` | `true` | `config.json:686` |
| `ui_flags.prompt_history_repeat` | `true` | `config.json:687` |

## Disagreements

1. `hold_on_enter` fallback: `config.json:91` says `true`; `window.star:513`, `:674`, `:678` and `:1238` read it with
   `config.get("hold_on_enter", False)`. Reached only without the shipped config.
2. Help keys close the sheet: `window.star:290-292` says the help keys "open and close the sheet"; the code
   (`src/view.cpp:10153-10158`) closes it on Escape only, and docs/ui-configuration.md:617 agrees with the code.
3. Session menu follow ends on Meta: `src/view.cpp:9752` ends the following when `PrAppKey_Meta` goes down or up. On
   Linux and Windows Command is Alt (`src/style.h:100`), so letting go of Alt does not end it; `window.star:747` says
   the menu follows "while Command is held".
4. Session menu wrap: `src/session_menu.h:17-20` says the light wraps at the ends ("i want the up/down to wrap
   around"); `ui_flags.session_menu_wrap_sessions` is `false` (`config.json:682`), and `src/session_menu.h:86-88` and
   `window.star:729` say it stops at the ends.
5. Board Command-Up/Down: `src/board.cpp:1176-1188` maps Command-Up/Down to the page's top and bottom, but
   `window_keys["Command+ArrowUp"]`/`["Command+ArrowDown"]` (`window.star:736-737`) are bound on every tab, so route
   gives them to the window (`src/frame_host.cpp:2911-2915`), where `step_session` does nothing off an AI tab.
6. `src/edit_keys.h:18` and `window.star:338` say Command-Up/Down go to the transcript's top and bottom; they open the
   session menu (`window.star:736-737`); the ends moved to `transcript_scroll_keys` (`window.star:1110-1113`).
7. Command-1 and the board's home: AGENTS.md:111 says pressing Command-1 "also takes the board back home"; the code
   calls `Board::home` only when the sprint tab is already selected (`src/view.cpp:1977-1984`); from another tab it
   prepares the page as it was.
8. Transcript copy ignores `ui_keys.copy`: the transcript's AI selection copies on C with Command or Control (macOS) or
   the mac-mode modifier (PC) (`src/edit_keys.h:89-94`, `src/frame_host.cpp:2790-2792`), whatever `ui_keys.copy`
   says (`config.json:656`).
9. `promptKey` literals: the policy is told `"Enter"`, `"Command+Enter"` or `"Command+Shift+Enter"`
   (`src/view.cpp:6891-6896`, `:1370`) whatever `ui_keys.submit`, `queue` or `force_send` bind, and `window.star`
   tests those literals (`:1186-1262`).
10. Linux portal hotkey: `src/hotkey_portal.cpp:27` binds `"ALT+grave"` whatever `overlay_hotkey` says
    (`config.json:108-111`).
11. Touch rows on macOS: docs/policy.md:323 says "The account menu shows the same rows on macOS, under the mouse";
    `routeAccountMenu` returns at once off a touch screen (`src/view.cpp:9918-9921`), and the desktop double-click on
    an AI tab opens no account menu.
12. Live lock on iOS: AGENTS.md:96-97 says nexus creates no live client lock (stated for the desktop client); the iOS
    window locks at its first frame and after `lock_idle_minutes` (`src/main_ios.cpp:832-842`).
13. Lock idle default outside config: `lock_idle_minutes` is `10` in `window.star:882` and again as
    `kLockIdleMinutesDefault` (`src/window_app.h:118`); config.json has no key.
14. Agreeing duplicates (two sources, same value): `close_session` (`config.json:21-24`, `window.star:225-228`),
    `model_effort_keys` (`config.json:20`, `window.star:209`), the selection, copy and find maps (`config.json:25-28`,
    `window.star:710-715`), `overlay_hotkey` (`config.json:108-111`, `window.star:511`, `:880`, `src/style.h:115`),
    `hide_when_apps_open` (`config.json:81`, `window.star:1015`), `account_picker_keys` (`window.star:532`, `:989`,
    `accounts.star:64`).
