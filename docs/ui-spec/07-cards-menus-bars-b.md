# 07b Menus, pickers and bars

This part describes every menu (a list dropped from a control), picker (a centred list chosen from) and bar (a row of
controls along an edge) of vanilla nexus. Cards and modal dialogs, and the rules every modal shares (placement, dim,
modal outline, Escape order, the `message_card.*` values), are in `07-cards-menus-bars-a.md`, cited here as "07a".

Line numbers: v1.0.19 (tag 8ed00239). Where origin/main has merged a change that is not in v1.0.19, a "Merged, not yet
live" note follows the item. Paths are as in 07a.

Owned elsewhere and named by key only: words (02), text roles and the tab strip and its highlight (03), the transcript
(04), the prompt (05), the session lights' colours and the state cursor (06), motion (08), sound values (09), global
keys and `ui_keys.*` values (10).

## Terms

- **Drop menu**: a rounded list that hangs under the selected AI's tab: the session menu (desktop) or the account menu
  (touch).
- **Session**: one conversation of an AI. An AI's tab shows one session at a time; an AI may have several live ones.
- **Shown session**: the session the AI's tab shows now.
- **Lit row**: the row the keys or the pointer point at, filled with the hover colour.
- **Mark**: `account_menu.mark` after a row's text: the current account or the shown session.
- **Light**: the small round dot at a session row's left saying what that session's AI is doing.
- **Picker**: the model or effort list, drawn as the account selector card (07a 2.8).
- **Tab move threshold**: how far a press must travel sideways before it becomes a drag of the tab.
- **Phone form**: the layout chosen when the device's idiom is "phone": no strip, a full-screen list of tabs.

## 1. The drop menus' shared look

Both drop menus are laid out by `layoutAccountMenu` (account_menu.h:152-170) under the highlight of the selected AI's
tab and drawn by `placeFixed` (view.cpp:7180) and `placeRow` (view.cpp:7200).

```
  [ Rowan ]  [ Stella ]  [ Dashboard ]        <- strip; the selected tab's highlight (03)
  |<- left edges align
  ~ account_menu.gap (4) ~
  +--------------------------------+          <- fill account_menu.fill, corners account_menu.radius
  | o  fix the strip            ✓  |          <- row account_menu.row_height (44, never under 44)
  |[o  sound cues              ]   |          <- lit row: account_menu.hover_fill at hover_opacity
  | o  new session                 |
  +--------------------------------+
     ^ text starts where the tab label's text starts
```

- **Position**: top = the highlight's bottom + `account_menu.gap`; left = the highlight's left.
- **Width**: the widest row's text (light and mark included) plus `account_menu.padding_x` each side; at least the
  highlight's width; at most `account_menu.max_width_em` tab-label ems (but never under the highlight); never past the
  window's right edge less the gap.
- **Height**: rows × max(`account_menu.row_height`, `kMinRowHeight`). It grows with the rows and is never capped or
  scrolled (Edge cases).
- **Row text**: the tab label's unselected face (`kTabRole`, view.cpp:171), `account_menu.ink`, never wrapped, cut with
  "…" (`ellipsize`, account_menu.h:172). The left padding is the tab label's own inset from its highlight, so the row
  text lines up under the tab's text (view.cpp:7250-7252); the right padding is `account_menu.padding_x`.
- **Mark**: `account_menu.mark` in `account_menu.mark_ink`, after the text, at the row's right.
- **Lit row**: filled `account_menu.hover_fill` at `account_menu.hover_opacity`, no corners of its own.
- **No dim, no modal outline.**

| key | value | source | configurable |
|---|---|---|---|
| `account_menu.fill` | "#2a2a2a" | config.json | configurable: `account_menu.fill` |
| `account_menu.ink` | "#ffffff" | config.json | configurable |
| `account_menu.radius` | 10 | config.json | configurable (0 to 64) |
| `account_menu.gap` | 4 | config.json | configurable |
| `account_menu.padding_x` | 14 | config.json | configurable |
| `account_menu.row_height` | 44 | config.json | configurable (never under `kMinRowHeight`) |
| `account_menu.max_width_em` | 22 | config.json | configurable |
| `account_menu.hover_fill` | "#86c5ff" | config.json | configurable |
| `account_menu.hover_opacity` | 0.5 | config.json | configurable |
| `account_menu.mark` | "✓" | config.json | configurable |
| `account_menu.mark_ink` | "#86c5ff" | config.json | configurable |
| `account_menu.tab_move_threshold` | 12 | config.json | configurable |
| `account_menu.dialog_text_em` | 16 | config.json | configurable (used by the accounts dialog, 07a 2.7) |
| `const:src/account_menu.h:131:kMinRowHeight` | 44 | src/account_menu.h:131 | not yet configurable (C++ at account_menu.h:131) |

The C++ struct `AccountMenuStyle` (account_menu.h:116-128) holds the same values as config.json.

## 2. Menus

### 2.1 Session menu (desktop)

**What it is.** The list of the selected AI's live sessions, hanging under its tab, newest first, so the person can see
which session the tab shows and switch to another (`sessionDropMenu`, view.cpp:7230; gesture `SessionMenuGesture`,
session_menu.h; input `routeSessionMenu`, view.cpp:9299). Owner (AGENTS.md:335, 2026-12-04): "I don't want a sidebar for
session selection. More like a menu, underneath the tab for that AI see?"

**When it opens.** Only by the pointer on a desktop: one click (button 0, not the second press of a double-click) on the
already-selected AI's tab, when that AI has two live sessions or more (view.cpp:9351-9389). A press on another tab only
selects it. It does not open while an account dialog, a secret ask, the account picker, a picker or the help sheet is up.
No key opens it in v1.0.19, and touch screens never show it (view.cpp:9301).

**Rows** (`sessionRows`, sync/tab_sessions.h:46): the AI's live sessions in order of creation, newest at the top. Each
row:
- a round light, half a tab-label em across (rounded), in a column one em wide (view.cpp:7244-7245), corners half its
  size (a circle). Its colour: `tab_style.ink` while the session is stopped, else the state cursor's colour at full
  strength (view.cpp:7288-7289; colours: 06);
- the session's label (`sessionLabel`, tab_sessions.h:48-52): its name, else the first line of the newest prompt the
  person wrote in it, at most `kSessionLabelChars` characters, cut with "…"; `"new session"` for one with none (02);
- the mark, on the shown session only.

The tab itself, in v1.0.19, shows the shown session's label after the AI's name when the AI has two live sessions or
more, " · " between, cut at `kSessionTitleEm` tab-label ems (view.cpp:175-176, :2059-2065; the strip is 03's).

**States.**
- Opened by a click: nothing lit; the shown session carries the mark.
- Pointer over a row: that row lit. Off the rows: none lit.
- Keys: the lit row moves (below).
- Pressed on a row: lit while held.

**Keys while open** (view.cpp:9317-9349). Hard-coded plain keys, press only, no repeat:

| key | action |
|---|---|
| ArrowUp | light the row above; from none, the top row; stops at the top |
| ArrowDown | light the row below; from none, the top row; stops at the bottom |
| Enter | show the lit session (if it is not the shown one) and close; with none lit, close |
| Escape | close; nothing changes |
| a modifier alone | passes |
| any other key | closes the menu with nothing picked, then does what it does (Command-N, Command-W, typing) |

**Pointer.**
- Moving over the menu lights the row under the pointer.
- Press and lift on a row picks it.
- A press off the rows closes the menu (that press is the menu's alone).
- From the opening click: if the press slides mostly sideways past `account_menu.tab_move_threshold` first, the menu
  closes and the press becomes the tab's drag; mostly down past it, the press is the menu's until the lift, and lifting
  on a row picks it. A click that never went onto the menu leaves it open.
- A second click on the tab closes it (a press off the rows).

**Closes also** when its tab leaves the front, a secret ask appears, or the help sheet opens (view.cpp:7236-7240).

**Sounds.** `sounds.open` on open (view.cpp:9386; the overlay's own open cue). `sounds.step` on every ArrowUp or
ArrowDown, also at an end where nothing moves (view.cpp:9345), and when the pointer reaches a new row (view.cpp:9408).
`sounds.confirm` on picking another session (view.cpp:9313); none on picking the shown one. `sounds.cancel` on Escape
(view.cpp:9347). Nothing when another key closes it.

**Edge cases.**
- One live session: the click opens nothing.
- Many sessions: the menu grows down 44 points a row with no cap and no scroll; past the window's bottom the rows are
  cut off and the lower ones cannot be reached by pointer or key.
- Long labels: cut with "…" at the menu's width (at most `max_width_em` tab-label ems).
- Narrow window: the menu is cut at the window's right edge less the gap; its left stays on the tab.
- Phone and tablet: none (touch screens use the account menu, 2.2).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:7244:session light` | round(0.5 × tab label em), in a column of light + round(0.5 × em) | src/view.cpp:7244-7245 | not yet configurable (C++ at view.cpp:7244) |
| `const:src/sync/tab_sessions.h:51:kSessionLabelChars` | 48 | src/sync/tab_sessions.h:51 | not yet configurable (C++ at tab_sessions.h:51) |
| `const:src/view.cpp:175:kSessionTitleEm` | 12 | src/view.cpp:175 | not yet configurable (C++ at view.cpp:175) |
| `const:src/view.cpp:176:kSessionTitleSeparator` | " · " | src/view.cpp:176 | not yet configurable (C++ at view.cpp:176) |

Merged, not yet live (#941, #942, #944, #985, #996; all need C++, so none is live by hot reload):
- **Keyboard opening** (#941, #996): the `window_keys` chords `previous_session` (Command+ArrowUp) and `next_session`
  (Command+ArrowDown) open the menu keyed, the shown session lit, one session or many, in the frame of the press; each
  press after moves the light. Owner (2026-12-04): "OK cmd-up/down should show the menu under the AI, and select it
  there, so i know which session i'm using", "i then press enter to select", "or esc to abort". The transcript's
  top and bottom move to Command+Option+ArrowUp/Down. On touch screens with a hardware keyboard the menu opens by these
  keys too; any press closes it.
- **Modal for keys**: the menu's keys become `ui_keys.previous`, `next`, `confirm`, `dismiss`; every other key, text,
  paste and composition is taken and does nothing, except the bindings in `session_menu_passes` (default
  `new_session`, `archive_session`, `help`, `select_tab`), which close the menu and run; Command-W asks about the lit
  session.
- **Following tab keys** (`ui_flags.session_menu_follows_tab_step`, true): a Command tab key with the menu open selects
  its tab as always and the menu opens on the next AI tab, while Command stays held; Escape returns to the tab it opened
  on.
- **Wrap and repeat**: `ui_flags.session_menu_wrap_sessions` false (Glenn, 2026-12-04: "maybe it should not wrap.
  yes."); `ui_flags.session_menu_repeats` true (a held arrow steps on the key's repeat).
- **Sounds**: open plays `sounds.session_menu_open`; steps play `sounds.step` only when the light moves (Glenn,
  2026-12-04: "if i go up/down in the menu, but no selection is change, do not play the tink sound"); every pick plays
  `sounds.confirm`, the shown session and a one-row menu included; Escape plays `sounds.menu_close`, which has no slot in
  config.json and is silent (Glenn, 2026-12-04: "Please no sound when I esc out of the session menu").
- **Rounded end rows**: the first row's top corners and the last row's bottom corners take `account_menu.radius`
  (Glenn, 2026-12-04: "Can you please make the AI tab session menu rounded").
- **Tab text**: the tab shows the AI's name alone (#985; Glenn, 2026-12-04: "Always, only the AI name").
- **Names** (#942): every session has a name, kept on the server; `/name <words>` sets it.
- **Archive** (#944): Command-W on an AI's tab with two live sessions or more asks with the `archive_session` modal (07a
  2.11).

Newest ruling, not live and not merged (Glenn, 2026-12-05): the session menu is drawn as one bubble with its tab, "all
inner and outer edges rounded as the two join". In v1.0.19 and on main the menu is a separate box
`account_menu.gap` below the tab's highlight.

In progress: Command-L "Load" (load an archived session), PR #986, unmerged.

### 2.2 Account menu (touch screens)

**What it is.** The menu under the active AI's tab on a touch screen: the AI's signed-in accounts, a sign-in row, and the
touch forms of Command-H, Command-M and Command-E (`accountDropMenu`, view.cpp:7326; gesture `AccountMenuGesture`,
account_menu.h; input `routeAccountMenu`, view.cpp:9433). On a phone, the AI's name at the top of its page is the anchor
(view.cpp:1153).

**When.** iOS and Android (`View::touchScreen`): the second press of a double tap on the active AI's tab, with rows to
show and no dialog, secret, account picker or picker up. It shows while that finger is down.

**Rows** (`accountMenuRows`, account_menu.h:59; `addKeyRows`, view.cpp:9280): the signed-in accounts in server order,
the current one marked; `ui_text.sign_in_another`; then, each only while its key is bound (`touchShortcut`,
touch_keys.h:33), in `kTouchMenuKeys` order: `ui_text.hide_mode_item` (marked while hide mode is on);
`ui_text.model_item` with `{model}` (or `model_item_unknown`); `ui_text.effort_item` with `{effort}` (or
`effort_item_unknown`).

**Look.** Section 1, without lights.

**Gesture.** Slide onto a row and lift to choose. Lift elsewhere: closes, no change. Mostly sideways past
`account_menu.tab_move_threshold` first: closes and becomes the tab's drag. A system cancel closes.

**Choosing.** Another account: switch. The current one: nothing. Sign-in row: the /select card (07a 2.8). A key's row:
its binding runs in the next frame as one press.

**Keys.** None: it is a finger gesture. Every row's action has a key path elsewhere: `/select` and the account picker
for accounts, `hide_mode_keys`, `model_effort_keys`.

**Sounds.** `sounds.open` on open (view.cpp:9473); `sounds.step` on reaching a new row; `sounds.confirm` on switching
account (view.cpp:9508).

**Edge cases.** No signed-in accounts or no roster: the double tap opens nothing. Long emails: cut with "…".

| key | value | source | configurable |
|---|---|---|---|
| `const:src/touch_keys.h:25:kTouchMenuKeys` | "hide_mode", "picker:model", "picker:effort" | src/touch_keys.h:25-29 | not yet configurable (C++ at touch_keys.h:25) |

Merged, not yet live: #996 plays `sounds.menu_open` (no slot in config.json: silent) in place of `sounds.open`, and rounds
the end rows as in 2.1.

### 2.3 Account dropdown (not drawn in vanilla)

With `centered_account_menu` false, an AI's selected tab carries a small ghost button with the current account and a
chevron under its name, and a Prax popover of the accounts drops from it (`accountDropdown`, view.cpp:1874;
`accountRows`, view.cpp:1903). The shipped `centered_account_menu` is true, so vanilla never draws it. Configurable:
`centered_account_menu`.

### 2.4 Model and effort pickers

**What they are.** A centred list of the AI's models, or of the current model's efforts, drawn as the account selector
card (07a 2.8; `window.star:966-990`; `selectorAction`, view.cpp:1341). Owner (AGENTS.md:119): "Command-M opens the
selected AI's model picker and Command-E its effort picker, on its open prompt".

**When.** On an AI's tab with the prompt open and no account picker: a `model_effort_keys` chord (the draft stays, and
comes back after), or Enter on a draft of `/model` or `/effort` alone (the draft goes). On touch screens, the account
menu's model and effort rows. Closes if its tab leaves the front or a secret ask appears.

```
          .  .  .  .  .  .  .  .  .  .
       .  +========================+  .
       .  ||        Model         ||  .     <- heading (window.star literal: 02)
       .  ||  (    fable       )  ||  .     <- lit: the current model
       .  ||     opus → opus-4    ||  .     <- a model that resolves to another: "value → target"
       .  ||     sonnet           ||  .
       .  +========================+  .
          .  .  .  .  .  .  .  .  .  .
```

**Rows.** A heading, then the catalog's models in catalog order (not "default"), or the current model's efforts. None:
one line (window.star:976). Lit at opening: the current model or effort (else the catalog's default effort), else the
first.

**Keys while open** (all other bindings but `select_tab` removed, window.star:983-990):

| key | action |
|---|---|
| ArrowUp / ArrowDown | light the previous / next choice, wrapping |
| the picker's own chord (Command+M or Command+E) | light the next choice, wrapping |
| the other picker's chord | switch to the other picker |
| Enter | choose the lit value |
| Escape (`picker:close`) | close; nothing chosen; the draft as it was |

**Choosing.** `sounds.confirm`; the draft becomes "/model value" or "/effort value" and is entered as Enter enters it
(the server decides); the earlier draft returns (view.cpp:1366-1376).

**Pointer.** A click or tap on a row chooses. A press outside is swallowed (07a 2.8).

**States.** As the account selector (07a 2.8).

**Sounds.** `sounds.dialog` on open; `sounds.step` on a move; `sounds.confirm` on a choice; `sounds.cancel` on Escape.

**Edge cases.** No catalog yet: one line, no rows; Enter and the arrows do nothing. Many models: the card's height is
capped (07a 2.8). On a phone with no keyboard there is no way out but a choice. Merged, not yet live: #975 closes it on a
finger's tap outside.

| key | value | source | configurable |
|---|---|---|---|
| `model_effort_keys` | {"Command+M": "model", "Command+E": "effort"} | config.json | configurable: `model_effort_keys` |

### 2.5 Phone list and back bar

**What it is.** The phone form's full-screen list of tabs (`phoneMenu`, view.cpp:990), and the bar at the top of a tab
that leads back to it (`phoneBack`, view.cpp:1122; policy `_phone`, window.star:757). Chosen by the device idiom "phone",
on iPhone and Android phones alike (AGENTS.md "Phones and tablets": "The form factor decides, never the operating
system").

**When.** On a phone the strip is hidden; the list shows at launch and after the back chevron.

```
 +--------------------------------+
 |  Dashboard                     |  <- ghost Lg buttons, Title role, left aligned
 |  Rowan                         |     each 1.9 line pitches tall, 0.25 apart
 |  Stella                        |
 |  New terminal                  |  <- menu_rows (window.star literals: 02)
 |  Hide mode ✓                   |
 |                                |
 |   (what was heard / reply)     |  <- talk area (2.9 of bars)
 |          [ ● Talk ]            |
 +--------------------------------+

 back bar on a tab:
 +--------------------------------+
 | <          Rowan               |  <- chevron left; title centred on the window
 +--------------------------------+
```

**List** (view.cpp:1012-1072). A column clipped to the screen, left-aligned, rows 0.25 line pitch apart, padded 0.5
line pitch top and bottom and 1 at the sides, centred while it fits and scrolled by the finger when it does not
(`FingerScroll`, frame_host.cpp:2422). Rows: the tabs, ordered by `phone.menu_kinds` (each kind in strip order, unlisted
kinds last), each a large ghost button 1.9 line pitches tall with the title in the Title role; then `menu_rows`: "New
terminal" while the window can open terminals, then "Hide mode". No tabs: one line saying the server sends them once
reached (view.cpp:1023-1025). Line pitch here is the C++ `style::kLinePitch` (style.h:25), not `ui_style.line_pitch`.

**Taps.** A tab row selects it and leaves the list. "New terminal" opens one and leaves. "Hide mode" toggles and stays,
showing `account_menu.mark` in `account_menu.mark_ink` while on. A tap that became a drag picks nothing.

**Back bar.** A back chevron (icon only, ghost Lg) at the left, inset 0.5 line pitch; the tab's title centred on the
window in the Heading role, kept clear of the chevron by 0.5 + 2.2 line pitches on both sides, cut with "…" to fit
(`fitPhoneTitle`, view.cpp:1170). The chevron returns to the list. The title anchors the touch account menu.

**Keys.** None bound by nexus in the list or the back bar (Disagreements).

**Sounds.** A tab chosen plays `sounds.tab`, as any tab change (view.cpp:7548).

| key | value | source | configurable |
|---|---|---|---|
| `phone.menu_kinds` | ["dashboard", "ai", "terminal"] | window.star:752 | configurable: `phone.menu_kinds` |
| `phone.voice` | True | window.star:764 | configurable: `phone.voice` |
| `const:src/view.cpp:1016:list row gap` | 0.25 × kLinePitch | src/view.cpp:1016 | not yet configurable |
| `const:src/view.cpp:1017:list padding` | 0.5, 1, 0.5, 1 × kLinePitch (top, right, bottom, left) | src/view.cpp:1017 | not yet configurable |
| `const:src/view.cpp:1041:row height` | 1.9 × kLinePitch | src/view.cpp:1041, :1058 | not yet configurable |
| `const:src/view.cpp:1124:back room` | 0.5 + 2.2 × kLinePitch each side | src/view.cpp:1123-1124 | not yet configurable |

## 3. Bars

### 3.1 Find bar

**What it is.** A row over an AI tab's transcript for finding text in it: a field, a count, and two step buttons
(`findBar`, view.cpp:4020). It is not a modal.

**When.** A `find_keys` open chord on an AI's tab with the prompt open (window.star:1063-1065). It opens focused, its
text selected (view.cpp:4083-4094). It closes when another tab comes in front (view.cpp:7768-7769).

```
 | [ query text............. ]  3 of 12   [ Previous ] [ Next ]                    |
   ^ field, 40% of the row        ^ BodySmall, status tone      ^ ghost small buttons
   row: gap 8, padding 6 top and bottom, ui_style.column_inset at the sides
 transcript ...  matches in ui_colors.find_match, the current one in ui_colors.find_current
```

**Layout.** Placed as a panel just above the transcript (window.star:1069-1071): a row, items centred, gap 8 × k,
padding 6 × k top and bottom and `ui_style.column_inset` × k at the sides. The field (Prax default text field) is 40
percent of the row and does not flex. The count in BodySmall, status tone: empty with no query; `ui_text.find_none`
with no match; else `ui_text.find_count` (or `find_count_loading` while history loads) with `{current}` and `{total}`,
the total ending "+" past `kMaxMatches`. Then ghost small buttons `ui_text.find_previous` and `ui_text.find_next`.
Matches are lit in the transcript in `ui_colors.find_match`, the current one in `ui_colors.find_current` (04 draws them).

**Keys** (`find_bar_keys`, bound last so they win; plain Up and Down leave account switching; window.star:1066-1068):

| key | action |
|---|---|
| Enter | next match, wrapping |
| Shift+Enter | previous match, wrapping |
| Escape | close; the focus returns to the prompt |
| Command+G / Command+Shift+G (`find_keys`) | next / previous while open |
| Command+F | focus the field again, its text selected |
| typing | edits the query and searches again |

**Pointer.** The buttons step. **States.** Field focus and button hover are Prax's (Undetermined). **Sounds.** None.

**Edge cases.** An empty query: no count. A very long transcript: counting runs over frames (`refreshFind`,
view.cpp:4072). Narrow window: the field keeps 40 percent; the count and buttons share the rest.

| key | value | source | configurable |
|---|---|---|---|
| `find_keys` | {"Command+F": "open", "Command+G": "next", "Command+Shift+G": "previous"} | config.json | configurable: `find_keys` |
| `find_bar_keys` | {"Enter": "next", "Shift+Enter": "previous", "Escape": "close"} | config.json | configurable: `find_bar_keys` |
| `ui_colors.find_match` | (value in 03-chrome-roles-glyphs-a.md) | config.json | configurable |
| `ui_colors.find_current` | (value in 03-chrome-roles-glyphs-a.md) | config.json | configurable |
| `const:src/view.cpp:4024:find bar gap` | 8 | src/view.cpp:4024 | not yet configurable (C++ at view.cpp:4024) |
| `const:src/view.cpp:4025:find bar padding` | 6 top and bottom | src/view.cpp:4025 | not yet configurable |
| `const:src/view.cpp:4034:find field width` | 40 percent | src/view.cpp:4034 | not yet configurable |
| `const:src/transcript_find.h:41:kMaxMatches` | 100000 | src/transcript_find.h:41 | not yet configurable |

### 3.2 Terminal key row (iOS)

**What it is.** Keys a phone keyboard lacks, under a remote terminal's screen (src/remote_terminals.cpp:223-247).

**When.** iOS only (`RemoteTerminals`, main_ios.cpp:403), on a terminal tab.

```
 | [esc] [tab] [ctrl] [←] [↓] [↑] [→]                          [close] |
```

**Look.** A wrapping row, gap 4, padding 6 all round, of large Prax buttons, the caps in that order (C++ literal
labels), a spacer, then close at the right end. Caps are disabled while the terminal is not running.

**Taps.** esc, tab and the arrows send that key. ctrl latches Control for the next key (from the row or the keyboard),
shown selected while latched, then drops. close ends the shell and closes the tab, as Command-W.

**Keys.** Each cap is a key a hardware keyboard has; close is Command-W. **Sounds.** None.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/remote_terminals.cpp:224:key row gap` | 4 | src/remote_terminals.cpp:224 | not yet configurable |
| `const:src/remote_terminals.cpp:224:key row padding` | 6 | src/remote_terminals.cpp:224 | not yet configurable |
| `const:src/remote_terminals.cpp:227:key caps` | esc, tab, ctrl, ←, ↓, ↑, →; close at the right end | src/remote_terminals.cpp:227-247 | not yet configurable |

### 3.3 Attachment tray

**What it is.** Files and images waiting above the prompt to go with the next message (`attachmentStrip`,
view.cpp:1653). Pasting them is 05's.

**When.** While the active tab has pending attachments.

```
 [img] [img] [doc] [⋯]  +2 more         <- stamps, newest last; wraps
 Could not attach: too large            <- per failure, BodySmall, danger
 ( prompt ...                         )
```

**Look.** `prompt_style.width` percent wide, starting on the prompt's left edge, wrapping; gaps
`ui_style.footer_padding` across, down and below. At most `ui_style.attachment_stamp_stack` stamps, the newest, each
`ui_style.attachment_stamp_size` square. An image is its own rounded bubble (cover fit, corners
`transcript_style.radius` capped at a quarter of its side, no frame). Another file shows a document glyph; loading, a
dotted glyph (faint); failed, a warning glyph (danger); a glyph is half the stamp in a `prompt_style.fill` frame with a
`prompt_style.border` hairline at `ui_style.output_border_width`, same corners. Beyond the stack,
`ui_text.attachment_more` with `{count}` (Meta). Under the row, per failure, `ui_text.attachment_failed` with
`{reason}`. No names or sizes.

**Keys.** `ui_keys.remove_attachment` with the caret at the prompt's start removes the newest (view.cpp:6635). The
clear-draft binding removes all. **Pointer.** A click on a stamp does nothing (Glenn, 2026-12-03: "please don't do
that."). **Sounds.** None.

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.attachment_stamp_size` | 72 | config.json | configurable |
| `ui_style.attachment_stamp_stack` | 4 | config.json | configurable |

### 3.4 Voice and microphones (iOS)

**What it is.** The phone's microphones (`menuTalk`, view.cpp:1077; `promptMic`, view.cpp:1745; docs/voice.md).

**When.** iOS only (`VoiceWindow`, main_ios.cpp:765), while `phone.voice`. The prompt mic hides while the list shows or
a picker or selector has the input.

**Talk area** (bottom of the phone list, centred, padded 0.25, 1, 1.25, 1 line pitches). While listening: what is heard
(Body). After a turn: the line naming who it went to (BodySmall), the reply's last `kTail` bytes after "…" (Body), and a
small ghost "Open {AI}" button with a right chevron that opens that AI's tab. Otherwise: the last line (BodySmall).
Then the mic: Primary, large, icon Stop while listening else Audio, selected while listening, labelled by state (C++
literals "Allow…", "Done", "Talk over", "Talk": 02).

**Prompt mic.** Ghost, medium, at the right end of the prompt's box; icon Stop while listening else Audio; selected while
listening or asking permission.

**Taps.** Either presses the voice turn: idle, it asks permission the first time, then listens; listening, it stops and
finishes. **Keys.** None (Disagreements). **Sounds.** None from these controls.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:1095:kTail` | 280 bytes | src/view.cpp:1095 | not yet configurable |
| `const:src/view.cpp:1082:talk area padding` | 0.25, 1, 1.25, 1 × kLinePitch | src/view.cpp:1082 | not yet configurable |

## 4. Per platform (menus and bars)

| surface | macOS | Linux | Windows | iOS | Android |
|---|---|---|---|---|---|
| session menu | click | click | click | none | none |
| touch account menu | no | no | no | double tap | double tap |
| phone list and back bar | no | no | no | phone idiom | phone idiom |
| terminal key row | no | no | no | yes | no |
| voice and mics | no | no | no | yes | no |
| find bar, pickers | yes | yes | yes | yes | yes |

## 5. Disagreements

Keyboard first (Glenn, 2026-12-05: "Everything being keyboard navigable FIRST"):

1. Session menu: no key opens it; only a click on the selected AI's tab does (view.cpp:9351-9389). Fixed on main by #996
   (Command-Up/Down).
2. Session menu on touch screens: absent even with a hardware keyboard (view.cpp:9301). Fixed on main by #996.
3. Phone list rows, its "New terminal" and "Hide mode" rows, and the back chevron: no nexus key binding (view.cpp:1045,
   :1067, :1165); Prax focus keys Undetermined.
4. Voice: the talk mic, the prompt mic and "Open {AI}" are tap only (view.cpp:1116, :1107, :1758).

No square edges:

5. Lit first and last rows of both drop menus are square inside the rounded menu: `placeRow` sets no corners
   (view.cpp:7200-7222, used at :7263-7264 and :7352-7353). Fixed on main by #996.
6. The session menu and its tab are two shapes, the menu `account_menu.gap` below the highlight (account_menu.h:156) vs
   Glenn, 2026-12-05: one bubble with its tab, "all inner and outer edges rounded as the two join". Not merged.

Owner's newest rulings against live code:

7. Session menu Escape plays `sounds.cancel` (view.cpp:9347) vs Glenn, 2026-12-04: "Please no sound when I esc out of
   the session menu".
8. Session menu steps play `sounds.step` at the ends where the light does not move (view.cpp:9345) vs Glenn, 2026-12-04:
   "if i go up/down in the menu, but no selection is change, do not play the tink sound".
9. Session menu opens with `sounds.open`, the overlay's cue (view.cpp:9386) vs Glenn, 2026-12-04: "play the up/down tink
   when you first open the session menu".
10. Picking the shown session plays nothing (view.cpp:9312) vs Glenn, 2026-12-04: "If there is only one session, and even
    if it is the saem one as current in an AI, play the select sound."
11. Any other key closes the session menu and goes on (view.cpp:9327-9336) vs the newest rule that the open menu is
    modal for keys except `session_menu_passes` (Glenn, 2026-12-04: "even while I have the menu open for the AI session
    menu, cmd-N should work"; AGENTS.md on main, "Every other key stays the menu's").
12. The tab shows the session's label after the AI name (view.cpp:2059-2065) vs Glenn, 2026-12-04: "Always, only the AI
    name". Fixed on main by #985.
13. Command+ArrowUp/Down scroll the transcript (window.star:1016) vs Glenn, 2026-12-04: "OK cmd-up/down should show the
    menu under the AI". Fixed on main by #996.

Copies of a value:

14. `account_menu.mark`: the comment at account_menu.h:126 ("shown before the current account") vs the menus, which draw
    it after the text (view.cpp:7313-7316, :7360-7363).

## 6. Merged, not yet live

Inline notes: 2.1 (#941, #942, #944, #985, #996: keyboard opening, modal keys, passes, following, wrap and repeat flags,
sounds, rounded end rows, tab text, names, archive), 2.2 (#996 `sounds.menu_open`, rounded rows), 2.4 (#975 tap
outside). Newest ruling not merged: 2.1 (one bubble with its tab, Glenn 2026-12-05). In progress: Command-L "Load",
PR #986.

## 7. Not yet configurable

- Drop menu layout rules: under the highlight, left edge on its left, width rules (account_menu.h:152-170);
  `kMinRowHeight` (account_menu.h:131).
- Drop menu row text role, never wrapped (view.cpp:7301-7302); text inset from the tab label (view.cpp:7250-7252).
- Session menu: opening by one click on the selected tab with two sessions or more (view.cpp:9354-9372); its plain
  keys (view.cpp:9323-9326); any other key closing it (view.cpp:9327-9336); light size and colour rule
  (view.cpp:7244-7245, :7288-7289); no height cap or scroll (account_menu.h:156-162); newest-first order
  (tab_sessions.h:41-46); label length `kSessionLabelChars` (tab_sessions.h:51); the tab's session title and its
  separator (view.cpp:175-176).
- Touch account menu: double tap to open (view.cpp:9449), the key rows `kTouchMenuKeys` (touch_keys.h:25-29).
- Pickers: heading words and "value → target" form (window.star:975-980); bindings stripped to `select_tab` while open
  (window.star:983).
- Phone list: row height, gap, padding, ordering of policy rows after tabs (view.cpp:1016-1072); back bar room
  (view.cpp:1123-1124); "No AIs yet" line (view.cpp:1024).
- Find bar gap, padding, field width (view.cpp:4024-4034), `kMaxMatches` (transcript_find.h:41), step wrapping
  (transcript_find.cpp:157-167).
- Terminal key row caps, order, spacing (remote_terminals.cpp:223-247).
- Attachment tray: stamp corners and glyph frame (view.cpp:1670, :1721-1726), click doing nothing.
- Voice: `kTail` (view.cpp:1095), mic labels and talk area layout (view.cpp:1077-1118), prompt mic size (view.cpp:1755).

## 8. Undetermined

- Prax's corners, hover and press looks for its ghost buttons (phone rows, back chevron, terminal caps, find buttons),
  its text field (find bar) and its popover (2.3). view.cpp:1761 says Prax's text area frame is "square … (3 px
  corners)"; Prax's source is not in the repository (CMakeLists.txt:112-150).
- Whether Prax gives the phone list's buttons and the back chevron keyboard focus (Tab, arrows, Enter) when a hardware
  keyboard is attached.
- What a held selection does when a tab key changes tabs under the session menu (the menu closes, view.cpp:7236-7240;
  whether the strip's own drag survives is Prax's).
- Whether Prax reports the PC's Alt as Meta, which on main decides when the session menu stops following tab keys off
  macOS (style.h:100 makes Command Alt there).
