# 07b Menus, pickers and bars

The menus that drop from a tab, the pickers, and the bars along an edge. Shared card rules are 7.1 to 7.4.

## 7.15 The drop menus' shared look

Both menus (the session menu and the touch account menu) hang under the selected AI's tab. Build this (R020, R138):
the menu and its tab are drawn as one bubble: the menu's fill joins the tab's highlight with no gap, and every inner and
outer corner where the two meet is rounded at `account_menu.radius`, as are the menu's outer corners and the first
row's top and last row's bottom (R137).

```
  ( Rowan )  Stella   Dashboard          tab highlight, joined to the menu below
  |        \_______________
  |  o  fix the strip    ✓  |           row: account_menu.row_height
  |( o  sound cues        ) |           lit row: hover_fill at hover_opacity, rounded
  |  o  new session         |
   \_______________________/            outer corners account_menu.radius
```

- **Position.** The menu's top is the highlight's bottom; its left edge is the highlight's left.
- **Width.** The widest row's text (light and mark included) plus `account_menu.padding_x` each side; at least the
  highlight's width; at most `account_menu.max_width_em` tab-label ems (never under the highlight); never past the
  window's right edge.
- **Height.** Rows × max(`account_menu.row_height`, 44 (fixed)). It grows with its rows, never capped or scrolled: past
  the window's bottom the lower rows are cut off and cannot be reached.
- **Rows.** The tab label's unselected face, `account_menu.ink`, one line, cut with "…". The text starts under the tab
  label's text; the right padding is `account_menu.padding_x`. The mark `account_menu.mark` in `account_menu.mark_ink`
  stands at the row's right, after the text. The lit row is filled `account_menu.hover_fill` at
  `account_menu.hover_opacity`, corners `message_card.selected_radius`.
- No dim, no outline: a menu is not a modal.

| key | value |
|---|---|
| `account_menu.fill` / `ink` | "#2a2a2a" / "#ffffff" |
| `account_menu.radius` | 10 (0 to 64) |
| `account_menu.padding_x` / `row_height` / `max_width_em` | 14 / 44 / 22 |
| `account_menu.hover_fill` / `hover_opacity` | "#86c5ff" / 0.5 |
| `account_menu.mark` / `mark_ink` | "✓" / "#86c5ff" |
| `account_menu.tab_move_threshold` | 12 |
| `account_menu.dialog_text_em` | 16 (the accounts dialog, 7.12) |

## 7.16 Session menu

The selected AI's live sessions under its tab, newest at the top in order of creation, so the person sees which session
the tab shows and switches (R129, R139). The tab shows the AI's name alone (R142; 03).

**Opens.** `window_keys` Command-Up (`previous_session`) or Command-Down (`next_session`) on an AI tab open the menu
with the shown session lit, one session or many, in the frame of the press (R130); each press after moves the light.
On a desktop, one click (not the second press of a double-click) on the already-selected AI tab opens it when the AI
has two live sessions or more, nothing lit. A touch screen with a hardware keyboard opens it by the keys (R017); there
any finger press closes it. It does not open over a dialog, a secret ask, a picker or the help sheet.

**Rows.** A round light, half a tab-label em across, in a column one em wide (fixed); its colour is 06's (steady: blue
at work, grey stopped, red down; R035). Then the session's name, else the first line of the newest prompt in it, at
most 48 characters (fixed), cut with "…", or "new session" (02). The mark on the shown session.

**Keys inside** (`ui_keys.previous`, `next`, `confirm`, `dismiss`):

| key | action |
|---|---|
| Up / Down, Command-Up / Command-Down | move the light; it stops at the ends (R131); a held key steps on repeat (R133) |
| Enter | show the lit session and close |
| Escape | close, nothing changes; after following, back to the tab it opened on |
| Command-N, Command-W, help, tab keys (`session_menu_passes`) | close the menu and act on its tab; Command-W asks about the lit session (7.10) (R136) |
| plain Left / Right, typing, paste, every other key | nothing (R134) |

While Command stays held after the menu was open, a tab key selects its tab as always and the menu opens under the
next AI tab selected (R135); releasing Command (the key left of the space bar: Alt on a PC, R162) ends the following.

**Pointer.** Moving over a row lights it; press and lift on a row picks it; a press off the rows closes. From the opening
click, a press that slides mostly sideways past `account_menu.tab_move_threshold` closes the menu and drags the tab;
mostly down, the press is the menu's until the lift. A second click on the tab closes it. **Closes** also when its tab
leaves the front, a secret ask appears or the help opens.

**Sounds.** Open: `sounds.session_menu_open`, the step tink, never the overlay's open cue (R184). A move:
`sounds.step`, only when the light moves (R185). Every pick, the shown session and a one-row menu included:
`sounds.confirm` (R186). Escape: nothing (`sounds.menu_close`, empty in vanilla; R187). A passing key plays its own cue.

| key | value |
|---|---|
| `window_keys` | "Command+ArrowUp": "previous_session", "Command+ArrowDown": "next_session" |
| `session_menu_passes` | ["new_session", "archive_session", "help", "select_tab"] |
| `ui_flags.session_menu_wrap_sessions` | false |
| `ui_flags.session_menu_repeats` | true |
| `ui_flags.session_menu_follows_tab_step` | true |

## 7.17 Load (Command-L)

Command-L brings an archived session back (R152). Build this: on an AI tab it opens a list of that AI's archived
sessions, newest first and lit, centred on the whole window, rows as 7.16's without the light; with none, nothing
opens. Like a menu, it takes its keys and is not a modal. **Keys inside** (`ui_keys.previous`, `next`, `confirm`,
`dismiss`): Up / Down move the light, stopping at the ends; Enter loads the lit session into the tab, live and shown;
Escape closes, nothing changed; typing filters (proposed key: 10.10). **Closes.** Enter, Escape, the tab leaving the
front, a modal. **Sounds.** Open `sounds.session_menu_open`; a move `sounds.step` (R185); Enter `sounds.confirm`;
Escape `sounds.menu_close` (empty in vanilla).

## 7.18 Account menu (touch screens)

On iOS and Android, the second press of a double tap on the active AI's tab (on a phone, the AI's name at the top of
its page) opens a menu of the AI's signed-in accounts (current marked), `ui_text.sign_in_another`, then, each while its
key is bound, in fixed order: `ui_text.hide_mode_item` (marked while on), `ui_text.model_item` with `{model}` (or
`model_item_unknown`), `ui_text.effort_item` with `{effort}` (or `effort_item_unknown`). Look: 7.15 without lights. It
shows while the finger stays down; no accounts or no roster opens nothing.

```
  ( Rowan )_____________
  | ✓ glenn@example.com |
  |   Log in to ...     |
  |   Model: fable      |
   \___________________/
```

**Keys inside.** None: it is a finger gesture; every row has a key path elsewhere (`/account`, the account picker,
`hide_mode_keys`, `model_effort_keys`). Slide onto a row and lift to choose: another account switches; the current one
does nothing; the sign-in row opens the `/account` card (7.11); a key's row runs its binding next frame as one press.
**Closes.** A lift anywhere; a slide mostly sideways past `tab_move_threshold` (it becomes the tab's drag); a system
cancel. **Sounds.** `sounds.open` on open; `sounds.step` on a new row; `sounds.confirm` on a switch.

With `centered_account_menu` false (not vanilla), the selected AI tab instead carries a small control with the current
account and a chevron, and a popover of accounts drops from it (11.5).

## 7.19 Model and effort pickers

A picker of the AI's models, or of the current model's efforts, drawn as the account picker card (7.11) (R140). It opens
on an AI tab with the prompt open and no account picker, by a `model_effort_keys` chord (the draft stays and comes back
after) or Enter on a draft of `/model` or `/effort` alone (the draft goes); on touch screens, by the account menu's rows.

```
  .  +=====================+  .
  .  ||       Model       ||  .    heading (02)
  .  ||  (   fable     )  ||  .    lit at open: the current value
  .  ||   opus → opus-4   ||  .    an alias: "value → target"
  .  +=====================+  .
```

Rows: the heading, then the catalog's models in catalog order (not "default"), or the current model's efforts; none,
one line. Lit at opening: the current model or effort (else the catalog's default effort), else the first.

**Keys inside** (every other binding but `select_tab` is off): ArrowUp / ArrowDown, and the picker's own chord again,
light the previous / next choice, wrapping (R159); the other picker's chord switches picker; Enter chooses: the draft
becomes "/model value" or "/effort value" and is entered as Enter enters it, then the earlier draft returns; Escape
closes with the draft as it was. With no catalog yet, Enter and the arrows do nothing. A click or tap on a row chooses; a
press outside is swallowed. **Closes.** A choice, Escape, the tab leaving the front, a secret ask. **Sounds.**
`sounds.dialog` on open; `sounds.step` on a move; `sounds.confirm` on a choice; `sounds.cancel` on Escape.

| key | value |
|---|---|
| `model_effort_keys` | {"Command+M": "model", "Command+E": "effort"} |

## 7.20 Phone list and back bar

The phone form (chosen by the device idiom, never the OS; R013) hides the strip and shows a full-screen list of tabs at
launch and after the back chevron, and a back bar at the top of each tab.

```
 |  Dashboard                |   ghost large buttons, Title role
 |  Rowan                    |
 |  New terminal             |   menu_rows (02)
 |  Hide mode ✓              |
 |       [ ● Talk ]          |   talk area (7.24)
 back bar:  | <      Rowan       |
```

**List.** A column clipped to the screen, left aligned, rows 0.25 line pitch apart, padded 0.5 line pitch top and
bottom and 1 at the sides (fixed), centred while it fits and scrolled by the finger when not. Rows: the tabs ordered by
`phone.menu_kinds` (each kind in strip order, unlisted kinds last), each 1.9 line pitches tall (fixed); then "New
terminal" while terminals can open, then "Hide mode" (marked `account_menu.mark` in `mark_ink` while on). No tabs: one
line saying the server sends them once reached. Line pitch here is the C++ `style::kLinePitch` (fixed).

**Back bar.** A back chevron (icon only) at the left, inset 0.5 line pitch; the tab's title centred on the window in the
Heading role, clear of the chevron by 0.5 + 2.2 line pitches on both sides (fixed), cut with "…". The title anchors the
touch account menu.

**Keys inside.** Tab and Shift-Tab move through the rows and the chevron; Enter or Space activates (11.3). A tap: a tab
row selects it and leaves the list; "New terminal" opens one and leaves; "Hide mode" toggles and stays; a tap that
became a drag picks nothing; the chevron returns to the list. **Closes.** A tab chosen. **Sounds.** `sounds.tab` when a
tab is chosen.

| key | value |
|---|---|
| `phone.menu_kinds` | ["dashboard", "ai", "terminal"] |
| `phone.voice` | True |

## 7.21 Find bar

A row over an AI tab's transcript for finding text: a field, a count and two step buttons. Not a modal. A `find_keys`
open chord on an AI tab with the prompt open shows it, focused, its text selected; another tab coming in front closes
it.

```
 | ( query............ )  3 of 12   ( Previous ) ( Next ) |
```

A row placed just above the transcript, items centred, gap 8 × k, padding 6 × k top and bottom (fixed) and
`ui_style.column_inset` × k at the sides. The field is 40% of the row (fixed) and does not flex. The count, BodySmall,
status tone: empty with no query; `ui_text.find_none` with no match; else `ui_text.find_count` (or
`find_count_loading` while history loads) with `{current}` and `{total}`, the total ending "+" past 100000 (fixed).
Then small ghost buttons `ui_text.find_previous` and `ui_text.find_next`. Matches are lit in `ui_colors.find_match`,
the current one in `ui_colors.find_current` (04). A long transcript is counted over several frames.

**Keys inside** (`find_bar_keys`, bound last so they win): Enter next, Shift-Enter previous, both wrapping (fixed);
Command-G / Command-Shift-G next / previous; Command-F focuses the field again with its text selected; typing searches
again; Escape closes and gives the focus back to the prompt. The buttons step. **Closes.** Escape, another tab.
**Sounds.** None.

| key | value |
|---|---|
| `find_keys` | {"Command+F": "open", "Command+G": "next", "Command+Shift+G": "previous"} |
| `find_bar_keys` | {"Enter": "next", "Shift+Enter": "previous", "Escape": "close"} |

## 7.22 Terminal key row (iOS)

Under a remote terminal's screen on iOS, the keys a phone keyboard lacks.

```
 | (esc) (tab) (ctrl) (←) (↓) (↑) (→)                  (close) |
```

A wrapping row, gap 4, padding 6 (fixed), of large buttons in that order (fixed), a spacer, then close. Caps are
disabled while the terminal is not running. esc, tab and the arrows send their key; ctrl latches Control for the next
key (from the row or the keyboard), shown selected while latched; close ends the shell and closes the tab, as
Command-W. **Keys inside.** Each cap is a key a hardware keyboard has. **Closes.** With the tab. **Sounds.** None.

## 7.23 Attachment tray

Files and images waiting above the prompt to go with the next message (pasting them is 05's).

```
 [img] [img] [doc] [⋯]  +2 more
 Could not attach: too large
 ( prompt ...                    )
```

`prompt_style.width` percent wide from the prompt's left edge, wrapping; gaps `ui_style.footer_padding`. At most
`ui_style.attachment_stamp_stack` stamps, the newest, each `ui_style.attachment_stamp_size` square. An image is its own
rounded bubble, cover fit, corners `transcript_style.radius` capped at a quarter of its side (fixed), no frame (R021).
Another file shows a document glyph; loading, a faint dotted glyph; failed, a warning glyph in danger; a glyph is half
the stamp in a `prompt_style.fill` frame with a `prompt_style.border` hairline at `ui_style.output_border_width`.
Beyond the stack, `ui_text.attachment_more` with `{count}` (Meta); per failure, `ui_text.attachment_failed` with
`{reason}`. No names or sizes.

**Keys inside.** `ui_keys.remove_attachment` with the caret at the prompt's start removes the newest; Command-Delete
removes all with the draft (R061). A click on a stamp does nothing (R072). **Closes.** When nothing waits. **Sounds.**
None.

| key | value |
|---|---|
| `ui_style.attachment_stamp_size` / `attachment_stamp_stack` | 72 / 4 |

## 7.24 Voice and microphones (iOS)

While `phone.voice`, the talk area at the bottom of the phone list (centred, padded 0.25, 1, 1.25, 1 line pitches,
fixed) and a microphone at the right end of the prompt (hidden while the list shows or a picker has the input).

```
   what was heard / the reply's last words
   ( Open Rowan > )
          ( ● Talk )
```

Listening: what is heard (Body). After a turn: who it went to (BodySmall), the reply's last 280 bytes (fixed) after "…"
(Body), and a small "Open {AI}" button with a right chevron that opens that AI's tab. Otherwise the last line. The mic
is primary and large, icon Stop while listening else Audio, selected while listening, labelled by state ("Allow…",
"Done", "Talk over", "Talk": 02). The prompt mic is ghost, medium, selected while listening or asking permission.

**Keys inside.** Build this (R019): keys press the voice turn and reach either mic (proposed key: 10.10). A tap on
either mic presses the voice turn: idle, it asks permission the first time, then listens; listening, it stops and
finishes. **Closes.** Not a popup. **Sounds.** None.
