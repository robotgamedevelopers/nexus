# 07a Cards and modal dialogs

This part describes every card and dialog vanilla nexus draws over its window: the shared rules every modal follows,
then each card in turn. Menus, pickers and bars are in `07-cards-menus-bars-b.md`. Together the two files are the map of
every popup a person can change.

Line numbers: v1.0.19 (tag 8ed00239), the build installed on the owner's machine. Where origin/main has merged a change
that is not in v1.0.19, a "Merged, not yet live" note follows the item.

Paths: `view.cpp` is `src/view.cpp`, `frame_host.cpp` is `src/frame_host.cpp`, `window.star` is
`policy/rules/client/window.star`, `accounts.star` is `policy/rules/client/accounts.star`, `config.json` is
`policy/rules/config.json`.

Owned elsewhere and named here by key only: every word (`ui_text.*` and literals: 02); text roles, fonts, colours of the
strip and the tab highlight (03); the transcript and its caption bubble (04); the prompt, its fill and border
(`prompt_style.*`: 05); the caret lamp that colours the modal outline and the session lights (06); motion and the overlay
zoom (08); every `sounds.*` value (09; this part names the slot); global keys and `ui_keys.*` values (10).

## Terms

- **Card**: a rounded box that stands in the middle of the whole window and holds a message, a question or a list.
- **Modal**: a card that takes the keys while it shows. Nothing under it reacts until it closes.
- **Prax**: the UI toolkit nexus draws with (fetched at build time, not in the repository). A "Prax dialog" is Prax's
  own dialog: a card with a title bar and a close box. Its internals are not in this repository.
- **Popup layer**: a box nexus places over the entire window, strip included, with its one child centred across and
  down (`centreOverWholeWindow`, view.cpp:8081). Every nexus-drawn card stands in one.
- **Dim**: black laid over what is under a card, at a set opacity.
- **Modal outline**: the pulsing orange ring drawn inside a modal card's edge (section 1.4).
- **k**: the window's text scale (zoom). Every point value below is multiplied by k when drawn.
- **Lit row**: the row a list's keys point at, drawn filled.
- **Strip**: the tab strip along the window's top (03).

## 1. What every modal shares

### 1.1 Where a card stands

Every card is centred across and down the entire window, the strip included, at any size and whatever is scrolled. The
owner's rule (AGENTS.md:245, Glenn, 2026-12-03): "I want ALL modal popups to have code that makes them centered
horizontally and vertically across the ENTIRE SCREEN".

There are two ways a card gets there:

- **Nexus's own layer** (`popupLayer`, view.cpp:8115). The layer covers the window from (0, 0) to its extent and takes
  no pointer itself, so the strip under it can still be clicked. Used by the Disconnected card, the lock card, the
  sign-in card, the account selector (and so the pickers) and, with a layer that takes every input, the help sheet.
- **Prax's modal** (`typedDialogStyle`, view.cpp:1955). Prax places its dialog `ui_style.dialog_width` wide, inset
  `ui_style.dialog_inset` from the window's edges, centred. On iOS and Android it is placed at the window's top instead,
  above the on-screen keyboard (`ui_flags.mobile_top_dialogs`, read at main_ios.cpp:453, main_android.cpp:630). Used by
  the ask card, the vault pages, the server dialog, the accounts dialog, the /logout dialog and the /select card.

Each drawn card records its kind (`popupShown`, view.cpp:8131) from `kPopupKinds` (view.h:355). Kinds that Escape
backs out of are `kModalKinds` (view.h:1038): help, secret, server, account_dialog, account_modal, account_selector.

### 1.2 Look

A nexus card is a flex column filled `message_card.fill`, corners `message_card.radius`, padded
`ui_style.bubble_padding_y` top and bottom and `ui_style.bubble_padding_x` at the sides (view.cpp:417-425, :550-554).
Its first line is in the Display role, whose size is `message_card.text_size` and line height
`ui_style.display_line_height` times that (view.cpp:8903), in `message_card.ink`, centred and wrapped. Second lines are
Body or BodySmall in the same ink.

A Prax dialog in v1.0.19 is Prax's own drawing: a title bar with the title and a close box, then a body. Nexus does not
round it (see Disagreements: "Prax's dialog draws everything square", commit 21ec30c5).

Rounding rule (AGENTS.md, Glenn, 2026-12-04): "Always rounded rectangle dialog. not square." Newest design-language
ruling (Glenn, 2026-12-05): "I think this is our design language. No square edges."

Merged, not yet live: #996 rounds every Prax dialog by construction (`dialogCard`: corners `message_card.radius`, the
title bar clipped to them) and, after every frame's popups, gives any square painting box in a popup (button, field,
row, close box) `message_card.selected_radius` (`roundPopups`).

### 1.3 Dim

- A card in a nexus layer with dim (the Disconnected card and the account selector) has black at
  `message_card.backdrop_opacity` laid from the strip's bottom to the window's bottom. The strip stays clear and
  clickable (view.cpp:8115-8127).
- Prax's cover under its dialogs is painted the same black (`dimDialogBackdrop`, view.cpp:1454). Whether that cover
  reaches over the strip is Prax's (Undetermined).
- The help sheet dims the whole window, strip included, at `help.dim`.
- The lock card and the sign-in card have no dim.

### 1.4 The modal outline

Every card that takes the keys carries a solid ring inside its edge (`modalOutline`, view.cpp:1402). Its colour and
pulse are the prompt caret's lamp (06), breathing `transcript_style.modal_pulse_slowdown` times slower. It is held lit
under reduced motion or with `transcript_style.idle_animations` false. A width of 0 draws none. It copies the card's
corner radii, sits above everything in the card and never takes the pointer. Owner (Glenn, 2026-12-02): "Please do a
pulsing orange thick outline, like the cursor OK?" / "This indicates full modal." Every card in this file has it except
the limit offer.

```
 +=================================+   <- ring: transcript_style.modal_outline_width, inside the edge,
 ||                               ||      same radius as the card
 ||         Display line          ||
 ||          second line          ||
 +=================================+
```

### 1.5 Escape: one context at a time

Owner's rule (AGENTS.md:332): "Escape always backs out one context: a pop-up, the session menu, a drag. The last
context is the overlay itself." The order in v1.0.19 (`FrameHost::route`, frame_host.cpp:2523):

1. Lock screen (frame_host.cpp:2538): only plain Enter, plain Escape and pointer events reach it. Its Escape hides the
   overlay.
2. Session menu, open (frame_host.cpp:2541): plain Escape closes it (07b).
3. `dismissModal` (frame_host.cpp:2546-2556, view.cpp:9599) closes the topmost of `openModal`'s order (view.cpp:9589):
   help, secret (ask card, vault pages), server, account dialog or /select card, account selector (signed-out card,
   account picker, model and effort pickers). It plays `sounds.cancel` once on the key, then closes. It does nothing
   while an input method composes in a focused field. A held Escape's repeats, and its key-up, after it closed a modal
   are swallowed (`dismissLift_`).
4. Disconnected card: plain Escape passes through and hides the overlay (frame_host.cpp:2389).
5. Find bar: its `find_bar_keys` Escape closes it (07b).
6. Nothing open: Escape hides the overlay (view.cpp:7522-7526), except on a terminal tab, during a tab drag, while
   composing, and in `--windowed`.

### 1.6 What a card lets through

| card | keys | pointer |
|---|---|---|
| account selector family | only bindings for `select_tab`, `account_action`, `account_picker`, `account_menu`, `help` run (view.cpp:7083-7086); other keys, text, paste taken (frame_host.cpp:2621-2626) | presses on the card and on the strip; scroll on the card; all else swallowed (frame_host.cpp:2611-2619) |
| ask card, vault pages | every event goes to the tree, where the field has focus; no window binding runs (frame_host.cpp:2604-2610, view.cpp:7072-7075) | Prax's |
| server, accounts and /logout dialogs, /select card | to Prax; no window binding runs (frame_host.cpp:2587-2588, view.cpp:7072-7075) | Prax's |
| help sheet | its own scroll keys and Escape (help sheet below) | none, except a finger on its close key |
| Disconnected card | plain Escape, `select_tab`, `open_terminal`, `close_terminal`, `close_tab`, `stop` (frame_host.cpp:2384-2404) | the strip only |
| lock card | plain Enter, plain Escape | the card |

### 1.7 Values every card uses

`window.star:917` passes `message_card` through; on an AI's tab `accounts.star:8-18` lays seven defaults under it,
then `config.json` wins (`appearance.update`). The window reads it in `readMessageCard` (window_app.cpp:327) over the C++
struct (window_app.h:138-150). A value out of range refuses the whole policy and the last good one stays.

| key | value | source | configurable |
|---|---|---|---|
| `message_card.fill` | "#303030" | config.json | configurable: `message_card.fill` |
| `message_card.ink` | "#ffffff" | config.json | configurable: `message_card.ink` |
| `message_card.radius` | 20 | config.json | configurable: `message_card.radius` (0 to 64) |
| `message_card.text_size` | 34 | config.json | configurable: `message_card.text_size` (12 to 72) |
| `message_card.backdrop_opacity` | 0.5 | config.json | configurable (0 to 1) |
| `message_card.email_ink` | "#477fba" | config.json | configurable |
| `message_card.email_weight` | 700 | config.json | configurable (100 to 900); also sets the Strong role's weight (view.cpp:8912) |
| `message_card.unselected_weight` | 400 | config.json | configurable (100 to 900); sets the Caption role's weight (view.cpp:8910) |
| `message_card.selector_width_em` | 16 | config.json | configurable (6 to 80) |
| `message_card.ask_width_em` | 40 | config.json | configurable (6 to 120) |
| `message_card.side_extension` | 20 | config.json | configurable (0 to 50, percent) |
| `message_card.vertical_extension` | 10 | config.json | configurable (0 to 50, percent) |
| `message_card.selected_fill` | "#86c5ff" | accounts.star:13 | configurable: `message_card.selected_fill` |
| `message_card.selected_ink` | "#ffffff" | accounts.star:14 | configurable |
| `message_card.selected_opacity` | 0.5 | config.json | configurable (0 to 1) |
| `message_card.selected_radius` | 8 | config.json | configurable (0 to 64) |
| `message_card.row_height` | 1.45 | accounts.star:10 | configurable (1 to 4, Body line heights) |
| `message_card.row_gap` | 0.15 | accounts.star:11 | configurable (0 to 4, Body line heights) |
| `message_card.heading_gap` | 0.8 | accounts.star:12 | configurable (0 to 4, Body line heights) |
| `ui_style.dialog_width` | 420 | config.json | configurable |
| `ui_style.dialog_inset` | 120 | config.json | configurable |
| `ui_style.dialog_margin` | 60 | config.json | configurable |
| `ui_style.selector_padding_lines` | 0.18 | config.json | configurable |
| `ui_style.focused_outline_width` | 2 | config.json | configurable |
| `ui_style.focused_outline_inset` | 4 | config.json | configurable |
| `transcript_style.modal_outline_width` | 3 | config.json | configurable |
| `transcript_style.modal_pulse_slowdown` | 5 | config.json | configurable |
| `ui_flags.mobile_top_dialogs` | true | config.json | configurable |
| `const:src/view.h:355:kPopupKinds` | disconnected, refusal, account_selector, sign_in, account_dialog, account_modal, secret, server, lock, dashboard_failed, connecting, terminal_problem, no_tabs, help | src/view.h:355 | not yet configurable (C++ at view.h:355) |
| `const:src/view.h:1038:kModalKinds` | help, secret, server, account_dialog, account_modal, account_selector | src/view.h:1038 | not yet configurable (C++ at view.h:1038) |

Merged, not yet live: #996 adds the kind "modal" to both lists.

### 1.8 Sounds every card uses

Slot names only (09 owns the values). In v1.0.19:

- `sounds.dialog`: the frame a selector card (any `account_items` card, the /select card, a picker) or a secret ask
  (ask card, vault pages) first shows (view.cpp:7560-7564). The server, accounts and /logout dialogs play none.
- `sounds.step`: a selector's lit row changes while it shows (view.cpp:1536-1540).
- `sounds.confirm`: a pick in a picker (view.cpp:1368), a pick in the signed-out card or account picker
  (frame_host.cpp:1558), a switch in the accounts dialog (view.cpp:7467).
- `sounds.cancel`: Escape out of any `kModalKinds` card, once, on the key (view.cpp:9603).

Owner's rule (AGENTS.md:90): "Escape out of any modal popup plays one sound, `sounds.cancel`, once, on the key itself".

Merged, not yet live: #996 adds `sounds.confirm` on the ask card's give, a vault name, the server dialog's Enter
(`modalCue`), and the slots `modal_open`, `session_close`, `session_menu_open`, `menu_open`, `menu_close`.

## 2. Cards

### 2.1 Disconnected and refusal card

**What it is.** One card in the middle of the whole window saying the server is lost (`ui_text.disconnected_label`), or,
for a wire-format refusal, that refusal's line in its place (`disconnectedCard`, view.cpp:8173). The tab under it is
dimmed; the strip stays clear and works. Owner (AGENTS.md:200, 2026-11-29): "Just put up "Disconnected" in the center of
each tab in a pop up." and later "Modal within the current tab. I can still switch to other tabs, cmd-t, cmd-w".

**When.** `kDisconnectedGraceMs` after a window that had heard its server finds it lost, over a dashboard's or an AI's
tab, never a terminal's (`disconnectedHolds`, view.h:1011). It goes in the frame the link is heard again.

```
 [ tab ][ tab ][ tab ]                           <- strip: clear, clickable
 .............................................
 ......  +=========================+  ........   <- dim: message_card.backdrop_opacity
 ......  ||    Disconnected       ||  ........   <- Display, centred, wrapped
 ......  +=========================+  ........
 .............................................
```

Size: as wide as its text, at most the window (max-width 100 percent), padding as 1.2. Corners `message_card.radius`.

**Keys inside.** None of its own. Plain Escape hides the overlay. `select_tab`, `open_terminal`, `close_terminal`,
`close_tab` and `stop` bindings run. Enter sends nothing and the prompt keeps its text; the prompt has no focus.

**States.** None: no hover, no press.

**Closes.** Only when the link is heard. **Sounds.** None.

**Edge cases.** A long refusal line wraps inside the card. No tabs at all: the refusal still shows.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/sync/disconnected.h:23:kDisconnectedGraceMs` | 1000 | src/sync/disconnected.h:23 | not yet configurable (C++ at sync/disconnected.h:23) |

### 2.2 Lock card

**What it is.** The only thing drawn while the window is locked: one card with a title and a message, no strip, tabs or
names (`lockScreen`, view.cpp:7122). Terminals keep running unseen; the dashboard is told it is hidden.

**When.** iOS, live: at launch, after going to the background or inactive, when the screen locks, and after
`lock_idle_minutes` without use (main_ios.cpp:22-26). macOS, Linux and Windows draw it only for the `--locked`
screenshot fixture (main.cpp:21, :247). Android has none. AGENTS.md: "The desktop client does not ask for a separate
nexus unlock."

```
 +=================================+
 ||          Locked                ||   <- ui_text.lock_title (Display)
 ||   Tap to unlock. (message)     ||   <- one of ui_text.lock_* (BodySmall)
 +=================================+
```

The card is a Prax button styled `Part::MessageCard` on a nexus layer, no dim, with the outline. Title
`ui_text.lock_title` or `lock_title_prompting`; message one of `ui_text.lock_sleep`, `lock_screen_lock`,
`lock_session_switch`, `lock_background`, `lock_idle`, `lock_failed`, `lock_cancelled`, `lock_unavailable`,
`lock_prompting`, filled with the `lock_again_*`, `lock_retry_*`, `lock_method_*` and `lock_detail` words
(client_lock.h:98-111). iOS uses the tap words, others the key words (`kLockInput`, client_lock.h:101-103).

**Keys inside.** `ui_keys.confirm` (press only): asks the system to unlock. `ui_keys.dismiss`: hides the overlay where
there is one (view.cpp:7162-7164). Only plain Enter and plain Escape reach it (frame_host.cpp:2290-2305).

**Pointer.** A click or tap on the card asks to unlock.

**States.** Prax's button press state (Undetermined). **Closes.** When the system grants. **Sounds.** None (`View::chirp`
is silent while locked, view.h).

| key | value | source | configurable |
|---|---|---|---|
| `lock_idle_minutes` | 10 | window.star:795 | configurable: `lock_idle_minutes` |
| `const:src/window_app.h:86:kLockIdleMinutesDefault` | 10 | src/window_app.h:86 | C++ fallback |
| `const:src/client_lock.h:101:kLockInput` | Tap on iOS, KeyOrClick elsewhere | src/client_lock.h:99-103 | not yet configurable (C++ at client_lock.h:101) |

### 2.3 Ask card

**What it is.** A full modal that asks for one value and nothing else: one centred line saying what to paste, and one
long pill-shaped field (`askCard`, view.cpp:6997). Owner (Glenn, 2026-12-03): "It could be just a simple wide rounded box
with one text and a big entry dialog.", "as soon as you paste the code in, the modal disappears".

**When.** While the link has a secret ask on page None or Write (`secretDialog`, view.cpp:6923): an AI's secret request,
a sign-in code the flow asks for, or `/secrets set NAME`. While it shows, the signed-out card and every selector go
(view.cpp:1567-1574).

```
 +======================================================+
 ||          rowan: Paste the code here                ||  <- askLine, Display, centred, wraps
 ||                                                    ||  <- message_card.heading_gap Body lines
 ||  (  ••••••••••••                                )  ||  <- pill: full width, ends round
 +======================================================+
   width: message_card.ask_width_em body ems, at most window - 2 x ui_style.dialog_margin
```

**Layout.** Prax's modal over the dim, centred (top on mobile). The card is the selector card without a face
(`selectorModalCard`, view.cpp:1472): `message_card.ask_width_em` × `ui_style.body_size` × k wide, at most the window
less `ui_style.dialog_margin` each side, padded `ui_style.bubble_padding_y` / `bubble_padding_x` all round, corners
`message_card.radius`, the outline. The line (`askLine`, view.cpp:9562) is the reason; else "account: what"; else
"what"; prefixed "asker: " when an asker is named. A sign-in code's reason is `ui_text.sign_in_code_hint`.

The field (`askPill`, view.cpp:7041): password kind (masked by Prax), focused, full width, height one Body line plus
`ui_style.bubble_padding_y`, corners half its height (a pill), fill `prompt_style.fill`, border `prompt_style.border`
at `ui_style.prompt_border_width`, text inset half its height at each end, `message_card.heading_gap` Body lines below
the line. No title bar, close box, asker line or reveal.

**Keys inside.** Typing goes to the field. `ui_keys.confirm` (press only): gives. Escape: cancels (`dismissModal`).

**Giving.** On Enter, or at once on a paste: the value is trimmed of spaces and of matched quote pairs, repeatedly
(`askValue`, view.cpp:9567). If anything is left it is submitted and the card is gone that frame; the answer goes on in
the background; a code the server turns down asks again. Empty: nothing happens.

**States.** The field is always focused. No hover state of its own.

**Closes.** Giving; Escape (`sounds.cancel`); a press outside (cancelled, no sound).

**Sounds.** `sounds.dialog` when it first shows. None on give. Merged, not yet live: #996 plays `sounds.confirm` on give.

**Edge cases.** A long reason wraps. A narrow window: the card shrinks to the window less the margins. On a phone it
stands at the top above the keyboard.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:9575:quote pairs` | "…", '…', \`…\`, “…”, ‘…’ | src/view.cpp:9575-9576 | not yet configurable (C++ at view.cpp:9575) |
| `const:src/view.cpp:7042:pill height` | Body line height + `ui_style.bubble_padding_y` | src/view.cpp:7042 | not yet configurable (C++ at view.cpp:7042) |

### 2.4 Vault pages

**What it is.** The account's vault of stored secrets, opened by `/secrets` (`secretDialog`, view.cpp:6923). The help
sheet does not list `/secrets` (window.star:94).

**When.** `/secrets` lists names; `/secrets NAME` shows one; `/secrets set NAME` is the ask card with the line
`ui_text.vault_enter_value`. A bad form: `ui_text.secrets_usage`. No vault: `ui_text.secrets_needs_account`.

```
 +------------------------------------------+
 | rowan: Secrets                      [x]  |   <- Prax title bar "account: what", close box
 |------------------------------------------|
 |  (reason, Body, muted)                   |
 |  [ GH_GATE_TOKEN ]                       |   <- Names: one Prax button per name
 |  [ OPENAI_KEY    ]                       |
 +------------------------------------------+
```

**Layout.** A Prax dialog over the dim, `ui_style.dialog_width` wide, with the outline. Title "account: what"
(`what` is the name or `ui_text.vault_title`). Pages: Waiting (title alone); Names (a Prax button per name, server
order, the selected one focused; none: `ui_text.vault_empty`); Read (a `ui_text.secret_reveal` button: while it is held
down the value shows, else the mask); Message (`ui_text.vault_failed`, `vault_unavailable` or `vault_save_failed`).

**Keys inside (Names).** `ui_keys.previous`, `ui_keys.next`: move, wrapping, press only (view.cpp:6968-6969).
`ui_keys.confirm`: open the selected name. Escape: close.

**Pointer.** A name opens it. The close box or a press outside closes. The reveal shows while pressed.

**States.** The selected name has Prax's focus look; hover and press are Prax's (Undetermined).

**Closes.** Escape, close box, press outside, the tab's AI binding changing, or a write saved.

**Sounds.** `sounds.dialog` first shown; `sounds.cancel` on Escape. None on a name. Merged, not yet live: #996 plays
`sounds.confirm` on a name.

**Edge cases.** Many names: the list grows; scrolling is Prax's (Undetermined). Read on a keyboard: no key reveals
(Disagreements).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:6984:secret mask` | "••••••••" | src/view.cpp:6984 | not yet configurable (C++ at view.cpp:6984) |

### 2.5 Server dialog (iOS, Android)

**What it is.** Asks which server to connect to (`serverDialog`, view.cpp:7584; `AskedServer`, main_ios.cpp:160,
main_android.cpp:463). Desktop clients never show it.

**When.** At launch when no `--server`, client config or kept server names one; and from the `ui_text.change_server`
button under the status line while a server is kept (view.cpp:8799).

```
 +------------------------------------------+   <- at the window's top on mobile
 | Server                              [x]  |
 |------------------------------------------|
 | Your login on the machine that runs ...  |   <- ui_text.server_description, Body, wraps
 | [ you@your-mac.your-tailnet.ts.net    ]  |   <- field, email kind, placeholder
 | (problem, BodySmall, notice tone)        |
 +------------------------------------------+
```

**Layout.** A Prax dialog titled `ui_text.server_title`, with the outline. The description in Body. One field, email
kind (an @ key, no auto capitals), focused, holding the kept server or what is typed, placeholder
`ui_text.server_placeholder`. Below it, the last Enter's problem in BodySmall, notice tone.

**Keys inside.** Typing clears the problem. `ui_keys.confirm` (press only): checks the address; a good one is kept and,
the first time, starts the link and closes; a change while linked is kept for the next launch; a bad one stays with its
reason. Escape: cancel.

**Closes.** Cancel (Escape, close box, press outside) closes only when a server is kept; with none it opens again next
frame.

**Sounds.** `sounds.cancel` on Escape. None on open or Enter. Merged, not yet live: #996 plays `sounds.confirm` on Enter.

**Edge cases.** A narrow phone: the placeholder may be cut by Prax without a mark. Merged, not yet live: #979 shortens
the description and cuts the placeholder with "…" to the field (`kFieldChrome` 2 × 11 + 2 × 11 + 4) and uses the small
field size.

### 2.6 /logout dialog

**What it is.** The question before signing the AI out of its account (`accountDialog`, view.cpp:7412-7426,
Dialog::Logout). It names the AI and the account's email.

**When.** Enter on a draft of `/logout` (window.star:1113-1115), with a server (view.cpp:5803-5807). The draft is
cleared. Without a server, a line `ui_text.connect_sign_out`.

```
 +---------------------------------------------+
 | Log out                                [x]  |   <- ui_text.sign_out_title
 |---------------------------------------------|
 | Sign Rowan out of a@b.com? This deletes ... |   <- ui_text.logout_confirmation, Body
 | Rowan will ask you to sign in.              |   <- ui_text.logout_needs_sign_in, BodySmall, muted
 |            [ Cancel ] [ Log out ]           |   <- Prax buttons, row, centred
 +---------------------------------------------+
```

**Layout.** A Prax dialog with the outline. Buttons: `ui_text.cancel` (default) then `ui_text.sign_out_title`
(primary), in a centred row.

**Keys inside.** Escape: closes, nothing changes. No nexus code binds Enter here; whether Enter or Tab reach the buttons
is Prax's (Undetermined; see Disagreements).

**Pointer.** Cancel closes. Log out signs the AI out; on failure the line under the transcript says
`ui_text.logout_failed`.

**Sounds.** `sounds.cancel` on Escape only.

Merged, not yet live: #996 replaces this dialog with the policy modal `logout` (section 2.11): a rounded card with the
question "Log out of {account}?" alone, no buttons, Enter yes, Escape no.

### 2.7 Accounts dialog (`/account`)

**What it is.** A Prax dialog listing the AI's signed-in accounts, the current one checked, then
`ui_text.sign_in_another` (`accountDialog`, view.cpp:7372; rows `accountMenuRows`, account_menu.h:59).

**When.** Enter or Command-Enter on a draft whose first word is `/account`; anything after it is ignored (window.star:1033-1035); the draft is
cleared. Refused off an AI's tab (`ui_text.open_ai_account`) or with no roster (`ui_text.account_switch_pending`,
`ui_text.connect_choose_account`).

```
 +------------------------------------------+
 | Account                             [x]  |   <- ui_text.account_title
 |------------------------------------------|
 | ✓ glenn@example.com                      |   <- Prax menu item, checked: current
 |   other@example.com                      |
 |   Log in to a new account…               |   <- ui_text.sign_in_another
 +------------------------------------------+
```

**Layout.** Rows `account_menu.row_height` tall (never under `kMinRowHeight`), Body, text cut with "…" to the lesser
of `account_menu.dialog_text_em` Body ems and the window less `ui_style.dialog_margin` each side (view.cpp:7447-7451).
None signed in: `ui_text.no_signed_in_account` alone.

**Keys inside.** Escape: closes. No nexus code moves or picks a row; Prax's menu keys are Undetermined (Disagreements).

**Pointer.** The sign-in row opens the /select card. Another account: switches. The current one: closes, no change.

**Closes.** A pick, Escape, close box, press outside, the tab changing, a secret ask.

**Sounds.** `sounds.confirm` on a switch (view.cpp:7467); `sounds.cancel` on Escape.

**Edge cases.** A long email: cut with "…". On an iPad or iPhone the card is narrower than `dialog_text_em` ems and the
cut can still run past the card. Merged, not yet live: #976 cuts to the card's inside (`kCardChrome` 2 × 11 + 2 × 8 +
12 + 6).

Merged, not yet live: #973 renames `/select` to `/account` (section 2.8 becomes `/account`'s card) and leaves this
dialog reachable only from the touch account menu's rows (07b).

### 2.8 Account selector family: signed-out card and /select card

**What it is.** One centred list card of the AI's accounts, drawn by `accountSelector` (view.cpp:1488). It appears in
three places: the signed-out card (the policy's `account_items` while the account needs sign-in), the /select card
(inside Prax's modal), and the model and effort pickers (07b). Owner (accounts.star:33, 2026-12-03): "it's the same as
\"/select\" innit".

**When.**
- Signed-out card: on an AI's tab whose account needs sign-in, while it has linked accounts and has not been
  dismissed for that account and tab (accounts.star:25-44). Requires `centered_account_menu`.
- Account picker: `account_picker_open` on a signed-in AI. No shipped key opens it (`account_picker_shortcuts` is {}).
- /select card (`account_modal`): Enter or Command-Enter on a draft of `/select` alone (window.star:1030-1032); the
  touch account menu's sign-in row; the accounts dialog's sign-in row. `/select <email or name>` switches with no card;
  a name matching none shows a line naming the accounts and keeps the draft (view.cpp:7942-7966).

```
          .  .  .  .  .  .  .  .  .  .  .         <- face: message_card.fill, radius message_card.radius,
       .  +==========================+   .            past the card by side/vertical_extension percent
       .  ||        Account         ||   .        <- heading (signed-out and /select only), Display
       .  ||                        ||   .        <- message_card.heading_gap
       .  ||  (  glenn@example.com )||   .        <- lit row: selected_fill at selected_opacity,
       .  ||     other@example.com  ||   .           radius selected_radius, Strong, selected_ink
       .  ||     third@example.com  ||   .        <- unlit: Caption at unselected_weight
       .  +==========================+   .        <- rows message_card.row_height, row_gap apart
          .  .  .  .  .  .  .  .  .  .  .
   width: message_card.selector_width_em body ems
```

**Layout.** The card (`Part::SelectorCard`, view.cpp:417-430) is `message_card.selector_width_em` ×
`ui_style.body_size` × k wide, at most the layer's width ÷ (1 + 2 × `side_extension` / 100), padded
`ui_style.bubble_padding_y` top and bottom and `ui_style.selector_padding_lines` × `ui_style.line_pitch` at the sides.
Its face (`Part::SelectorBackground`, view.cpp:409-416) is a box behind it reaching `side_extension` percent past each
side and `vertical_extension` percent past top and bottom, filled `message_card.fill`, corners `message_card.radius`; the
outline is on the face. In the popup layer its height is capped at (window height less twice the strip) ÷ (1 + 2 ×
`vertical_extension` / 100), so the strip stays clear (view.cpp:1494-1504). The signed-out card is dimmed behind; the
/select card stands in Prax's modal (`selectorModalCard` with face, view.cpp:1472).

Rows (view.cpp:1514-1561): a heading item (no action) is Display, centred, inverse. Each account row is a Prax ghost
button, `message_card.row_height` Body line heights tall, stretched across, `message_card.heading_gap` lines below a
heading else `message_card.row_gap` lines apart, its label (the account's label, accounts.star:40) centred.

**States.** Unlit: Caption role at `message_card.unselected_weight`, inverse tone. Lit (the highlighted account): Strong
role at `message_card.email_weight`, fill `message_card.selected_fill` at `message_card.selected_opacity` with a
highlight pulse (motion: 08), corners `message_card.selected_radius`, text `message_card.selected_ink`, Prax focus.
Hover and press on unlit rows are Prax's ghost-button states (Undetermined). The lit row moves only by keys.

**Keys inside** (`account_picker_keys`, accounts.star:63-64; window.star:902-903):

| key | action |
|---|---|
| ArrowUp | light the previous account, wrapping |
| ArrowDown | light the next account, wrapping |
| Enter | pick the lit account |
| Escape | dismiss (signed-out card: dismissed for that account and tab) |

The /select card instead moves with `ui_keys.previous` and `ui_keys.next` (press only, wrapping;
frame_host.cpp:2567-2586); its Enter is Prax's activation of the focused (lit) row (Undetermined); Escape closes. On a
dismissed signed-out card, Enter on a draft that is not a nexus command brings it back (`reveal`, accounts.star:65-66).

**Picking.** With `sign_in_on_select` every row is `sign_in:`: the account is signed in first if needed, then the
conversation switches (frame_host.cpp:1556-1566). Off, rows other than the current one are `select:` (switch only).
The /select card's rows are `login:` (view.cpp:1376-1378): signed in first if needed, then switched.

**Pointer.** A click or tap on a row picks it. A press elsewhere below the strip is swallowed; the card does not close
(frame_host.cpp:2614-2617). The strip under it still works.

**Closes.** A pick; Escape; the tab leaving the front; a secret ask. Never a press outside.

**Sounds.** `sounds.dialog` first shown; `sounds.step` on each lit change; `sounds.confirm` on a signed-out card or
picker pick; none on a /select card pick (Disagreements); `sounds.cancel` on Escape.

**Edge cases.**
- No accounts: the signed-out card does not show (accounts.star:28); the /select card shows `ui_text.no_linked_accounts`
  under its heading.
- Many accounts: the card's height is capped; scrolling inside it is Prax's (Undetermined).
- Long emails: the label is not cut by nexus; it wraps or clips as Prax does (Undetermined).
- Narrow or phone: the card shrinks with the window; on a phone with no keyboard a tap outside does nothing, so the
  only way out is a pick. Merged, not yet live: #975 makes a finger's tap outside (moved at most `kTapSlop` 10) close a
  selector as Escape does.

| key | value | source | configurable |
|---|---|---|---|
| `centered_account_menu` | true | config.json | configurable: `centered_account_menu` |
| `sign_in_on_select` | true | config.json | configurable: `sign_in_on_select` |
| `account_picker_keys` | {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"} | window.star:902, accounts.star:63 | configurable: `account_picker_keys` |
| `account_picker_shortcuts` | {} | config.json | configurable |

Merged, not yet live: #973 renames the command and its card to `/account` (help row "Switch account").

### 2.9 Sign-in card (not drawn in vanilla)

**What it is.** The selected account's sign-in action as one card (`accountPanel`, view.cpp:1567-1601): a title
`ui_text.sign_in_action` with `{account}` (Display), the email in `message_card.email_ink` (Display), and
`ui_text.sign_in_hint` (BodySmall).

**When.** Only when the policy sends no `account_items` and names a sign-in account. With `centered_account_menu` true
(shipped) `accounts.star` always sends `account_items` on an AI's tab, so vanilla never draws it. Configurable:
`centered_account_menu` false brings it back.

**Layout.** A room above the prompt (`Part::ActionRow`, `ui_style.action_width` percent) and the card on its own layer,
no dim, the outline. While focused or hovered it is `Part::FocusedCard`: an outline in `message_card.ink`,
`ui_style.focused_outline_width` wide, inset `ui_style.focused_outline_inset`.

**Keys.** Enter in the prompt opens sign-in and keeps the draft. Escape does not close it (not a modal kind). **Pointer.**
A click opens sign-in. **Sounds.** None.

### 2.10 Limit offer

**What it is.** The choice offered when the subscription runs out mid-request: switch to another account, or drop to a
lower model (`limitPanel`, view.cpp:1208; words window.star:870-895, owned by 02). It is not centred, not dimmed, and
has no outline: a caption bubble (04) where the prompt would stand.

**When.** On an AI's tab while the server offers a choice for the shown session and none waits. The panels become the
transcript and this card; no prompt is drawn.

```
 transcript ...
 ( Out of Fable. Switch to another account or drop to Opus?      )   <- Part::CaptionBubble, Body, wraps
 ( [ Switch to b@c.com  ⇧⌘A ]  [ Use Opus  ⇧⌘O ]                  )   <- Prax default buttons
```

**Keys.** `limit_choice_keys.account` and `limit_choice_keys.model`, bound while the account picker is not open. Escape
is not the card's (it hides the overlay).

**Pointer.** A button resolves the offer; the card goes that frame (owner, 2026-12-03, window.star:866-867: "There
should not be things where we sit and wait for a RTT before closing a dialog on some input."). No buttons while not
connected or while a choice waits.

**States.** Buttons are Prax's default buttons (hover and press Undetermined). **Sounds.** None from the card.

| key | value | source | configurable |
|---|---|---|---|
| `limit_choice_keys.account` | "Command+Shift+A" | window.star:888 | configurable: `limit_choice_keys.account` |
| `limit_choice_keys.model` | "Command+Shift+O" | window.star:893 | configurable: `limit_choice_keys.model` |

### 2.11 Policy modal (merged, not yet live)

Not in v1.0.19. Merged by #944 (Command-W asks) and #996 (one rounded modal from Starlark). It needs #996's C++
(`modalCard`), so it cannot be live by hot reload.

What main adds: one generic card declared in `window.star` `_modals` over `_MODAL_DEFAULTS` and drawn by `modalCard`.
Owner (Glenn, 2026-12-04): "All modals should be one thing, with configuration passed in from starlark", "no rounded
yes/no buttons", "just the question.", "enter/esc are implicit." The card is the selector card without a face,
`message_card.selector_width_em` wide, title in Display centred (`title_align`), lines in Body, no buttons unless
declared. Plain Enter (press only) answers yes; Escape or a press outside answers no. Shipped declarations:
`archive_session` ("Archive session?", Command-W on an AI tab whose AI has two live sessions or more and whose session
is not clean; plays `sounds.modal_open` on show and `sounds.session_close` on yes) and `logout` (`ui_text.sign_out_title`
+ " of {account}?"). Configurable: `modals` by id; `ui_flags.archive_clean_session_without_asking` (true).

### 2.12 Help sheet

**What it is.** A card over the darkened whole window listing the commands and keys, grouped in columns (`helpSheet`,
view.cpp:8563; data `_help_sheet`, window.star:569; read by `readHelpSheet`, help_sheet.cpp:120). Owner (Glenn,
2026-12-01): "I suggest a full screen popup over the whole page, with cancel on ESC to leave it."; (2026-12-02) "fully
model. nothing until you esc."

**When.** A `help_keys` chord from any tab (also over a signed-out card), or `/help` with anything after it. If the policy
gives no sheet, the line under the transcript is `ui_text.help_failed` with `ui_text.help_missing`.

```
 ##################################################################   <- whole window dimmed at help.dim
 ##  +==========================================================+  ##
 ##  || nexus v1.0.19                          [esc] Close     ||  ##   <- title left, close box right
 ##  || Type to talk to this tab's AI: ↩ queues, ⌘↩ sends.     ||  ##   <- intro, help.colors.intro
 ##  ||                                                        ||  ##
 ##  || Essentials        Prompt              Conversation     ||  ##   <- group headings, help.colors.heading
 ##  || [⌘`]  Show nexus  [↩]  Add to queue  [/clear] Clear    ||  ##   <- key pills, then description
 ##  || [esc] Back out    [⌘↩] Send queue    ...               ||  ##
 ##  || AI                Tabs                Model and account||  ##
 ##  || ...               ...                 ...              ||  ##
 ##  +==========================================================+  ##
 ##################################################################
```

**Layout.**
- A layer over the whole window, strip included, black at `help.dim`, taking every input (view.cpp:8571-8579).
- The card: its columns' width plus a margin each side, at most the window less a margin each side, and at most the
  window's height less two margins; fill `help.colors.background`; corners `message_card.radius`; the outline; it
  scrolls inside with no scrollbar (view.cpp:8584-8603).
- Header row: the title at the left, the close box at the right. The title is `help.version_format` with the running
  version, or `help.title` when the version is unknown or the format is "" (window.star:628-630). Owner (2026-12-03):
  "It should be in the top left mate". The close box: the dismiss key's label as a pill, then `help.close_text`, gap
  `pill_gap` × 1.5 ems.
- The intro, `intro_gap` ems above the groups. Unless `help.intro` is set, it names the keys that send
  (window.star:607-617; words: 02).
- Sections side by side or stacked. A titled section has a heading over a 1 px rule in `help.colors.rule`. The shipped
  one section has no title: no heading, no rule.
- Each group: a heading in `help.colors.heading`; then rows: keys as pills (fill `help.colors.key_fill`, text
  `help.colors.key` at `key_weight`, corners `pill_radius` ems, padding `pill_padding_x` by `pill_padding_y` ems,
  `pill_gap` apart, wrapping inside the key column), `key_gap`, then the description in `help.colors.text`.
- A bottom-right version line is drawn only when the sheet's `version` is non-empty; the policy sends ""
  (window.star:634), so the version is in the title.

**Sizes.** Layout points at the reference window × the window's scale (min of width ÷ `reference_width` and height ÷
`reference_height`, clamped to `min_scale`..`max_scale`) × k (`helpType`, help_sheet.cpp:275). Other lengths are ems of
`text_size`. The margin is `margin` ems, at most max(16, 6 percent of the window's width) (help_sheet.cpp:381).

**Columns** (`planHelp`, help_sheet.cpp:375). As many as fit the window less four margins, up to `max_columns`. A
column is as wide as its widest group needs. A group's key column is its widest key cell, unless that is more than 1.2
× the cell nine rows in ten fit, when the rare wide keys wrap (help_sheet.cpp:298-305). Groups keep their order and are
cut into columns to make the tallest as short as possible (`partition`, help_sheet.cpp:312). With one column, or more
sections than columns, sections stack and key columns are capped at 0.55 of the column (help_sheet.cpp:437). While the
plan is taller than the window less two margins the type shrinks, up to four tries, each by room ÷ height × 0.995,
never below `min_scale` of the reference type (view.cpp:8277-8286); past that the card scrolls.

**Banner.** Off (`help.banner`). On: the image carried in the program replaces the title, sized and faded by the
`banner_*` values (`helpBanner`, help_sheet.cpp:346), the close box over its top right.

**Rows.** Generated from the live bindings (window.star:105-135 commands, :438-555 keys): one row per command in
`_COMMAND_HELP`, one per key idea bound now, rows in `help.unlisted` removed, then sorted into `help.groups` in item
order; empty groups dropped; leftovers form a last group `help.more_title` (none in the shipped sheet). Key labels:
Mac symbols on macOS and iPad, PC words joined by "+" on Linux and Windows (`_pc_keys`, window.star:274). Words: 02.

**Keys inside** (`helpInput`, view.cpp:9645). Only `ui_keys.dismiss` (Escape if unset) closes, through `dismissModal`.
The help key does not close it.

| key | action |
|---|---|
| Escape (`ui_keys.dismiss`) | close |
| ArrowUp / ArrowDown | scroll one line (a row line plus `row_gap`) |
| PageUp / PageDown, Space / Shift+Space | scroll a page (the viewport less a line) |
| Home / End, Command+ArrowUp / Command+ArrowDown | scroll to the top / bottom |
| wheel, trackpad | scroll |
| anything else | nothing |

**Pointer.** A mouse click does nothing, on the close box too. On a touch screen with no hardware keyboard, a finger
lifted on the close box where it went down is Escape.

**States.** The close box has no hover or press look. **Sounds.** None on open; `sounds.cancel` on close.

**Edge cases.** Narrow window: one column, stacked; a phone shows the same sheet. A very tall sheet: the type shrinks,
then the card scrolls. A long description wraps inside its column.

| key | value | source | configurable |
|---|---|---|---|
| `help_keys` | ["Command+Shift+?", "Command+Shift+/"] | window.star:239 | configurable: `help_keys` |
| `help.title` | (value in 02-words-b.md) | window.star:371 | configurable: `help.title` |
| `help.intro` | (value in 02-words-b.md) | window.star:372 | configurable |
| `help.close_text` | (value in 02-words-b.md) | window.star:373 | configurable |
| `help.version_format` | (value in 02-words-b.md) | window.star:376 | configurable |
| `help.more_title` | (value in 02-words-b.md) | window.star:377 | configurable |
| `help.banner` | False | window.star:381 | configurable |
| `help.dim` | 0.5 | window.star:384 | configurable |
| `help.sections` | [{"id": "all", "title": ""}] | window.star:302 | configurable |
| `help.groups` | Essentials, AI, Sound, Prompt, Tabs, Conversation, Model and account (items as listed) | window.star:311-327 | configurable |
| `help.unlisted` | picker, complete, limit_account, limit_model, scroll_page, scroll_top, scroll_bottom, find_open, find_next, find_previous, find_bar_step, find_bar_close, select_edge, word_move, word_delete, line_move, clipboard, remove_attachment, zoom_in, zoom_out, hide_app, select_message, quote_selected, copy_message, /help, /restart, /close, /quit | window.star:562-567 | configurable |
| `help.layout.reference_width`, `reference_height` | 1728, 1117 | window.star:338 | configurable |
| `help.layout.min_scale`, `max_scale` | 0.8, 1.5 | window.star:338 | configurable |
| `help.layout.title_size`, `intro_size`, `section_size`, `heading_size`, `key_size`, `text_size` | 26, 20, 23, 20, 20, 20 | window.star:339 | configurable |
| `help.layout.title_weight`, `section_weight`, `heading_weight`, `key_weight`, `text_weight` | 700, 700, 700, 600, 400 | window.star:340 | configurable |
| `help.layout.line_height`, `row_gap`, `heading_gap`, `group_gap`, `section_gap` | 1.35, 0.25, 0.35, 1.0, 0.5 | window.star:341 | configurable |
| `help.layout.intro_gap`, `margin`, `column_gap`, `key_gap`, `max_columns` | 1.1, 1.3, 2.0, 0.8, 3 | window.star:342 | configurable |
| `help.layout.pill_padding_x`, `pill_padding_y`, `pill_radius`, `pill_gap` | 0.42, 0.08, 0.32, 0.35 | window.star:343 | configurable |
| `help.layout.banner_max_height`, `banner_min_height`, `banner_word_left`, `banner_word_right` | 0.2, 5, 0.031, 0.37 | window.star:347 | configurable |
| `help.layout.banner_keep`, `banner_fade_left`, `banner_fade_right`, `banner_fade_top` | 0.1, 0.025, 0.16, 0.14 | window.star:348 | configurable |
| `help.layout.banner_fade_bottom`, `banner_gap` | 0.38, 0.5 | window.star:349 | configurable |
| `help.colors.background` | "oklch(0.155 0.009 255)" | window.star:355 | configurable |
| `help.colors.title` | "oklch(0.97 0 0)" | window.star:356 | configurable |
| `help.colors.intro` | "oklch(0.82 0.004 255)" | window.star:357 | configurable |
| `help.colors.section` | "oklch(0.97 0 0)" | window.star:358 | configurable |
| `help.colors.heading` | "oklch(0.80 0.105 244)" | window.star:359 | configurable |
| `help.colors.key` | "oklch(0.985 0 0)" | window.star:360 | configurable |
| `help.colors.key_fill` | "oklch(0.30 0.008 255)" | window.star:361 | configurable |
| `help.colors.text` | "oklch(0.74 0.006 255)" | window.star:362 | configurable |
| `help.colors.rule` | "oklch(0.32 0.008 255)" | window.star:363 | configurable |
| `const:src/help_sheet.cpp:303:key column percentile` | 0.9 | src/help_sheet.cpp:303 | not yet configurable |
| `const:src/help_sheet.cpp:304:key column allowance` | 1.2 | src/help_sheet.cpp:304 | not yet configurable |
| `const:src/help_sheet.cpp:381:margin cap` | max(16, 0.06 × window width) | src/help_sheet.cpp:381 | not yet configurable |
| `const:src/help_sheet.cpp:437:stacked key column cap` | 0.55 | src/help_sheet.cpp:437 | not yet configurable |
| `const:src/view.cpp:8280:fit tries` | 4, each × room ÷ height × 0.995 | src/view.cpp:8280-8285 | not yet configurable |
| `const:src/view.cpp:8438:section rule` | 1 px | src/view.cpp:8438 | not yet configurable |
| `const:src/view.cpp:8638:close box gap` | `pill_gap` × 1.5 ems | src/view.cpp:8638 | not yet configurable |
| `const:src/view.cpp:8664:version line size` | 0.8 × text size | src/view.cpp:8664 | not yet configurable |

Merged after v1.0.19; may be live by client hot reload (cannot tell): the help rows `/account <email>` (for `/select`),
`/name <words>`, `prompt_history`, `session_step`, `session_archive`; `scroll_top` and `scroll_bottom` listed again
(Command-Option-Up/Down); `/account` taken off `_UNLISTED_COMMANDS` (#973, #942, #996 and the prompt-history change).

## 3. Per platform (cards)

| card | macOS | Linux | Windows | iOS | Android |
|---|---|---|---|---|---|
| Prax dialogs placed | centred | centred | centred | top | top |
| lock card | `--locked` fixture only | fixture only | fixture only | live, tap words | none |
| server dialog | none | none | none | no server named | no server named |
| help key names | Mac | PC | PC | Mac | Mac |
| help close by finger | no | no | no | no hardware keyboard | no hardware keyboard |
| finger tap outside a selector | swallowed | swallowed | swallowed | swallowed | swallowed |

## 4. Disagreements

Keyboard first (Glenn, 2026-12-05: "Everything being keyboard navigable FIRST"):

1. Vault Read page: the value shows only while the `ui_text.secret_reveal` button is held by a pointer; no key reveals it
   (view.cpp:6981-6985).
2. /logout dialog: no nexus key confirms it; Enter is not bound (view.cpp:7412-7426, frame_host.cpp:2587-2588). Whether
   Prax's focus reaches its buttons is Undetermined.
3. Accounts dialog (`/account`): no nexus key moves or picks a row (view.cpp:7444-7462, frame_host.cpp:2587-2588);
   Prax's menu keys Undetermined.
4. `ui_text.change_server` button under the status line (iOS, Android): pointer only (view.cpp:8799).

No square edges (Glenn, 2026-12-05: "No square edges."; 2026-12-04: "Always rounded rectangle dialog. not square."):

5. Prax dialogs are drawn square in v1.0.19: the vault pages (view.cpp:6948), the accounts and /logout dialogs
   (view.cpp:7395-7396), the server dialog (view.cpp:7601); with them their title bars, close boxes, Prax buttons and
   fields. Evidence: commit 21ec30c5 (#996): "Prax's dialog draws everything square". Fixed on main by #996.
6. The modal outline on those dialogs copies the square corners (view.cpp:1435), so the ring is square too.

Owner's newest rulings against live code:

7. /logout dialog has two buttons (Cancel, Log out) (view.cpp:7417-7419) vs Glenn, 2026-12-04: "no rounded yes/no
   buttons", "just the question.", "enter/esc are implicit." (fixed on main, #996).
8. The command is `/select` and `/account` opens the signed-in accounts dialog (window.star:76, :1030-1035) vs Glenn,
   2026-12-04: "change \"/switch\" to \"/account\" which is a much better name" (fixed on main, #973).
9. Disconnected card: AGENTS.md:200 "one still card … It never blinks" and the comment at view.cpp:8170 ("Still: no
   pulse, no motion, nothing that asks for another frame") vs `modalOutline(card)` (view.cpp:8175), which pulses and
   asks for frames while `transcript_style.idle_animations` is true and reduced motion is off.
10. Sign-in card: AGENTS.md:249 "a centered opaque rounded white card" vs `message_card.fill` "#303030" and
    `message_card.ink` "#ffffff"; and with `centered_account_menu` true the card is never drawn.
11. /select card pick plays no `sounds.confirm` (view.cpp:1376-1378, frame_host.cpp startLogin) while every other
    selector pick does (view.cpp:1368, frame_host.cpp:1558).
12. Help close keys: the comment at frame_host.cpp:2557-2559 ("Escape and the help keys close it") vs `helpInput`, where
    only `ui_keys.dismiss` closes (view.cpp:9661-9670).
13. Lock keys: `lockScreen` acts on `ui_keys.confirm` and `ui_keys.dismiss` (view.cpp:7162-7164) but `lockScreenTakes`
    lets only plain Enter and plain Escape through (frame_host.cpp:2299-2301): a rebinding never reaches it.

Copies of a value:

14. `message_card.fill`: "#303030" (config.json; window.star:917 fallback agrees) vs 0xffffff at window_app.h:139.
15. `message_card.ink`: "#ffffff" (config.json, window.star:917) vs 0 at window_app.h:140.
16. `message_card.side_extension`: 20 (config.json, accounts.star:9) vs 0 at window_app.h:145.
17. `centered_account_menu`: true (config.json) vs False at window.star:919 and false at window_app.h (`centeredAccounts`).
    The shipped policy supplies true.
18. `sign_in_on_select`: true (config.json) vs False at window.star:920 and accounts.star:29, false at window_app.h:319.
    The shipped policy supplies true.
19. Help layout, `window.star:_HELP_LAYOUT` (window.star:337-350, shipped) vs C++ fallback help_sheet.h:49-53:
    title_size 26 vs 36, intro_size 20 vs 22, section_size 23 vs 27, line_height 1.35 vs 1.4, row_gap 0.25 vs 0.45,
    heading_gap 0.35 vs 0.55, group_gap 1.0 vs 1.6, section_gap 0.5 vs 0.9, intro_gap 1.1 vs 2.2, margin 1.3 vs 2.0,
    column_gap 2.0 vs 2.6, key_gap 0.8 vs 1.1, max_columns 3 vs 4.
20. Help colours, window.star:354-364 (OKLCH, shipped) vs help_sheet.h:65-67 (sRGB fallback): background, title, intro,
    section, heading, key_fill and rule differ.

## 5. Merged, not yet live

Inline notes above: 1.2 (#996 rounding), 1.7 (#996 kind "modal"), 1.8 (#996 sounds), 2.3 (#996 give cue), 2.4 (#996
name cue), 2.5 (#979, #996), 2.6 (#996 logout modal), 2.7 (#976, #973), 2.8 (#975, #973), 2.11 (#944, #996 policy
modal), 2.12 (help rows). Command-L is "Load" (load a session; PR #986, in progress, unmerged): no card in v1.0.19 or
main.

## 6. Not yet configurable

- Popup kinds and modal kinds lists (view.h:355, view.h:1038).
- Escape order of modals (view.cpp:9589-9596).
- Card padding by the bubble padding, Display role choice for titles (view.cpp:417-425; Display at view.cpp:1518, 1586, 7154, 8176).
- Popup layer placement and dim reaching from the strip down (view.cpp:8081-8127).
- Modal outline's colour source, the caret lamp (view.cpp:1407-1415).
- `kDisconnectedGraceMs` (sync/disconnected.h:23).
- Disconnected card's pass-through keys (frame_host.cpp:2384-2404).
- Lock input form by platform (client_lock.h:101-103); lock's accepted keys plain Enter and Escape (frame_host.cpp:2290-2305).
- Ask card: quote pairs stripped (view.cpp:9575-9576), pill height and radius (view.cpp:7042-7062), paste gives at once
  (view.cpp:7030-7036), what the line says (view.cpp:9562-9565).
- Vault mask "••••••••" (view.cpp:6984); vault keys wrap (view.cpp:6968-6969).
- Server dialog field kind and layout (view.cpp:7614-7632).
- /logout dialog buttons and their order (view.cpp:7417-7419).
- Accounts dialog row cut width (view.cpp:7447-7451).
- Selector card face, width cap and height cap (view.cpp:409-430, 1494-1504); unlit row role Caption, lit row role
  Strong (view.cpp:1531).
- /select card keys `ui_keys.previous`/`next` wrapping (frame_host.cpp:2567-2586).
- Selector outside presses swallowed (frame_host.cpp:2611-2619).
- Limit offer placement in the footer and its button order (view.cpp:1208-1228).
- Help sheet: key column percentile and allowance (help_sheet.cpp:303-304), margin cap (help_sheet.cpp:381), stacked cap
  (help_sheet.cpp:437), fit tries (view.cpp:8280-8285), section rule width (view.cpp:8438), close box gap
  (view.cpp:8638), version line size (view.cpp:8664), help scroll keys (view.cpp:9672-9678), mouse click doing nothing
  (view.cpp:9686-9712).

## 7. Undetermined

- Prax's own corner radii, hover and press looks for its dialogs, buttons, ghost buttons, fields and menu items. Prax is
  fetched at build (CMakeLists.txt:112-150), not in the repository. view.cpp:1761 says Prax draws its text area "with a
  square frame (3 px corners)"; commit 21ec30c5 says "Prax's dialog draws everything square".
- Whether Prax's modal cover reaches over the strip (view.cpp:1454-1465 dims it; its extent is Prax's).
- Whether a mouse press outside a Prax dialog closes it (comments say "a press outside", view.cpp:6955; Prax decides).
- How Enter picks the /select card's lit row: Prax's activation of the focused row (view.cpp:1556-1559); no window
  binding runs while an account dialog is up (frame_host.cpp:2587-2588).
- Whether Enter or Tab reach the /logout dialog's buttons, and whether arrows move in the accounts dialog's Prax menu.
- Whether a long account label in a selector row wraps or clips (Prax label in a ghost button, view.cpp:1531).
- Scrolling inside a selector card taller than its cap, and inside a long vault name list (Prax).
- Whether main's `window.star`, if hot reloaded into the v1.0.19 client, is accepted: it binds `step_session` and
  `archive_session`, which v1.0.19's reader does not know (window_app.cpp:68-80), and an unknown command refuses the
  window answer (window_app.cpp:1047). Whether the `help` event is refused with it was not traced.
