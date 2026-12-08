# 07a Cards and modals

The rules every card shares (7.1 to 7.4), then each card (7.5 to 7.14); menus, pickers and bars are 07b (7.15 on).
"Modal", "card", "dialog", "picker", "sheet" and "menu" are the glossary's. Words are 02's, sound values 09's (this
part names the slot), toolkit behaviour 11's.

## 7.1 Where a card stands

Every card is centred across and down the whole window, the tab strip included, at any size and whatever is scrolled
(R116, R117). One function places them all: a layer over the whole window with its one child centred. The layer takes
no pointer itself, so the strip under it still works where the card lets it (7.3). On iOS and Android, with `ui_flags.mobile_top_dialogs` on, `typedDialogStyle` places top-mounted modals (`modalCard`,
`accountDialog` and `dialogCard`—fieldless modals as well as text-field cards) at the window's top (`dialog_inset` down),
centred across, above the on-screen keyboard (`src/view.cpp:2023-2029`).

Build this: every modal is one of two rounded cards nexus draws (R112, R113, R229): a list is the selection dialog
(7.11, the model picker's card and keys), and a question or value request is the rounded modal (7.10), with a field
where needed. No toolkit dialog (`prKitDialog`: title bar, close box, buttons; 11.5) is drawn, and a guard test
refuses any modal that is not one of the two. In v1.0.35, `Load` (`#1045`) and `/account` (`account_modal`) are already
migrated, while `secretDialog` (Vault), `accountDialog` (Accounts list) and `serverDialog` (Server) still use
`dialogCard` (`prKitDialog`) and `limitPanel` still uses `prKitButton`s, with no guard test in `tests/` yet. A card
records its kind when drawn; the kinds Escape backs out of are the modals (`openModal()` returns `"archived"` for Load
while `Load` registers `"account_selector"` in `View::popups`).

| key | value |
|---|---|
| `ui_flags.mobile_top_dialogs` | true |
| (fixed) popup kinds | disconnected, refusal, account_selector, sign_in, account_dialog, account_modal, secret, server, lock, dashboard_failed, connecting, terminal_problem, no_tabs, help, modal |
| (fixed) modal kinds | help, secret, server, account_dialog, account_modal, account_selector, modal, archived (`openModal()` kind for Load, 7.17) |

## 7.2 Look, dim and outline

**Look.** A card is a column filled `message_card.fill`, corners `message_card.radius`, padded
`ui_style.bubble_padding_y` top and bottom and `ui_style.bubble_padding_x` at the sides. Its first line is the Display
role at `message_card.text_size` (line height `ui_style.display_line_height` × that) in `message_card.ink`, centred and
wrapped; later lines are Body or BodySmall in the same ink.

Every registered popup card and its painted controls are rounded (`roundPopups()`, `roundCard()`, `roundControls()` at
`src/view.cpp:7958-8002, 10633`): the card at `message_card.radius`, and painted rows, fields and key pills at
`message_card.selected_radius` (R020, R112). (`limitPanel`, rendered inside `Part::Footer` as `Part::CaptionBubble`,
is not registered via `popupShown`.)

**Dim.** Under a card that dims, black at `message_card.backdrop_opacity` covers the window from the strip's bottom
down; the strip stays clear and clickable. The help sheet dims the whole window at `help.dim`. The lock card has no
dim.

**Outline.** A card that takes the person's input carries a solid ring inside its edge, the caret's orange lamp (06),
breathing `transcript_style.modal_pulse_slowdown` times slower than the caret, held lit under reduced motion or with
`transcript_style.idle_animations` false (R031, R115). It is `transcript_style.modal_outline_width` wide (0 draws none),
copies the card's corners, sits over everything in the card and takes no pointer. Every card here has it except the
limit offer.

```
 [ tab ][ tab ]                      strip: clear
 ......+=======================+.....   ring inside the edge, card's radius
 ......||     Display line    ||.....   dim: message_card.backdrop_opacity
 ......||      Body line      ||.....
 ......+=======================+.....
```

## 7.3 Escape, and what a card lets through

Escape backs out one context at a time, the overlay last (R160); the one order is 10.11. A card with no cancel
(Disconnected, the lock card) is not a modal. Build this: backing out of a modal by a press outside plays
`sounds.cancel` as Escape does (R179).

| card | keys that reach it | pointer |
|---|---|---|
| account selector family (`accountSelector`, including Load, 7.17) | `select_tab`, `account_action`, `account_picker`, `account_menu` and `Help` (`WindowCommand::Help`); Build this: swallow unbound shortcuts ahead of `route()` and check ahead of `disconnectedHolds` | the card and the strip; Build this: wheel scrolling over `accountSelector` (ignored in v1.0.35); the rest swallowed |
| the selection dialogs not yet migrated off `prKitDialog` (accounts list 7.12, vault names 7.8) | Build this: the dialog's own (7.11); only `select_tab` (as pickers) | the card; wheel on the card; the rest swallowed (R229) |
| rounded modals: ask card, the vault's other pages, server, policy modal | the card's own; no window binding | the card; a press outside backs out |
| help sheet | its scroll keys and Escape | none, except tapping the header close pill (`[esc] Close`) on a touch screen with no keyboard (taps elsewhere do nothing, `#1046`) |
| Disconnected card | plain Escape, `select_tab`, `open_terminal`, `close_terminal`, `close_tab`, `stop` | the strip only |
| lock card | `ui_keys.confirm`, `ui_keys.dismiss` | the card |

A modal never moves native keyboard focus out of the overlay's window (R174). While any modal card, picker, or dialog
is open on the active tab, zero caret and zero selection highlight are drawn in the prompt window, and dismissing it on
the same tab restores keyboard focus, caret, and prior selection to the prompt (R248).

## 7.4 Shared values

A value out of range refuses the whole policy and the last good one stays (R200). On an AI's tab the account rules lay
the row defaults under `message_card`, then the config wins.

| key | value |
|---|---|
| `message_card.fill` / `ink` | "#303030" / "#ffffff" |
| `message_card.radius` | 20 (0 to 64) |
| `message_card.text_size` | 34 (12 to 72) |
| `message_card.backdrop_opacity` | 0.5 (0 to 1) |
| `message_card.email_ink` / `email_weight` | "#477fba" / 700 (also the Strong role's weight) |
| `message_card.unselected_weight` | 400 (the Caption role's weight) |
| `message_card.selector_width_em` / `ask_width_em` | 16 (6 to 80) / 40 (6 to 120) |
| `message_card.visible_rows` | 10 (1 to 40) |
| `message_card.side_extension` / `vertical_extension` | 20 / 10 (percent, 0 to 50) |
| `message_card.selected_fill` / `selected_ink` | "#86c5ff" / "#ffffff" |
| `message_card.selected_opacity` / `selected_radius` | 0.5 / 8 |
| `message_card.row_height` / `row_gap` / `heading_gap` | 1.45 / 0.15 / 0.8 Body line heights |
| `ui_style.dialog_width` / `dialog_inset` / `dialog_margin` | 420 / 120 / 60 |
| `ui_style.selector_padding_lines` | 0.18 |
| `ui_style.focused_outline_width` / `focused_outline_inset` | 2 / 4 |
| `transcript_style.modal_outline_width` / `modal_pulse_slowdown` | 3 / 5 |

## 7.5 Disconnected card

One card saying `ui_text.disconnected_label`, or, for a wire-format refusal, that refusal's line, over a dashboard or AI
tab, never a terminal (R118). The tab under it is dimmed; the strip stays clear and works (R119). It is as wide as its
text, at most the window; a long line wraps.

Timing: the window counts its server lost when the link has ended, or when nothing has been heard for 6000 ms (fixed).
The Lost outline (06) shows from that frame. The card shows 1000 ms (fixed) later, for a window that has heard its
server at least once; a window that never has shows "Connecting to nexus" (`ui_text.connecting_label`) instead. The card
goes in the frame the link is heard again.

```
 [ tab ][ tab ]               strip: works
 ....+==================+....
 ....||  Disconnected  ||....
 ....+==================+....
```

The card is still via `transcript_style.disconnected_outline_still` (shipped `true`, `src/view.cpp:8762`): its outline is
held lit and it asks for no frames (R118, R119).

| key | value |
|---|---|
| `transcript_style.disconnected_outline_still` | true |

**Keys inside.** None of its own. Plain Escape hides the overlay. The tab keys, Command-T, Command-W, Command-Escape
(stop, R158) and the hotkey work. Enter sends nothing and the draft stays; the prompt has no focus and no caret (05).
**Closes.** Only when the link is heard. **Sounds.** None.

## 7.6 Lock card

The only thing drawn while the window is locked: one card with a title and a message, no strip, tabs or names.
Terminals keep running unseen; a dashboard is told it is hidden. iOS locks at launch, after the background or inactive,
when the screen locks, and after `lock_idle_minutes` idle; desktops draw it only for the `--locked` screenshot fixture
(R011); Android has none. No dim, with the outline.

```
 +==========================+
 ||        Locked          ||   ui_text.lock_title or lock_title_prompting (Display)
 ||  Tap to unlock.        ||   one ui_text.lock_* message (BodySmall)
 +==========================+
```

The message is one of `ui_text.lock_sleep`, `lock_screen_lock`, `lock_session_switch`, `lock_background`, `lock_idle`,
`lock_failed`, `lock_cancelled`, `lock_unavailable`, `lock_prompting`, filled with the `lock_again_*`, `lock_retry_*`,
`lock_method_*` and `lock_detail` words; iOS uses the tap words, other platforms the key words (fixed).

**Keys inside.** `lockCard` binds `ui_keys.confirm` (press only: ask the system to unlock) and `ui_keys.dismiss` (hide the
overlay). Build this: honour `ui_keys.confirm` / `dismiss` in `lockScreenTakes` (`frame_host.cpp:2658-2661` hardcodes
Enter/Escape), wire `view.hide` on iOS (`main_ios.cpp`), refresh `lockIdleSeconds` on policy reload on iOS, and drop
input while locked before clearing `signInFeedback_` or `view->problem` (`frame_host.cpp:2891-2898`). A click or tap
on the card asks to unlock.
**Closes.** When the system grants. **Sounds.** None: the window is silent while locked.

| key | value |
|---|---|
| `lock_idle_minutes` | 10 |

## 7.7 Ask card

A modal asking for one value: one centred line saying what to enter or paste and one long pill field (`AskPill`, R120,
R240). It shows while the link has a secret ask: `/secrets set NAME`, an AI's `nexus_secrets(action="set", name=...)`
request bound to `vault/<ai>/<account>` in the calling AI's tab (R241), or a sign-in code. While it shows the
signed-out card and every selector go.

```
 +====================================================+
 ||        rowan: Paste the code here                ||   Display, centred, wraps
 ||  (             ••••••••••••                   )  ||   pill field, masked & horizontally centred (R240)
 +====================================================+
```

It is the selector card without a face (7.11): `message_card.ask_width_em` × `ui_style.body_size` × k wide, at most
the window less `ui_style.dialog_margin` each side, padded `bubble_padding_y` / `bubble_padding_x` all round. The line
(`askLine`) is the reason (`why`), else `"account: what"` (when `account` non-empty), else `"what"`, prefixed
`"asker: "` when an asker is named; a sign-in code's reason is `ui_text.sign_in_code_hint`. The field (`AskPill`) is
masked, focused, full width, one Body line plus `ui_style.bubble_padding_y` tall (fixed), ends fully round, fill
`prompt_style.fill`, border `prompt_style.border` at `ui_style.prompt_border_width`, **masked text horizontally centred**
(`TextAlign::Center`, R240), text inset half its height, `message_card.heading_gap` Body lines under the line. No title
bar, close box or reveal.

**Keys inside (R240).** Typing and pasting go into the centred masked field; **paste populates the pill without
auto-closing** (unlike v1.0.35's immediate-submit paste). Pressing `Enter` (`ui_keys.confirm`) trims surrounding spaces
and matched quote pairs ("…", '…', \`…\`, “…”, ‘…’; fixed) repeatedly and submits/saves if non-empty (empty does
nothing). On save success, the ask card **closes immediately with no follow-up confirmation dialog** (no
`VaultPage::Message` / `"Stored..."` card), wipes secret bytes, and **returns keyboard focus directly to the active chat
prompt** (`Composer`). On save failure (or a code the server refuses), the ask card **stays open with the error line**
(scrubbing any echoed secret bytes) so the person can edit or retry. For AI-initiated `nexus_secrets(action="set", name=...)`,
only `stored` or `cancelled`/`refused` returns to the caller — never raw secret bytes (R241).
The ask card is the rounded modal (7.10) with a field: the pattern every modal that asks for a value follows (R229).
**Closes.** Save success; Escape; a press outside. **Sounds.** `sounds.dialog` on show; `sounds.confirm` on save;
`sounds.cancel` on back out.

## 7.8 Vault pages

The account's stored secrets, opened by `/secrets` (not listed in help). `/secrets` lists names; `/secrets NAME` shows
one; `/secrets set NAME` is the ask card with `ui_text.vault_enter_value`. A bad form says `ui_text.secrets_usage`; no
vault, `ui_text.secrets_needs_account`.

Build this (R229): migrate all Vault pages off `prKitDialog` (`dialogCard` in `src/view.cpp:7203-7242`) so no title
bar, close box or toolkit buttons are drawn:

- **Names** becomes the selection dialog (7.11): heading vault-title ("account: what", `what` being `ui_text.vault_title`),
  then a row per name in the server's order, the first lit at opening; none, `ui_text.vault_empty` as its one line.
  It scrolls and wraps as every selection dialog does, with `sounds.dialog`/`step`/`confirm`/`cancel` (in v1.0.35,
  Names uses `prKitButton`s inside `dialogCard`, prints `asking->why`, and omits `sounds.step` and outside-close
  `sounds.cancel`).
- **Read** and **Waiting** become the rounded modal (7.10): the heading vault-title with the name (Read)
  or `ui_text.vault_title`, then on Read the value as "••••••••" (fixed) with `ui_text.secret_reveal` under it as a
  line, not a button: holding a press on the card shows the value while held (Rowan, 2026-12-05, under R229; in
  v1.0.35 Read uses a `prKitButton` inside `dialogCard`). Waiting has the heading alone. Under **R240**, secret saves
  have **no** follow-up `Message` confirmation card: save success closes AskCard directly back to the chat prompt, while
  save failure keeps AskCard open inline with `ui_text.vault_save_failed` / error text so the user can retry (read
  errors still surface `vault_failed` / `vault_unavailable`).
- **Set** trims clipboard padding from API keys only: a name `API_KEY` or ending in `_API_KEY` is saved without leading
  or trailing ASCII whitespace, from a paste or typing alike; any other name is saved byte for byte (R264, v1.0.48, PR
  #1132; v1 `src/frame_host.cpp`, test `tests/window/test_frames.cpp` through the native paste event). Not yet in v2
  code (`app/window/secret_dialog.cpp`): roadmap `t-v2-api-key-trim`.

```
 +==================================+
 ||        rowan: Secrets          ||   heading (Display), selection dialog
 ||     ( GH_GATE_TOKEN )          ||   lit row
 ||        OPENAI_KEY              ||
 +==================================+
```

**Keys inside.** Names: the selection dialog's keys (7.11): Up / Down move the light, wrapping; Enter opens the lit name;
Escape backs out. Other pages: Escape backs out; Enter does nothing. The reveal has no key (R210; 10.10).
**Closes.** Escape, a press outside a rounded page, the tab's AI changing, a write saved. **Sounds.** The selection
dialog's on Names (7.11: `sounds.dialog` on show, `sounds.step` on a move, `sounds.confirm` on opening a name,
`sounds.cancel` on Escape); `sounds.cancel` on backing out of another page.

## 7.9 Server dialog (iOS, Android)

Asks which server to connect to, at launch when no `--server`, client config or kept server names one, and from the
`ui_text.change_server` control under the status line while a server is kept. Desktops never show it. Build this (R229): migrate the Server dialog off `prKitDialog` (`dialogCard` in `src/view.cpp:8084-8126`) onto the
rounded modal (7.10) with a pill field, matching the ask card's pattern (7.7) at the window's top
(`ui_flags.mobile_top_dialogs`), with no title bar, close box or buttons, and playing `sounds.cancel` on back out
(in v1.0.35 it still uses `dialogCard` with width `ui_style.dialog_width`, a `PrKitControlSize_Sm` `prKitTextField`,
and no `sounds.cancel` on outside/close dismissal).

```
 +====================================+   top of the window on a phone
 ||             Server               ||   ui_text.server_title, Display, centred
 ||  Your login on the machine ...   ||   ui_text.server_description, Body
 ||  ( you@your-mac.tailnet.ts.net ) ||   pill field, email kind
 ||  (problem, BodySmall, notice)    ||
 +====================================+
```

One field, email kind (an @ key, no auto capitals), focused, holding the kept server or what is typed, placeholder
`ui_text.server_placeholder`, cut with "…" to the field. Under it the last Enter's problem.

**Keys inside.** Typing clears the problem. `ui_keys.confirm` (press only) checks the address: a good one is kept and,
the first time, starts the link and closes; a change while linked is kept for the next launch; a bad one stays with its
reason. `ui_text.change_server` has no key (R210, R211; 10.10).
**Closes.** Backing out (Escape, press outside) closes only when a server is kept; with none it opens again
next frame. **Sounds.** `sounds.confirm` on Enter; `sounds.cancel` on back out.

## 7.10 Policy modals: archive_session and logout

Every question the window asks is one card declared in Starlark (`modals` in window.star, each declaration over the
defaults) and drawn by one piece of code (R113). This card is the rounded modal: every question in the window, and
every request for a value (with a field, as the ask card 7.7 and the server dialog 7.9), is drawn as it (R229). The card is the selector card without a face,
`message_card.selector_width_em` wide, over the dim, with the outline; its title in Display (centred by `title_align`,
or "left"), its lines in Body, `{ai}`, `{account}` and `{session}` filled by the window. A modal is the question
alone: it has no buttons and no close box, and nothing on the card confirms (R114, R221). A declaration cannot give a
modal buttons: one that names `buttons` is refused like any malformed policy answer.

```
 ....+============================+....
 ....||  Archive <session name>?  ||....
 ....+============================+....
```

**Keys inside.** Plain Enter (no modifier, press only) answers it and runs the declared action; Escape backs out.
Every other key does nothing; a press on the card does nothing. **Closes.** Enter, Escape, or a press outside the card
(backs out), on the press (R121). **Sounds.** Enter plays the declaration's `accept_cue`: `"confirm"`
(`sounds.confirm`) by default, `"select"` (`sounds.select`, the generic selection sound) where declared; an action with
its own cue (`own_cue`) plays only that (R179, R217). Backing out plays `sounds.cancel` (`cancel_cue`; Build this: honour `cancel_cue: false` on Escape too, which
`dismissModal` at `view.cpp:10509` ignores in v1.0.35); `open_cue` plays `sounds.modal_open` on show.

Shipped declarations:

- `archive_session`: "Archive {session}?", `{session}` the session's label as the session menu shows it, else
  `ui_text.session_unnamed` (02), and nothing else (R221). Command-W on an AI tab whose AI has two live sessions or
  more asks it, for a dirty session only; a clean one is archived at once with no question, playing
  `sounds.session_close` (R148, R149, R180). With the session menu open it asks about the lit session (R136). Enter
  archives; Escape cancels. It plays `sounds.modal_open` on show, and Enter plays `sounds.select` alone, its
  `accept_cue`, with no close cue beside it (R217).
- `logout`: `ui_text.sign_out_title` + " of {account}?". Enter on a draft of `/logout` with a server asks it and clears
  the draft; without a server the line `ui_text.connect_sign_out` shows. Enter logs the AI out; a failure shows
  `ui_text.logout_failed` under the transcript.

| key | value |
|---|---|
| `modals` | by id, over the shipped two |
| (defaults) `lines`, `fields` | [] each |
| (defaults) `own_cue`, `cancel_cue`, `open_cue`, `accept_cue`, `title_align` | False, True, False, "confirm", "center" |
| `modals.archive_session` | `action` "archive_session", `accept_cue` "select", `open_cue` True |
| `ui_flags.archive_clean_session_without_asking` | true |

## 7.11 Account picker (the `/account` card and the signed-out card); the selection dialog

One centred list of the AI's accounts, used three ways: the signed-out card, the `/account` card, and the model and
effort pickers (7.19). This card, with the model picker's keys, is the selection dialog: every list the window offers in
a modal is drawn and keyed as it (R229): the pickers here and in 7.19, Load (7.17), the accounts list (7.12) and the
vault's names (7.8). Each names its rows, its heading and what Enter does; the look, the scrolling, the wrapping, the
keys, the pointer and the sounds are this section's. Sign-in is this picker (R122): Enter on an account switches to it, signing it in first if needed
(R124). The card is dark: `message_card.fill` with `message_card.ink`. A switch, by the card or typed, changes only the
session it is made in, the one the tab shows; the AI's other sessions, every other tab and the AI's default account
keep theirs (R224).

- **Signed-out card**: on an AI tab whose account needs sign-in, while it has linked accounts and has not been dismissed
  for that account and tab. Dimmed behind. Enter on a draft that is not a nexus command brings a dismissed one back.
- **`/account` card**: Enter or Command-Enter on a draft of `/account` alone, the touch account menu's sign-in row, or
  the accounts list's sign-in row. `/account <email or name>` switches with no card; a name matching none shows a line
  naming the accounts and keeps the draft. `/select`, `/switch` and `/login` answer "Use /account <email>." (R153). Tab
  completes `/account ` from the linked accounts.
- **Account picker**: `account_picker_open` on a signed-in AI; no shipped key opens it.

```
      .  +=======================+  .    face: past the card by side/vertical_extension
      .  ||       Account       ||  .    heading (signed-out and /account), Display
      .  ||  ( glenn@example )  ||  .    lit row: selected_fill, Strong, selected_ink
      .  ||    other@example    ||  .    unlit: Caption at unselected_weight
      .  +=======================+  .
```

The card is `message_card.selector_width_em` × `ui_style.body_size` × k wide, at most the layer's width ÷ (1 + 2 ×
`side_extension`/100), padded `bubble_padding_y` top and bottom and `ui_style.selector_padding_lines` ×
`ui_style.line_pitch` at the sides. Its face reaches `side_extension` percent past each side and `vertical_extension`
past top and bottom, filled `message_card.fill`, corners `message_card.radius`, carrying the outline. Its height is
capped at (window height less twice the strip) ÷ (1 + 2 × `vertical_extension`/100) (fixed; Build this: apply this
clamp when `modal == true` in `/account` too, which `view.cpp:1541` currently skips) and shows at most
`message_card.visible_rows` (`10`) rows around `view.selectorTop`, keeping the lit row in view (Build this: wrap rows
in a scroll container so mouse-wheel scrolling works over `accountSelector`, R229). Rows are `message_card.row_height` Body lines tall, stretched across,
`heading_gap` below the heading else `row_gap` apart, the label centred. The lit row: Strong at `email_weight`, fill
`selected_fill` at `selected_opacity` with a highlight pulse (08), corners `selected_radius`, ink `selected_ink`;
it wraps. Unlit rows: Caption at `unselected_weight`, inverse tone, one line, never cut (11.10). No accounts: the
signed-out card does not show; the `/account` card shows `ui_text.no_linked_accounts`.

**Keys inside** (`account_picker_keys`): ArrowUp / ArrowDown light the previous / next account, wrapping; Enter picks the
lit one; Escape backs out (the signed-out card is then dismissed for that account and tab). The wheel scrolls the
rows. No other key switches the account (R080). Typing does nothing in a selection dialog. With `sign_in_on_select`, every pick signs in first if needed, then switches; off, a pick only switches.
A click or tap on a row picks it; a press elsewhere below the strip is swallowed and does not close the card.
**Closes.** A pick, Escape, the tab leaving the front, a secret ask. **Sounds.** `sounds.dialog` on show;
`sounds.step` when the light moves (R185); `sounds.confirm` on every pick (R179); `sounds.cancel` on Escape.

| key | value |
|---|---|
| `centered_account_menu` | true |
| `sign_in_on_select` | true |
| `ui_flags.selector_wrap` | true (controls wrap-around on Up/Down across selectors; gated on `archived_end` for Load) |
| `account_picker_keys` | {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"} |
| `account_picker_shortcuts` | {} |

Picking an account row (`PickedLogin`, `#1058`) probes enrollment on pick (`Build this:` play `sounds.confirm` on
`login:` and popover picks too, which `view.cpp:1417, 1999` omit in v1.0.35). Off vanilla (`centered_account_menu` false)
an empty `action_width` placeholder sits in `Part::ActionRow` while the sign-in card mounts in `popupLayer(false)`
centred over the whole window (`view.cpp:1647, 8666-8711`): `ui_text.sign_in_action` with `{account}`, the email in `message_card.email_ink`, `ui_text.sign_in_hint`;
ringed in `message_card.ink` (`focused_outline_width`, inset `focused_outline_inset`) while focused. Enter or a click
opens sign-in, keeping the draft; no Escape, no sound.

## 7.12 Accounts list

Build this (R229): migrate the Accounts list off `prKitDialog` (`accountDialog` `!slotPicker()` at `src/view.cpp:7742,
7774-7804`) onto the selection dialog (7.11), listing the AI's signed-in accounts (current marked `account_menu.mark`
and lit at opening), then `ui_text.sign_in_another`, headed `ui_text.account_title`, with no title bar, no close box
and no `prKitMenu` rows. It opens from the touch account menu's rows (7.18), and is refused off an AI's tab
(`ui_text.open_ai_account`) or with no roster (`ui_text.account_switch_pending`, `ui_text.connect_choose_account`). In
v1.0.35 it still renders inside `dialogCard` (`prKitMenu` / `prKitMenuItem`), truncates labels with
`account_menu.dialog_text_em`, omits `sounds.dialog`/`step`/`cancel`, and closes silently on the current row.

```
  .  +============================+  .
  .  ||         Account          ||  .   heading (Display)
  .  ||  ( glenn@example.com ✓ ) ||  .   lit at opening: the current account
  .  ||  Log in to a new account…||  .
  .  +============================+  .
```

None signed in: `ui_text.no_signed_in_account` as its one line.

**Keys inside.** The selection dialog's (7.11): Up / Down move the light, wrapping; Enter picks; Escape backs out.
Another account switches; the current one closes with no change; the sign-in row opens the `/account` card. **Closes.**
A pick, Escape, the tab changing, a secret ask. **Sounds.** The selection dialog's: `sounds.dialog` on show,
`sounds.step` on a move, `sounds.confirm` on a switch, `sounds.cancel` on Escape.

## 7.13 Limit offer

The choice when the subscription runs out mid-request: switch to another account, or drop to a lower model, on an AI tab
while the server offers a choice for the shown session. Build this: the offer is a selection dialog (7.11) with two rows,
the account first, then the model, and no buttons (Rowan, 2026-12-05, under R229; in v1.0.35 `limitPanel` still draws
`prKitButton`s inside `Part::Footer` / `Part::CaptionBubble`). Up / Down move the light, wrapping; Enter takes the lit
choice and the dialog goes that frame (R121); Escape closes it with the offer left open.
`limit_choice_keys.account` and `.model` still take a choice directly. With no connection, or while a choice waits, it
shows no rows. **Sounds.** The selection dialog's (7.11).

```
 +==================================+
 ||  Out of Fable                  ||   heading, selection dialog
 ||  ( Switch to b@c.com )         ||   lit row
 ||    Use Opus                    ||
 +==================================+
```

| key | value |
|---|---|
| `limit_choice_keys.account` / `.model` | "Command+Shift+A" / "Command+Shift+O" |

## 7.14 Help sheet

A card over the darkened whole window listing the commands and keys in grouped columns, fully modal until Escape
(R125, R126). `/help` opens it; no key does (R228). If the policy gives
no sheet, the line under the transcript is `ui_text.help_failed` with `ui_text.help_missing`.

```
 ##  +==================================================+  ##   whole window dimmed at help.dim
 ##  || nexus v1.0.35                  [esc] Close     ||  ##   title top left (R127), header close pill
 ##  || Type to talk to this tab's AI: ...            ||  ##   intro
 ##  || Essentials      Prompt         Conversation   ||  ##   group headings
 ##  || [⌘`] Show nexus [↩] Add ...    [/clear] Clear ||  ##   key pills, then descriptions
 ##  +==================================================+  ##
```

**Layout.** A layer over the whole window taking every input. The card is its columns' width plus a margin each side,
at most the window less a margin each side and its height less two; fill `help.colors.background`, corners
`message_card.radius`, the outline; it scrolls inside with no scrollbar. The title is `help.version_format` with the
running version, or `help.title` when unknown or the format is "". In the header (`view.help.closeKey`), a close pill
renders `ui_keys.dismiss` and `help.close_text` (`[esc] Close`), placed top-right (`z = 1`) over the banner when shown
or beside the title otherwise (`view.cpp:9214-9231`). The intro stands `intro_gap` ems above the groups; unless
`help.intro` is set it names the keys that send. A titled section has a heading over a 1 px (fixed) rule in
`help.colors.rule`; the shipped one section has none. Each group has a heading in `help.colors.heading`, then rows: keys
as pills (fill `key_fill`, text `key` at `key_weight`, corners `pill_radius`, padding `pill_padding_x` × `pill_padding_y`
ems, `pill_gap` apart, wrapping in the key column), `key_gap`, the description in `help.colors.text`. A bottom-right
version line (0.8 × text size, fixed) draws only for a non-empty `version`; the policy sends "".

**Sizes.** Layout points at the reference window × the window's scale (min of width ÷ `reference_width` and height ÷
`reference_height`, held in `min_scale`..`max_scale`) × k; other lengths are ems of `text_size`. The margin is `margin`
ems, at most max(16, 6% of the window's width) (fixed).

**Columns.** As many as fit the window less four margins, up to `max_columns`, each as wide as its widest group. A
group's key column is its widest key cell, unless that is over 1.2 × (fixed) the cell nine rows in ten (fixed) fit, when
the rare wide keys wrap. Groups keep their order and are cut into columns making the tallest as short as possible. With
one column, or more sections than columns, sections stack and key columns cap at 0.55 of the column (fixed). While the
plan is taller than the window less two margins the type shrinks, up to 4 tries, each by room ÷ height × 0.995 (fixed),
never below `min_scale`; past that the card scrolls. A narrow window or a phone gets one stacked column.

**Banner.** Off (while closed, `helpBannerWarm` draws a `1×1` element at `(0,0)` with opacity `0.002` to pre-upload the
texture, `view.cpp:9121-9148`). On, the program's image replaces the title, composited with `PrDrawBlendMode_Screen`,
capping `fadeLeft` at `0.8 × inset × imageWidth` and sized/faded by `banner_*` (`bestHeight - 0.5f` layout
tie-breaker favors narrower earlier columns).

**Rows.** Generated from the live bindings: one per command, one per key idea bound now, minus `help.unlisted`, sorted
into `help.groups` in item order; empty groups dropped; leftovers form a last group `help.more_title`. Keys show as the
keyboard prints them: Mac symbols on macOS and iPad, PC words joined by "+" on Linux and Windows (R128). No key opens
the sheet (R228), so Essentials lists `/help` (the one way to open help) and AI keeps `scroll_top` and
`scroll_bottom` listed (`window.star:409-416, 670-679`, `#1046`).

**Keys inside.** `ui_keys.dismiss` (Escape) closes. ArrowUp/Down scroll one line (a row line
plus `row_gap`); PageUp/PageDown and Space/Shift-Space a page (the viewport less a line); Home/End and
Command-Up/Down the top / bottom; the wheel scrolls; anything else does nothing (all fixed). A mouse click does nothing (Build this: guard `helpInput` with `!keyboard.repeat`, omitted at `view.cpp:10579-10581`).
`/help` typed while the sheet shows closes it too (Rowan, 2026-12-05, under R229); on a touch screen with no hardware
keyboard, tapping inside the header close pill (`[esc] Close`, `view.help.closeKey`) acts as Escape while taps
outside or elsewhere do nothing (`view.cpp:10598-10621`). **Closes.** Escape or `/help`. **Sounds.** None on open; `sounds.cancel` on close.

| key | value |
|---|---|
| `help.title`, `intro`, `close_text`, `version_format`, `more_title` | words: 02 |
| `help.banner` / `help.dim` | False / 0.5 |
| `help.sections` | [{"id": "all", "title": ""}] |
| `help.groups` | Essentials, AI, Sound, Prompt, Tabs, Conversation, Model and account |
| `help.unlisted` | picker, complete, limit_account, limit_model, scroll_page, find_open, find_next, find_previous, find_bar_step, find_bar_close, select_edge, word_move, word_delete, line_move, clipboard, remove_attachment, zoom_in, zoom_out, hide_app, select_message, quote_selected, copy_message, /restart, /close, /quit |
| `help.layout.reference_width`, `reference_height`, `min_scale`, `max_scale` | 1728, 1117, 0.8, 1.5 |
| `help.layout.title_size`, `intro_size`, `section_size`, `heading_size`, `key_size`, `text_size` | 26, 20, 23, 20, 20, 20 |
| `help.layout.title_weight`, `section_weight`, `heading_weight`, `key_weight`, `text_weight` | 700, 700, 700, 600, 400 |
| `help.layout.line_height`, `row_gap`, `heading_gap`, `group_gap`, `section_gap` | 1.35, 0.25, 0.35, 1.0, 0.5 |
| `help.layout.intro_gap`, `margin`, `column_gap`, `key_gap`, `max_columns` | 1.1, 1.3, 2.0, 0.8, 3 |
| `help.layout.pill_padding_x`, `pill_padding_y`, `pill_radius`, `pill_gap` | 0.42, 0.08, 0.32, 0.35 |
| `help.layout.banner_max_height`, `banner_min_height`, `banner_word_left`, `banner_word_right` | 0.2, 5, 0.031, 0.37 |
| `help.layout.banner_keep`, `banner_fade_left`, `banner_fade_right`, `banner_fade_top`, `banner_fade_bottom`, `banner_gap` | 0.1, 0.025, 0.16, 0.14, 0.38, 0.5 |
| `help.colors.background`, `title`, `intro`, `section` | oklch(0.155 0.009 255), oklch(0.97 0 0), oklch(0.82 0.004 255), oklch(0.97 0 0) |
| `help.colors.heading`, `key`, `key_fill`, `text`, `rule` | oklch(0.80 0.105 244), oklch(0.985 0 0), oklch(0.30 0.008 255), oklch(0.74 0.006 255), oklch(0.32 0.008 255) |
