# 04 Cards, menus and bars (types T4, T5, T6)

This part covers every popup of the catalogue's section 4: cards (T4, a centred card over the dimmed window), menus (T5,
a list dropped from a control, or a centred picker) and bars (T6, a row of a field, a count and buttons, or of key
caps). For each: what it is, when it opens, its look, its rows in order, the keys it answers while open, what clicks
and taps do, what closes it, and which sound slot plays.

Owned elsewhere and named here by key only: the words (every `ui_text.*` value, and literal words in `window.star` and
the C++); the global key map (`ui_keys.*`, `window_keys`, `help_keys`, `model_effort_keys`, `find_keys`,
`hide_mode_keys`); the sound values (`sounds.*`; this part names the slot); text roles and sizes; the prompt's look
(`prompt_style.*`); cursor colours; the caret pulse; the whole-window lone lines (`connecting`, `dashboard_failed`,
`terminal_problem`, `no_tabs`).

Paths: `view.cpp` is `src/view.cpp`, `frame_host.cpp` is `src/frame_host.cpp`, `window.star` is
`policy/rules/client/window.star`, `accounts.star` is `policy/rules/client/accounts.star`.

## 1. Values

Every value this part uses is in these tables. Later sections name the key only.

### 1.1 The message card

`window.star:1004` passes `message_card` through. On an AI's tab `accounts.star:8-18` lays five defaults of its own under
it (`appearance.update(window["message_card"])`: a `config.json` key wins). The window reads it with `readMessageCard`
(`src/window_app.cpp:421`), starting from the C++ struct (`src/window_app.h:175-187`), whose five matching fields equal
the `accounts.star` values, so other tabs get the same.

| key | value | source |
|---|---|---|
| `message_card.ask_width_em` | 40 | config.json |
| `message_card.backdrop_opacity` | 0.5 | config.json |
| `message_card.email_ink` | "#477fba" | config.json |
| `message_card.email_weight` | 700 | config.json |
| `message_card.fill` | "#303030" | config.json |
| `message_card.ink` | "#ffffff" | config.json |
| `message_card.radius` | 20 | config.json |
| `message_card.selected_opacity` | 0.5 | config.json |
| `message_card.selected_radius` | 8 | config.json |
| `message_card.selector_width_em` | 16 | config.json |
| `message_card.side_extension` | 20 | config.json |
| `message_card.text_size` | 34 | config.json |
| `message_card.unselected_weight` | 400 | config.json |
| `message_card.vertical_extension` | 10 | config.json |
| `accounts.star:appearance[row_height]` | 1.45 | accounts.star:10 |
| `accounts.star:appearance[row_gap]` | 0.15 | accounts.star:11 |
| `accounts.star:appearance[heading_gap]` | 0.8 | accounts.star:12 |
| `accounts.star:appearance[selected_fill]` | "#86c5ff" | accounts.star:13 |
| `accounts.star:appearance[selected_ink]` | "#ffffff" | accounts.star:14 |
| `const:src/window_app.cpp:428:text_size range` | 12 to 72 | src/window_app.cpp:428 |
| `const:src/window_app.cpp:429:selector_width_em range` | 6 to 80 | src/window_app.cpp:429 |
| `const:src/window_app.cpp:430:ask_width_em range` | 6 to 120 | src/window_app.cpp:430 |
| `const:src/window_app.cpp:443:radius range` | 0 to 64 | src/window_app.cpp:443 |

Configurable: each `accounts.star` key as `message_card.<name>`. Units: `*_width_em` in body-font ems; `row_height`,
`row_gap` and `heading_gap` in Body line heights; `side_extension` and `vertical_extension` in percent of the card by
which its painted face reaches past its box. A value out of range refuses the policy (the last good one stays).

### 1.2 Placement, dims and outline

| key | value | source |
|---|---|---|
| `ui_style.dialog_width` | 420 | config.json |
| `ui_style.dialog_inset` | 120 | config.json |
| `ui_style.dialog_margin` | 60 | config.json |
| `ui_style.selector_padding_lines` | 0.18 | config.json |
| `ui_style.focused_outline_width` | 2 | config.json |
| `ui_style.focused_outline_inset` | 4 | config.json |
| `transcript_style.modal_outline_width` | 3 | config.json |
| `transcript_style.modal_pulse_slowdown` | 5 | config.json |
| `ui_flags.mobile_top_dialogs` | true | config.json |
| `centered_account_menu` | true | config.json |
| `sign_in_on_select` | true | config.json |
| `const:src/frame_host.cpp:2821:kTapSlop` | 10 | src/frame_host.cpp:2821 |
| `const:src/sync/disconnected.h:23:kDisconnectedGraceMs` | 1000 | src/sync/disconnected.h:23 |

### 1.3 Policy modals

| key | value | source |
|---|---|---|
| `window.star:_MODAL_DEFAULTS[lines]` | [] | window.star:247 |
| `window.star:_MODAL_DEFAULTS[fields]` | [] | window.star:248 |
| `window.star:_MODAL_DEFAULTS[buttons]` | [] | window.star:249 |
| `window.star:_MODAL_DEFAULTS[own_cue]` | False | window.star:250 |
| `window.star:_MODAL_DEFAULTS[cancel_cue]` | True | window.star:251 |
| `window.star:_MODAL_DEFAULTS[open_cue]` | False | window.star:252 |
| `window.star:_MODAL_DEFAULTS[title_align]` | "center" | window.star:254 |
| `window.star:_modals[archive_session]` | {"title": "Archive session?", "action": "archive_session", "own_cue": True, "open_cue": True} | window.star:265 |
| `window.star:_modals[logout]` | {"title": sign_out + " of {account}?", "action": "logout"}, sign_out = `ui_text.sign_out_title` | window.star:267 |
| `window_app.h:kModalActions` | {"archive_session", "logout"} | src/window_app.h:72 |
| `const:src/window_app.cpp:224:most modals` | 32 | src/window_app.cpp:224 |
| `const:src/window_app.cpp:238:title bytes` | 1 to 256, one line | src/window_app.cpp:238 |
| `const:src/window_app.cpp:240:most lines` | 4 | src/window_app.cpp:240 |
| `const:src/window_app.cpp:244:line bytes` | 1 to 1024 | src/window_app.cpp:244 |
| `const:src/window_app.cpp:252:most buttons` | 4, at most one "yes" and one "no" | src/window_app.cpp:252 |
| `const:src/window_app.cpp:259:button label bytes` | 1 to 64, one line | src/window_app.cpp:259 |

Configurable: `modals`, by id, merged over the declarations (`window.star:269-272`).

### 1.4 Menus

| key | value | source |
|---|---|---|
| `account_menu.dialog_text_em` | 16 | config.json |
| `account_menu.fill` | "#2a2a2a" | config.json |
| `account_menu.gap` | 4 | config.json |
| `account_menu.hover_fill` | "#86c5ff" | config.json |
| `account_menu.hover_opacity` | 0.5 | config.json |
| `account_menu.ink` | "#ffffff" | config.json |
| `account_menu.mark` | "✓" | config.json |
| `account_menu.mark_ink` | "#86c5ff" | config.json |
| `account_menu.max_width_em` | 22 | config.json |
| `account_menu.padding_x` | 14 | config.json |
| `account_menu.radius` | 10 | config.json |
| `account_menu.row_height` | 44 | config.json |
| `account_menu.tab_move_threshold` | 12 | config.json |
| `const:src/account_menu.h:135:kMinRowHeight` | 44 | src/account_menu.h:135 |
| `const:src/view.cpp:7253:session light diameter` | round(0.5 × tab label em) | src/view.cpp:7253 |
| `const:src/view.cpp:7254:session light column` | light + round(0.5 × tab label em) | src/view.cpp:7254 |
| `ui_flags.session_menu_wrap_sessions` | false | config.json |
| `ui_flags.session_menu_follows_tab_step` | true | config.json |
| `ui_flags.session_menu_repeats` | true | config.json |
| `ui_flags.archive_clean_session_without_asking` | true | config.json |
| `window.star:_SESSION_MENU_PASSES` | ["new_session", "archive_session", "help", "select_tab"] | window.star:751 |
| `src/touch_keys.h:kTouchMenuKeys` | "hide_mode", "picker:model", "picker:effort" | src/touch_keys.h:25-29 |
| `window.star:account_picker_keys default` | {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"} | window.star:989 |
| `account_picker_shortcuts` | {} | config.json |
| `window.star:picker keys[Escape]` | "picker:close" | window.star:1072 |
| `window.star:phone.menu_kinds default` | ["dashboard", "ai", "terminal"] | window.star:839 |
| `window.star:phone.voice default` | True | window.star:851 |
| `const:src/view.cpp:1012:phone list row gap` | 0.25 × line pitch | src/view.cpp:1012 |
| `const:src/view.cpp:1013:phone list padding` | 0.5 line pitch top and bottom, 1 left and right | src/view.cpp:1013 |
| `const:src/view.cpp:1037:phone row height` | 1.9 × line pitch | src/view.cpp:1037 |
| `const:src/view.cpp:1078:phone talk area padding` | 0.25, 1, 1.25, 1 line pitch (top, right, bottom, left) | src/view.cpp:1078 |
| `const:src/view.cpp:1091:kTail` | 280 bytes | src/view.cpp:1091 |
| `const:src/view.cpp:1120:phone back room` | 0.5 + 2.2 line pitch each side of the title | src/view.cpp:1120 |

Configurable: `session_menu_passes`, `account_picker_keys` (same default at `accounts.star:64`), `phone.menu_kinds`,
`phone.voice`. Line pitch is `style::kLinePitch` (`src/style.h:25`).

### 1.5 Bars

| key | value | source |
|---|---|---|
| `find_bar_keys` | {"Enter": "next", "Shift+Enter": "previous", "Escape": "close"} | config.json |
| `ui_colors.find_match` | "#5c4a12" | config.json |
| `ui_colors.find_current` | "#c77a1a" | config.json |
| `const:src/view.cpp:4020:find bar gap` | 8 | src/view.cpp:4020 |
| `const:src/view.cpp:4021:find bar padding top and bottom` | 6 | src/view.cpp:4021 |
| `const:src/view.cpp:4030:find field width` | 40% | src/view.cpp:4030 |
| `const:src/transcript_find.h:41:kMaxMatches` | 100000 | src/transcript_find.h:41 |
| `ui_style.attachment_stamp_size` | 72 | config.json |
| `ui_style.attachment_stamp_stack` | 4 | config.json |
| `const:src/remote_terminals.cpp:224:key row gap` | 4 | src/remote_terminals.cpp:224 |
| `const:src/remote_terminals.cpp:224:key row padding` | 6 | src/remote_terminals.cpp:224 |
| `const:src/remote_terminals.cpp:227:key caps` | esc, tab, ctrl, ←, ↓, ↑, →; then close at the right end | src/remote_terminals.cpp:227-247 |
| `const:src/view.cpp:1758:prompt mic size` | 1.3 × kU | src/view.cpp:1758 |

### 1.6 The help sheet

`config.json` has no `help` key, so these are `window.star`'s, each configurable as `help.<name>`,
`help.layout.<name>` or `help.colors.<name>` (`window.star:422-449`).

| key | value | source |
|---|---|---|
| `window.star:_help_config[title]` | "nexus help" | window.star:427 |
| `window.star:_help_config[intro]` | "" | window.star:428 |
| `window.star:_help_config[close_text]` | "Close" | window.star:429 |
| `window.star:_help_config[version_format]` | "nexus v{version}" | window.star:432 |
| `window.star:_help_config[more_title]` | "More" | window.star:433 |
| `window.star:_help_config[banner]` | False | window.star:437 |
| `window.star:_help_config[dim]` | 0.5 | window.star:440 |
| `window.star:_HELP_SECTIONS` | [{"id": "all", "title": ""}] | window.star:356 |
| `window.star:_HELP_GROUPS[0]` | "Essentials": overlay, escape, help, hide_app, zoom_in, zoom_out | window.star:366 |
| `window.star:_HELP_GROUPS[1]` | "AI": model, effort, stop, prompt_history, hide_mode, account_switch, account_shortcut, account_picker_shortcut, picker, complete, limit_account, limit_model, scroll_page, scroll_top, scroll_bottom, find_open, find_next, find_previous, find_bar_step, find_bar_close | window.star:367 |
| `window.star:_HELP_GROUPS[2]` | "Sound": /quiet, /loud | window.star:372 |
| `window.star:_HELP_GROUPS[3]` | "Prompt": hold, send_now, force_send, newline, clear_draft, quote_click, select_edge, word_move, word_delete, line_move, clipboard, remove_attachment, select_message, quote_selected, copy_message | window.star:373 |
| `window.star:_HELP_GROUPS[4]` | "Tabs": tab_select, tab_step, session_new, session_archive, session_step, terminal_open, tab_close, tab_move, dashboard_reload, tab_type | window.star:377 |
| `window.star:_HELP_GROUPS[5]` | "Conversation": /clear, /compact, /goal, /name, /stop | window.star:380 |
| `window.star:_HELP_GROUPS[6]` | "Model and account": /account, /model, /effort, /logout, /usage, /info | window.star:382 |
| `window.star:_HELP_UNLISTED` | picker, complete, limit_account, limit_model, scroll_page, find_open, find_next, find_previous, find_bar_step, find_bar_close, select_edge, word_move, word_delete, line_move, clipboard, remove_attachment, zoom_in, zoom_out, hide_app, select_message, quote_selected, copy_message, /help, /restart, /close, /quit | window.star:627 |
| `window.star:_HELP_LAYOUT[reference_width]` | 1728 | window.star:394 |
| `window.star:_HELP_LAYOUT[reference_height]` | 1117 | window.star:394 |
| `window.star:_HELP_LAYOUT[min_scale]` | 0.8 | window.star:394 |
| `window.star:_HELP_LAYOUT[max_scale]` | 1.5 | window.star:394 |
| `window.star:_HELP_LAYOUT[title_size]` | 26 | window.star:395 |
| `window.star:_HELP_LAYOUT[intro_size]` | 20 | window.star:395 |
| `window.star:_HELP_LAYOUT[section_size]` | 23 | window.star:395 |
| `window.star:_HELP_LAYOUT[heading_size]` | 20 | window.star:395 |
| `window.star:_HELP_LAYOUT[key_size]` | 20 | window.star:395 |
| `window.star:_HELP_LAYOUT[text_size]` | 20 | window.star:395 |
| `window.star:_HELP_LAYOUT[title_weight]` | 700 | window.star:396 |
| `window.star:_HELP_LAYOUT[section_weight]` | 700 | window.star:396 |
| `window.star:_HELP_LAYOUT[heading_weight]` | 700 | window.star:396 |
| `window.star:_HELP_LAYOUT[key_weight]` | 600 | window.star:396 |
| `window.star:_HELP_LAYOUT[text_weight]` | 400 | window.star:396 |
| `window.star:_HELP_LAYOUT[line_height]` | 1.35 | window.star:397 |
| `window.star:_HELP_LAYOUT[row_gap]` | 0.25 | window.star:397 |
| `window.star:_HELP_LAYOUT[heading_gap]` | 0.35 | window.star:397 |
| `window.star:_HELP_LAYOUT[group_gap]` | 1.0 | window.star:397 |
| `window.star:_HELP_LAYOUT[section_gap]` | 0.5 | window.star:397 |
| `window.star:_HELP_LAYOUT[intro_gap]` | 1.1 | window.star:398 |
| `window.star:_HELP_LAYOUT[margin]` | 1.3 | window.star:398 |
| `window.star:_HELP_LAYOUT[column_gap]` | 2.0 | window.star:398 |
| `window.star:_HELP_LAYOUT[key_gap]` | 0.8 | window.star:398 |
| `window.star:_HELP_LAYOUT[max_columns]` | 3 | window.star:398 |
| `window.star:_HELP_LAYOUT[pill_padding_x]` | 0.42 | window.star:399 |
| `window.star:_HELP_LAYOUT[pill_padding_y]` | 0.08 | window.star:399 |
| `window.star:_HELP_LAYOUT[pill_radius]` | 0.32 | window.star:399 |
| `window.star:_HELP_LAYOUT[pill_gap]` | 0.35 | window.star:399 |
| `window.star:_HELP_LAYOUT[banner_max_height]` | 0.2 | window.star:403 |
| `window.star:_HELP_LAYOUT[banner_min_height]` | 5 | window.star:403 |
| `window.star:_HELP_LAYOUT[banner_word_left]` | 0.031 | window.star:403 |
| `window.star:_HELP_LAYOUT[banner_word_right]` | 0.37 | window.star:403 |
| `window.star:_HELP_LAYOUT[banner_keep]` | 0.1 | window.star:404 |
| `window.star:_HELP_LAYOUT[banner_fade_left]` | 0.025 | window.star:404 |
| `window.star:_HELP_LAYOUT[banner_fade_right]` | 0.16 | window.star:404 |
| `window.star:_HELP_LAYOUT[banner_fade_top]` | 0.14 | window.star:404 |
| `window.star:_HELP_LAYOUT[banner_fade_bottom]` | 0.38 | window.star:405 |
| `window.star:_HELP_LAYOUT[banner_gap]` | 0.5 | window.star:405 |
| `window.star:_HELP_COLORS[background]` | "oklch(0.155 0.009 255)" | window.star:411 |
| `window.star:_HELP_COLORS[title]` | "oklch(0.97 0 0)" | window.star:412 |
| `window.star:_HELP_COLORS[intro]` | "oklch(0.82 0.004 255)" | window.star:413 |
| `window.star:_HELP_COLORS[section]` | "oklch(0.97 0 0)" | window.star:414 |
| `window.star:_HELP_COLORS[heading]` | "oklch(0.80 0.105 244)" | window.star:415 |
| `window.star:_HELP_COLORS[key]` | "oklch(0.985 0 0)" | window.star:416 |
| `window.star:_HELP_COLORS[key_fill]` | "oklch(0.30 0.008 255)" | window.star:417 |
| `window.star:_HELP_COLORS[text]` | "oklch(0.74 0.006 255)" | window.star:418 |
| `window.star:_HELP_COLORS[rule]` | "oklch(0.32 0.008 255)" | window.star:419 |
| `const:src/help_sheet.cpp:303:key column percentile` | 0.9 | src/help_sheet.cpp:303 |
| `const:src/help_sheet.cpp:304:key column outlier allowance` | 1.2 | src/help_sheet.cpp:304 |
| `const:src/help_sheet.cpp:381:margin cap` | max(16, 6% of window width) | src/help_sheet.cpp:381 |
| `const:src/help_sheet.cpp:437:stacked key column cap` | 0.55 of the column | src/help_sheet.cpp:437 |
| `const:src/view.cpp:8490:fit steps` | 4 tries, each × room / height × 0.995 | src/view.cpp:8490-8495 |
| `const:src/view.cpp:8648:section rule` | 1 px | src/view.cpp:8648 |
| `const:src/view.cpp:8848:close box gap` | pill_gap × 1.5 | src/view.cpp:8848 |
| `const:src/view.cpp:8873:version line size` | 0.8 × text size | src/view.cpp:8873 |

### 1.7 Limit offer, lock, secret and server

| key | value | source |
|---|---|---|
| `window.star:limit_choice_keys[account] default` | "Command+Shift+A" | window.star:975 |
| `window.star:limit_choice_keys[model] default` | "Command+Shift+O" | window.star:980 |
| `window.star:lock_idle_minutes default` | 10 | window.star:882 |
| `const:src/window_app.h:118:kLockIdleMinutesDefault` | 10 | src/window_app.h:118 |
| `const:src/client_lock.h:101:kLockInput` | Tap on iOS, KeyOrClick elsewhere | src/client_lock.h:100-104 |
| `const:src/view.cpp:6985:secret mask` | "••••••••" | src/view.cpp:6985 |
| `const:src/view.cpp:7044:ask pill height` | Body line height + bubble_padding_y | src/view.cpp:7044 |
| `const:src/view.cpp:7776:kFieldChrome` | 2 × 11 + 2 × 11 + 4 | src/view.cpp:7776 |
| `const:src/view.cpp:10061:quote pairs stripped` | "…", '…', \`…\`, “…”, ‘…’ | src/view.cpp:10060-10061 |

Configurable: `limit_choice_keys.account`, `limit_choice_keys.model`, `lock_idle_minutes`.

## 2. What every card shares (T4)

### 2.1 Placement

AGENTS.md: "Every modal popup is centred across and down the ENTIRE window, by code" (Glenn, 2026-12-03: "I want ALL
modal popups to have code that makes them centered horizontally and vertically across the ENTIRE SCREEN").

- **Own layer** (`popupLayer` `view.cpp:8325`, `centreOverWholeWindow` `view.cpp:8291`): a box fixed from (0, 0) to the
  window's extent, the strip included, its child centred. The layer passes the pointer through, so the strip under it
  still takes clicks. Used by the lock card, the Disconnected and refusal card, the sign-in card, the account selector
  (and so the pickers) and the help sheet (whose layer takes every input).
- **Prax's modal** (`typedDialogStyle` `view.cpp:1958`): `prKitModal` or `prKitDialog`, a dialog `ui_style.dialog_width`
  wide, inset `ui_style.dialog_inset`, centred; at the window's top when `View::dialogsAtTop` (iOS and Android, from
  `ui_flags.mobile_top_dialogs`), above the on-screen keyboard. Used by the policy modals, the ask card, the vault
  pages, the server dialog, the signed-in accounts dialog and the /account card.

Each card records its kind (`popupShown`, `view.cpp:8341`) from `kPopupKinds` (`src/view.h:363`).

### 2.2 Look

- **Card**: `message_card.fill`, corners `message_card.radius`, padding `ui_style.bubble_padding_y` by
  `ui_style.bubble_padding_x` (`view.cpp:413-427`, `:546-552`). A selector card is `message_card.selector_width_em`
  wide, at most the window, side padding `ui_style.selector_padding_lines` line pitches.
- **Rounding**: AGENTS.md, Glenn, 2026-12-04: "Always rounded rectangle dialog. not square." `dialogCard`
  (`view.cpp:7592`) rounds Prax's dialog to `message_card.radius` and clips its title bar; `roundPopups`
  (`view.cpp:7654`, after every frame's popups) rounds any square card and gives every painting box in it (button,
  field, row, Prax's close box) `message_card.selected_radius`.
- **Text**: titles and single card lines in the Display role at `message_card.text_size`, inverse tone
  (`message_card.ink`), centred, wrapped; second lines Body or BodySmall in the same tone.
- **Modal outline** (`modalOutline`, `view.cpp:1398`): solid, `transcript_style.modal_outline_width` wide, inside the
  card's edge, with its corners, above everything in the card, never the pointer's target. Colour and pulse are the
  prompt caret's lamp, breathing `transcript_style.modal_pulse_slowdown` times slower; held lit under reduced motion or
  with idle animations off; width 0 draws none. Every card in section 3 has it except the limit offer.
- **Dim**: `popupLayer(true)` paints black at `message_card.backdrop_opacity` from the strip's bottom down, strip clear
  (Disconnected card, account selector). Prax's modal cover is painted the same (`dimDialogBackdrop`, `view.cpp:1457`).
  The help sheet dims the whole window, strip included, at `help.dim`. The lock card and the sign-in card have none.

### 2.3 Escape priority

AGENTS.md: "Escape always backs out one context: a pop-up, the session menu, a drag. The last context is the overlay
itself." The order (`FrameHost::route` `frame_host.cpp:2708`; `openModal` `view.cpp:10074`):

1. **Lock screen** (`frame_host.cpp:2723`): only plain Enter, plain Escape and pointer events reach it; its Escape hides
   the overlay.
2. **Session menu**, open (`frame_host.cpp:2729`): closes it.
3. **`dismissModal`** (`frame_host.cpp:2733`, `view.cpp:10085`) closes the topmost of: `help`, `modal`, `secret` (ask
   card, vault pages), `server`, `account_dialog` or `account_modal`, `account_selector` (pickers, signed-out card,
   account picker). It plays `sounds.cancel` once on the key, before closing. Skipped while an input method composes in
   a focused field. A held Escape's repeats and key-up after it closed a modal are swallowed (`dismissLift_`).
4. **Find bar**: its `find_bar_keys` close. A captured binding routes ahead of the hide claim (`view.cpp:7493-7495`).
5. **Disconnected or refusal card**: plain Escape passes through and hides the overlay; the card has no cancel.
6. **Nothing open**: hides the overlay (`view.cpp:7523-7526`), except on a terminal tab, during a tab drag, while
   composing, and in `--windowed`.

A policy modal is dropped silently, as a no, the frame a secret ask appears (`view.cpp:7678`); the server dialog and the
account dialogs close the same way (`view.cpp:7385-7389`, `:7742`). So the `modal`-before-`secret` order never meets.

### 2.4 Outside presses

| card | finger tap outside | mouse press outside |
|---|---|---|
| policy modal | no (cancel cue) | no (cancel cue) |
| ask card, vault pages, server dialog, accounts dialog, /account card | closes, no cue (Prax) | closes, no cue (Prax; see Undetermined) |
| account selector, pickers | as Escape, if below the strip, off the card and moved at most `kTapSlop` | nothing (swallowed) |
| help sheet | nothing, except its esc key | nothing |
| lock card | nothing; a tap on the card unlocks | a click on the card unlocks |
| Disconnected card | nothing reaches the tab | the same |

A press on the tab strip passes to the strip under the account selector and the Disconnected card.

### 2.5 Sounds

- `sounds.confirm`: accepting (Enter on a policy modal; the server dialog's Enter; a pick in the accounts dialog, a
  selector or a picker; a vault name; the ask card's value). Through `modalCue` (`view.cpp:9512`) or at the pick.
- `sounds.cancel`: Escape out of any `kModalKinds` card; a press outside a policy modal unless `cancel_cue` is false.
- `sounds.dialog`: the frame a selector card or a secret ask first shows (`view.cpp:7562-7563`).
- `sounds.step`: a selector's lit row changes while it shows (`view.cpp:1538-1543`).
- `sounds.modal_open`: a policy modal with `open_cue` shows (`view.cpp:9506-9508`).
- `sounds.session_close`: a policy modal with `own_cue` whose action closes a session plays it from the close point in
  place of `sounds.confirm`.

### 2.6 What passes while a card is up

- **Policy modal**: pointer presses go to Prax (its buttons, the outside press); plain Enter answers yes; every other
  key, text, paste or scroll is taken (`frame_host.cpp:2752-2761`).
- **Ask card, vault pages**: every event goes to the tree, where the field has the focus; no window binding runs
  (`view.cpp:7076-7078`, `frame_host.cpp:2804-2811`).
- **Server dialog, accounts dialog, /account card**: events go to Prax; no window binding runs
  (`frame_host.cpp:2787-2788`).
- **Account selector**: presses reach only the card and the strip; a scroll only the card; a key goes on only if a
  binding has it, and only `select_tab`, `account_action`, `account_picker`, `account_menu` and `help` bindings run
  (`view.cpp:7085-7089`); other keys, text and paste are taken.

## 3. Cards (T4)

### Policy modal (`modalCard`)

**What.** The one generic card: a declaration in `_modals` over `_MODAL_DEFAULTS`, drawn by `modalCard`
(`view.cpp:7672`) from `ModalSpec` (`src/window_app.h:54`). AGENTS.md, Glenn, 2026-12-04: "All modals should be one
thing, with configuration passed in from starlark". A declaration past the limits in 1.3, with a non-empty `fields`,
or with an action not in `kModalActions` refuses the policy (`readModalsIn`, `src/window_app.cpp:220`).

**When.** `openModalCard(id, subject, fields)` (`view.cpp:9504`), over the tab in front:
- `archive_session`: the close_tab chord, bound as archive_session on an AI's tab (`window.star:1105-1108`), when the AI
  has two live sessions or more and the session is dirty (`view.cpp:8221-8256`). One live session: the close key's
  rule, no card. With `ui_flags.archive_clean_session_without_asking`, a clean session (nothing went into it, nothing
  typed, queued or held) is archived at once. From the open session menu it asks about the lit session.
- `logout`: Enter on `/logout` (`view.cpp:9563-9573`). Fields `{ai}` and `{account}` (the account's email).

It goes when its tab leaves the front, its id is no longer declared, or a secret ask appears.

**Look.** Prax's modal over its dimmed cover, no title bar, no close box. The selector card without a face
(`selectorModalCard`, `view.cpp:1475`): `message_card.selector_width_em` wide, at most the window less
`ui_style.dialog_margin` each side, padding all round, the outline. Title: Display, inverse, centred unless
`title_align` is "left", fields filled. Lines: Body, inverse. Buttons only if declared (none shipped; AGENTS.md, Glenn,
2026-12-04: "no rounded yes/no buttons", "just the question."): a row `message_card.heading_gap` lines below, gap
`ui_style.bubble_padding_y`; yes Primary, no Default; each a Body line plus `ui_style.bubble_padding_y` tall,
`ui_style.bubble_padding_x` at its ends.

**Keys.** Plain Enter, not a repeat (`PrAppKey_Enter`, `frame_host.cpp:2756`): yes. `ui_keys.dismiss`: no.

**Clicks.** Yes button: yes. No button: no. A press outside: no.

**Yes.** archive_session: the session is archived, the tab shows its neighbour. logout: the AI is signed out; on
failure the problem line shows `ui_text.logout_failed`.

**Sounds.** `sounds.modal_open` on open when `open_cue` (archive_session). Yes: `sounds.confirm`, or none from the modal
when `own_cue` (archive_session's close plays `sounds.session_close`). Escape: `sounds.cancel`. Outside press:
`sounds.cancel` unless `cancel_cue` is false (`view.cpp:9516-9527`).

### Lock screen

**What.** One card and nothing else of the window: no strip, tabs or names (`lockScreen`, `view.cpp:7125`, which
replaces the build). Terminals run unseen; the dashboard is told it is hidden.

**When.** iOS only in a live client: at launch, after going to the background, and after `lock_idle_minutes` idle
(`src/main_ios.cpp:826-841`). AGENTS.md: "The desktop client does not ask for a separate nexus unlock." macOS, Linux and
Windows draw it only for the `--locked` screenshot fixture (`src/main.cpp:1938-1943`). Android has none.

**Look.** A `Part::MessageCard` button on its own layer, no dim, the outline. Title `ui_text.lock_title` or
`lock_title_prompting` (Display); message in BodySmall: one of `ui_text.lock_sleep`, `lock_screen_lock`,
`lock_session_switch`, `lock_background`, `lock_idle`, `lock_failed`, `lock_cancelled`, `lock_unavailable`,
`lock_prompting`, filled from `lock_again_tap` or `lock_again_key`, `lock_retry_tap` or `lock_retry_key`,
`lock_method_*` and `lock_detail` (`src/client_lock.h:109-111`).

**Keys.** Only plain Enter and plain Escape reach it (`frame_host.cpp:2474-2489`). `ui_keys.confirm` (press only): asks
the system to unlock. `ui_keys.dismiss`: hides the overlay where there is one.

**Clicks.** The card asks to unlock. Nothing else takes a press.

**Closes.** When the system grants. No cancel. **Sounds.** None.

### Disconnected and refusal card

**What.** One card saying the server is lost (`ui_text.disconnected_label`), or a wire-format refusal's line in its place
(`disconnectedCard`, `view.cpp:8383`). AGENTS.md, Glenn, 2026-11-30: "Modal within the current tab. I can still switch to
other tabs, cmd-t, cmd-w".

**When.** `kDisconnectedGraceMs` after a window that heard its server finds it lost, over a dashboard's or an AI's tab,
never a terminal's. A refusal shows also with no tab. It goes the frame the link is heard.

**Look.** `popupLayer(true)`: the tab dimmed, the strip clear. `Part::MessageCard` with the outline; the line in Display,
centred, wrapped, `message_card.ink`.

**Input** (`disconnectedPasses`, `frame_host.cpp:2568`). Passes: plain Escape (hides the overlay); bindings for
`select_tab`, `open_terminal`, `close_terminal`, `close_tab`, `archive_session`, `stop`; strip presses and the moves and
lift of a press begun there. Taken: everything else. Enter sends nothing and keeps the prompt's text; the prompt has no
focus and no caret (`view.cpp:8928-8932`); the dashboard holds its page.

**Closes.** Only when the link is heard. **Sounds.** None.

### Secret ask card

**What.** A full modal asking for one value (`askCard`, `view.cpp:6998`). It replaces the sign-in card and any selector
while it shows (`view.cpp:1574`). Glenn, 2026-12-03 (`view.cpp:6990`): "It could be just a simple wide rounded box with
one text and a big entry dialog."

**When.** While `LinkSecrets::showing()` gives an ask on page None or Write (`frame_host.cpp:814-864`): an AI's secret
request, a sign-in code the flow asks for, or `/secrets set NAME`.

**Look.** Prax's modal; the selector card without a face, `message_card.ask_width_em` wide (at most the window less
`ui_style.dialog_margin` each side), the outline. One line (`askLine`, `view.cpp:10047`): the reason, else
"account: what", else "what", prefixed "asker: " when an asker is named (a sign-in code's reason is
`ui_text.sign_in_code_hint`, its name `ui_text.sign_in_code_name`); Display, centred, wrapped. Then one field, password
kind, focused, drawn as a pill (`askPill`, `view.cpp:7043`): full width, `ask pill height`, ends rounded at half its
height, `prompt_style.fill`, border `prompt_style.border` at `ui_style.prompt_border_width`,
`message_card.heading_gap` Body lines below the line. No title bar, close box, asker line or reveal.

**Keys.** Typing goes to the field. `ui_keys.confirm` (press only): gives. Escape: cancels. No window binding runs.

**Give.** On Enter, or at once on a paste: the value is trimmed of whitespace and of matched `quote pairs stripped`
(repeatedly). If anything is left it is submitted, `sounds.confirm` plays and the card is gone that frame; the answer
goes on in the background, and a code the server turns down asks again. Empty: nothing.

**Closes.** Giving; Escape (`sounds.cancel`); a press outside (cancelled, no cue).

**Sounds.** `sounds.dialog` when it first shows.

### Vault pages

**What.** The account's vault (`secretDialog`, `view.cpp:6927`; pages `frame_host.cpp:776-857`), opened by `/secrets`
(`view.cpp:5739-5753`), which the help sheet does not list.

**When.** `/secrets` (names), `/secrets NAME` (show), `/secrets set NAME` (the ask card above, line
`ui_text.vault_enter_value`). A bad form: `ui_text.secrets_usage`. No vault: `ui_text.secrets_needs_account`. Closes when
the tab's AI binding changes.

**Look.** A Prax dialog (`dialogCard`) with a title bar "account: what" (`what` is the name or `ui_text.vault_title`),
Prax's close box, the dimmed cover, the outline; a reason line in Body, muted. Pages: **Waiting** (title alone);
**Names** (a button per name, server order, the selected one focused; none: `ui_text.vault_empty`); **Read** (a
`ui_text.secret_reveal` button; held down, the value shows, else `secret mask`); **Message** (`ui_text.vault_failed`,
`vault_unavailable` or `vault_save_failed`).

**Keys (Names).** `ui_keys.previous`, `ui_keys.next`: move, wrapping, press only. `ui_keys.confirm`: open the name.
Escape: close.

**Clicks.** A name opens it. The close box or a press outside closes.

**Closes.** Escape, close box, outside press, or a write saved (no confirmation line).

**Sounds.** `sounds.dialog` first shown; `sounds.confirm` on a name; `sounds.cancel` on Escape.

### Server dialog and server choice (iOS, Android)

**What.** Asks which server to connect to (`serverDialog`, `view.cpp:7740`; state `AskedServer`, one copy each in
`src/main_ios.cpp:159-208` and `src/main_android.cpp:463-510`).

**When.** At launch on iOS and Android when no `--server`, client config or kept `server.txt` names one; and from the
`ui_text.change_server` button under the status line while a server is kept (`view.cpp:9005-9011`). Desktop: none.

**Look.** A Prax dialog titled `ui_text.server_title`, at the top (dialogsAtTop), the outline.
`ui_text.server_description` in Body. One small field, email kind, focused, holding the kept server or what is typed;
placeholder `ui_text.server_placeholder` cut with "…" to the dialog less `kFieldChrome`. Below, the last Enter's
problem in BodySmall, notice tone.

**Keys.** Typing clears the problem. `ui_keys.confirm` (press only): `sounds.confirm`, then the address is checked: good
is kept and, the first time, starts the link and closes; a change while linked is kept for the next launch and a C++
line says so; bad stays with its reason. Escape: `sounds.cancel`, cancel.

**Closes.** Cancel (Escape, close box, outside press) closes only when a server is kept; with none it opens again the
next frame.

### Signed-in accounts dialog (`account_dialog`)

**What.** A Prax dialog of the AI's signed-in accounts (`accountDialog`, `view.cpp:7383`, Dialog::Account). The shipped
policy binds nothing to open it (only `account_menu` commands other than select and logout do; `account_shortcuts` is
empty).

**Look.** Titled `ui_text.account_title`, the outline. A Prax menu: each signed-in account (email, else label, else
name), the current checked, then `ui_text.sign_in_another` (`accountMenuRows`, `src/account_menu.h:56`). Rows
`account_menu.row_height` (at least `kMinRowHeight`), Body, cut with "…" to the lesser of `account_menu.dialog_text_em`
ems and the window less `ui_style.dialog_margin` each side. None: `ui_text.no_signed_in_account` alone.

**Clicks and keys.** The sign-in row opens the /account card. Another account: `sounds.confirm`, switch. The current one:
closes, no change. Escape: closes, `sounds.cancel`.

**Closes.** A pick, Escape, close box, outside press, the tab changing, a secret ask.

### /account card (`account_modal`)

**What.** Every linked account of the AI, signed in or not (`accountLoginRows`, `src/account_menu.h:69`), as an account
selector inside Prax's modal (`view.cpp:7404-7435`, Dialog::Select). AGENTS.md: "/account and the account menu's sign-in
entry use the same centered account-card appearance as automatic sign-in".

**When.** Enter or Command-Enter on a draft of `/account` alone (`window.star:1124-1127`; the draft is cleared); the touch
account menu's sign-in row; the accounts dialog's sign-in row. `/account <email or name>` switches with no card; a name
matching none shows a C++ line naming the accounts and keeps the draft. Refused off an AI's tab
(`ui_text.open_ai_account`) or with no roster (`ui_text.account_switch_pending`, `ui_text.connect_choose_account`).

**Look.** Prax's modal, no title bar; the account selector's look with its face and outline (below). First line
`ui_text.account_title`; then the accounts, the current one lit; none: `ui_text.no_linked_accounts` in the heading
style.

**Keys.** `ui_keys.previous`, `ui_keys.next`: move, wrapping, press only (`frame_host.cpp:2768-2786`). Enter: picks the lit
row (Prax's activation of the focused row; see Undetermined). Escape: closes, `sounds.cancel`.

**Clicks.** A row: signed in first if it needs it, then the conversation switches (`startLogin(account, true)`,
`frame_host.cpp:1369`). An outside press closes.

**Sounds.** `sounds.dialog` first shown; `sounds.step` on a move; `sounds.cancel` on Escape; no cue on a pick (see
Disagreements).

### Account selector: signed-out card and account picker (`account_selector`)

**What.** The centred card drawn from the policy's `account_items` (`accountSelector`, `view.cpp:1491`), which
`accounts.star` sends when `centered_account_menu` is on. The pickers (section 4) are the same drawing.

**When.** Signed-out card: an AI's tab whose account needs sign-in, until dismissed (`accounts.star:25-44`; "Signed out,
the card is the /account picker itself", `accounts.star:33`). Account picker on a signed-in AI: `account_picker_open`;
no shipped key opens it (`account_picker_shortcuts` is {}).

**Look.** `popupLayer(true)`. `Part::SelectorCard`, its face `Part::SelectorBackground` reaching past by
`message_card.side_extension` and `message_card.vertical_extension`, the outline on the face; height at most the window
less twice the strip (`view.cpp:1499-1510`). Signed-out: a heading `ui_text.account_title` (Display, centred), then the
accounts; picker: the accounts alone. Each account row: a ghost button `message_card.row_height` Body lines tall,
`message_card.heading_gap` lines under a heading else `message_card.row_gap` apart, centred label. Unlit: Caption role at
`message_card.unselected_weight`. Lit: Strong role at `message_card.email_weight`, fill `message_card.selected_fill` at
`message_card.selected_opacity` (a highlight pulse, motion part), corners `message_card.selected_radius`, text
`message_card.selected_ink`, focused.

**Keys** (`accounts.star:48-68`). `account_picker_keys`: Up and Down light the previous and next, wrapping; Enter picks
the lit row; Escape cancels. On a dismissed signed-out card, Enter on a draft that is not a nexus command brings it back.
Only the bindings in 2.6 run.

**Pick.** With `sign_in_on_select` every row is `sign_in:` (`accounts.star:29-41`): signed in first if needed, then the
switch (`frame_host.cpp:1704-1712`). Off, rows other than the current one are `select:` (switch only).

**Closes.** A pick; Escape (`account_action dismiss`: dismissed for that account and tab); a finger's tap outside; never
a mouse click outside.

**Sounds.** `sounds.dialog` first shown; `sounds.step` on each move; `sounds.confirm` on a pick; `sounds.cancel` on
Escape or a tap outside.

### Sign-in card (`sign_in`)

**What.** The selected account's sign-in action as one card (`accountPanel`, `view.cpp:1570-1604`).

**When.** Only when the policy sends no `account_items` and names a sign-in account. With `centered_account_menu` true
(shipped) `accounts.star` always sends `account_items` on an AI's tab, so the vanilla window never draws it: the
signed-out card takes its place. Configurable: `centered_account_menu` false. It yields to an ask card or the /account
card.

**Look.** A room above the prompt (`Part::ActionRow`, `ui_style.action_width` percent) and the card on its own layer, no
dim: `Part::MessageCard`, or `Part::FocusedCard` while focused or hovered (an outline in `message_card.ink`,
`ui_style.focused_outline_width`, inset `ui_style.focused_outline_inset`); the outline. Lines: `ui_text.sign_in_action`
with `{account}` (Display); the email in `message_card.email_ink`, same role; `ui_text.sign_in_hint` (BodySmall).

**Keys and clicks.** A click, or Enter in the prompt (`view.cpp:5871-5872`, the draft kept), opens sign-in. Not in
`kModalKinds`: Escape does not close it.

### Limit offer (`limit_choice`)

**What.** The choice offered when the subscription runs out mid-request: another account, or a lower model
(`limitPanel`, `view.cpp:1204`; `window.star:955-982`). A caption bubble in the footer, not centred, no dim, no outline.

**When.** On an AI's tab while the server offers a choice for the shown session (`FrameHost::currentLimit`,
`frame_host.cpp:1567`) and none waits. The panels become the transcript and this card; no prompt is drawn.

**Look.** `Part::CaptionBubble`: a wrapped Body line (window.star literals, `window.star:961-970`), then the account button,
then the model button, each labelled with its key as the help sheet prints it (`window.star:976`, `:981`). No buttons
while not connected or while a choice waits.

**Keys.** `limit_choice_keys.account`, `limit_choice_keys.model`, bound while the account picker is not open.

**Clicks.** A button resolves the offer; the card goes that frame (Glenn, 2026-12-03, `window.star:952-954`: "There should
not be things where we sit and wait for a RTT before closing a dialog on some input.").

**Closes.** A choice or the offer withdrawn. Escape is not the card's (it hides the overlay). **Sounds.** None.

### Help sheet (`help`)

**What.** A popup card over the darkened whole window listing the commands and keys, grouped (`helpSheet`,
`view.cpp:8773`; data `_help_sheet`, `window.star:634`; read by `readHelpSheet`, `src/help_sheet.cpp:120`). Glenn,
2026-12-01: "I suggest a full screen popup over the whole page, with cancel on ESC to leave it."

**When.** `help_keys` from any tab (also over a signed-out card), or `/help` with anything after it. No sheet from the
policy: the problem line shows `ui_text.help_failed` with `ui_text.help_missing`.

**Look.**
- A layer over the whole window, black at `help.dim`, taking every input.
- The card: its columns' width plus a margin each side, at most the window less a margin each side and its height less
  two margins; `help.colors.background`; corners `message_card.radius`; the outline; it scrolls inside, no scrollbar.
- Header: the title left, the close box right. The title is `help.version_format` with the running version, or
  `help.title` when the version is unknown or the format is "" (Glenn, 2026-12-03: "It should be in the top left mate").
  The close box: the dismiss key's label as a pill, then `help.close_text`.
- The intro in `help.colors.intro`, `intro_gap` ems above the groups.
- Sections side by side or stacked; a titled section has a heading over a `section rule` in `help.colors.rule`. The
  shipped one section has no title: no heading, no rule.
- Each group: a heading in `help.colors.heading`; then rows: keys as pills (fill `help.colors.key_fill`, text
  `help.colors.key` at `key_weight`, corners `pill_radius`, padding `pill_padding_x` by `pill_padding_y`, `pill_gap`
  apart, wrapping in the key column), `key_gap`, the description in `help.colors.text`.
- A bottom-right version line (`version line size`) is drawn only when the sheet's `version` is non-empty; the policy
  sends "" (`window.star:699`), so the version is the title.

**Sizes.** Layout points at the reference window × the window's scale (min of width / `reference_width` and height /
`reference_height`, clamped to `min_scale`..`max_scale`) × the text scale (`helpType`, `src/help_sheet.cpp:274`). Other
lengths are ems of `text_size`. The margin is `margin` ems, at most `margin cap`.

**Columns** (`planHelp`, `src/help_sheet.cpp:378`). As many as fit the window less four margins, up to `max_columns`.
A column is as wide as its widest group needs (its key column, `key_gap`, its widest description). A group's key column
is its widest key cell, unless that exceeds `key column outlier allowance` × the `key column percentile` cell, when the
rare wide keys wrap. Groups keep their order and are cut into columns by a linear partition that minimises the tallest
(`partition`, `src/help_sheet.cpp:311`). With one column, or more sections than columns, sections stack and key columns
are capped at `stacked key column cap`. While the plan is taller than the window less two margins the type shrinks
(`fit steps`), never below `min_scale` of the reference type; past that the card scrolls.

**Banner.** Off (`help.banner`). On: the image carried in the program replaces the title, at most `banner_max_height` of
the window and at least `banner_min_height` ems, cropped from the right rather than shrunk while its word
(`banner_word_left`..`banner_word_right`) and `banner_keep` fit, shifted into the margin by the word's inset, blended so
its black is the sheet's colour, faded by `banner_fade_*`, `banner_gap` above the intro; the close box over its top right
(`helpBanner`, `src/help_sheet.cpp:342`).

**Rows, generated from bindings** (`window.star:634-705`):
1. Command rows (`_command_rows`, `window.star:112`): one per `_COMMAND_HELP` entry whose command is in `_COMMANDS`, its
   forms drawn as keys; `command_help` rewords or adds forms; a `_COMMANDS` name with no row gets an empty one; `/goal`
   alone and `/secrets` are left off.
2. Key rows (`_help_key_rows`, `window.star:494`): one per idea from the live bindings: `ui_keys` (as `_ui_keys` gives
   them for the platform and mac mode), `hold_on_enter` (whether Enter is hold or send), `overlay_hotkey`, `help_keys`
   (first chord), `model_effort_keys`, `account_switch_keys`, `account_picker_keys`, `limit_choice_keys`,
   `account_shortcuts`, `account_picker_shortcuts`, `window_keys` (tab numbers shown "first … last" when more than two;
   close_tab as both tab_close and session_archive), `tab_navigation`, `tab_reorder`, `reload_dashboard_keys`,
   `tab_types`, `transcript_scroll_keys`, `hide_mode_keys`, `output_selection_keys`, `copy_message_keys`, `find_keys`,
   `find_bar_keys`, `clear_draft_keys`, `prompt_selection_shortcuts`; and fixed rows (double-click, Shift+Enter, word
   keys by platform, line keys, Command+Q off PC keyboards, `window.star:614-615`). A row with no chord is dropped.
3. Rows whose id is in `help.unlisted` are removed (their chords listed as `unlisted`).
4. Each group of `help.groups` takes the rows with its item ids, in item order; an empty group is dropped; rows no group
   takes form a last group titled `help.more_title` (none in the shipped sheet).
5. Labels: `_chord_label` (`window.star:451`) with `_HELP_KEY_NAMES` (Mac: modifier symbols run together, a worded key
   after a space) or `_HELP_KEY_NAMES_PC` (Linux, Windows: words joined by "+", a shifted key unshifted by
   `_HELP_PC_SHIFTED`), by `_pc_keys(platform)` (`window.star:328`). A row's repeated labels show once.
6. The intro, unless `help.intro` is set, names the keys that send (`window.star:678-682`).

**Keys** (`helpInput`, `view.cpp:10133`). Only `ui_keys.dismiss` (fallback Escape) closes, through `dismissModal` (Glenn,
2026-12-02: "fully model. nothing until you esc."); the help key does not. Scrolling, repeats included: Up and Down a
line (a row line plus `row_gap`); Page Up, Page Down, Space and Shift+Space a page (the viewport less a line); Home, End,
Command+Up and Command+Down the ends; the wheel or trackpad. Everything else goes nowhere.

**Clicks.** A mouse click does nothing. On a touch screen with no hardware keyboard, a finger lifted on the close box where
it went down is Escape.

**Sounds.** None on open; `sounds.cancel` on close.

## 4. Menus (T5)

### Session drop menu

**What.** The selected AI's live sessions under its tab, newest first (`sessionDropMenu` `view.cpp:7239`;
`SessionMenuGesture` `src/session_menu.h`; `routeSessionMenu` `view.cpp:9708`). AGENTS.md: "the selected AI's sessions
drop down in a menu under its tab, never a sidebar".

**When.**
- A single click (button 0, not a double-click's second) on the already-selected AI's tab whose AI has two live sessions
  or more (`view.cpp:9850-9866`); a press on another tab only selects it. Desktop pointer only.
- The `window_keys` previous_session or next_session chord on an AI's tab with one session or more: opens keyed, the
  shown session lit, in the press's frame (`commandSessionMenu`, `view.cpp:9637`).
- Not while a dialog, secret, picker, choice, help sheet or policy modal is up (`sessionMenuFree`, `view.cpp:9623`).

**Look.** Fixed under the tab's highlight (`layoutAccountMenu`, `src/account_menu.h:157`): top at the highlight's bottom
plus `account_menu.gap`, left on its left; rows `account_menu.row_height` (at least `kMinRowHeight`); width the widest
text plus `account_menu.padding_x` each side, at least the highlight's, at most `account_menu.max_width_em` tab-label
ems, never past the window's right less the gap. Fill `account_menu.fill`, corners `account_menu.radius`, also on the first
row's top and last row's bottom (Glenn, 2026-12-04: "Can you please make the AI tab session menu rounded"). Each row: a
round light (`session light diameter` in a `session light column`), `tab_style.ink` while stopped, else the state
cursor's colour; the label in the tab label's face, `account_menu.ink`, cut with "…", starting where the tab label's
text starts; for the shown session `account_menu.mark` in `account_menu.mark_ink`. The pointer's or the keys' row is
filled `account_menu.hover_fill` at `account_menu.hover_opacity`. No dim, no outline.

**Keys while open** (modal for keys; `frame_host.cpp:2724-2729`, `view.cpp:9752-9847`):
- `ui_keys.previous`, `ui_keys.next`, previous_session, next_session: move the light a row (from none: Down the top, Up
  the bottom); it stops at the ends unless `ui_flags.session_menu_wrap_sessions` (Glenn, 2026-12-04: "maybe it should not
  wrap. yes."); held, it repeats when `ui_flags.session_menu_repeats`.
- `ui_keys.confirm`: shows the lit session (if not shown) and closes.
- `ui_keys.dismiss`: closes, nothing changed; a menu that followed tab keys goes back to the tab it opened on.
- `session_menu_passes` bindings: the menu closes with nothing applied and the binding runs; Command-W asks about the lit
  session.
- `select_tab` chords with `ui_flags.session_menu_follows_tab_step`: the tab is selected as always and the menu follows:
  on an AI's tab it opens keyed, the shown session lit; elsewhere none. This lasts while Command stays held (Glenn,
  2026-12-04: "for each AI tab you select, open its session menu too when selected").
- A modifier alone passes. Every other key (plain Left and Right too), text, paste and composition is taken.

**Pointer.** Moving lights the row under it; a keyed menu keeps its light off the rows. Press and lift on a row picks
it. A press off the rows closes. From the tab press: mostly down past `account_menu.tab_move_threshold` the press is the
menu's; mostly sideways it closes and becomes the tab's drag. A click that never went onto the menu leaves it open.

**Touch screens.** The pointer never opens it (keys only, from a hardware keyboard); any press closes it
(`view.cpp:9711-9721`).

**Closes also** when its tab leaves the front, a secret ask appears, or help opens (`view.cpp:7244-7249`).

**Sounds.** `sounds.session_menu_open` on open. `sounds.step` when the light moves (only when it moves: Glenn,
2026-12-04: "if i go up/down in the menu, but no selection is change, do not play the tink sound") and when the pointer
reaches a new row. `sounds.confirm` on every pick, the shown session and a one-row menu included. Escape:
`sounds.menu_close`, which has no slot in config.json and is silent. A followed tab key plays the tab cue alone.

### Touch account menu

**What.** The menu under the active AI's tab on a touch screen (`accountDropMenu` `view.cpp:7336`; `AccountMenuGesture`
`src/account_menu.h`; `routeAccountMenu` `view.cpp:9918`). On a phone the AI's name at the top of its page is the
anchor (`view.cpp:1149`).

**When.** iOS and Android (`View::touchScreen`): the second press of a double tap on the active AI's tab, with accounts
to show and no dialog, secret, picker or choice up. It shows while that finger is down.

**Rows** (`accountMenuRows`; `addKeyRows` `view.cpp:9589`): the signed-in accounts in server order, the current marked;
`ui_text.sign_in_another`; then, each while its key is bound (`touchShortcut`, `src/touch_keys.h:33`), in
`kTouchMenuKeys` order: `ui_text.hide_mode_item` (marked while on); `ui_text.model_item` with `{model}` (or
`model_item_unknown`); `ui_text.effort_item` with `{effort}` (or `effort_item_unknown`).

**Look.** As the session drop menu without the light; the mark after the text.

**Gesture.** Slide onto a row and lift to choose. Lift elsewhere: closes, no change. Mostly sideways past
`account_menu.tab_move_threshold` first: closes and becomes the tab's drag. A second finger or a system cancel closes.

**Choose.** Another account: `sounds.confirm`, switch. The current one: nothing. Sign-in row: the /account card. A key's
row: its binding runs next frame as one press.

**Sounds.** `sounds.menu_open` on open (no slot in config.json: silent); `sounds.step` on a new row; `sounds.confirm`.

### Phone menu

**What.** The phone form's full-screen list of tabs (`phoneMenu` `view.cpp:986`; `phoneBack` `view.cpp:1118`; `_phone`
`window.star:844`). Chosen by the idiom "phone", so Android phones get it too (AGENTS.md "Phones and tablets": "The form
factor decides, never the operating system").

**When.** On a phone the strip is hidden; the list shows while `ui.menu` (at launch, and after the back chevron).

**List.** A finger-scrolled column, left-aligned, `phone list row gap` apart, padded `phone list padding`. Rows: the tabs
by `phone.menu_kinds` (each kind in strip order, unlisted kinds last), each a large ghost button `phone row height`
tall, the title in the Title role; then `menu_rows`: "New terminal" while the window can open terminals, then "Hide
mode" (window.star literals, `window.star:860-861`). No tabs: a C++ line says the server sends them once reached.

**Taps.** A tab row selects it and leaves the list. "New terminal" opens one and leaves. "Hide mode" toggles and stays,
showing `account_menu.mark` in `account_menu.mark_ink` while on. A tap that became a drag picks nothing.

**Back bar.** A back chevron (icon only) at the left and the tab's title centred on the window (Heading), clear of the
chevron by `phone back room` each side, cut with "…" to fit. The chevron returns to the list. The title anchors the
touch account menu.

**Sounds.** A tab chosen plays `sounds.tab`, as any tab change.

### Model and effort pickers

**What.** A centred list of the AI's models or the current model's efforts, drawn as the account selector
(`window.star:1042-1081`; `selectorAction`, `view.cpp:1337`). AGENTS.md: "Command-M opens the selected AI's model picker
and Command-E its effort picker, on its open prompt".

**When.** On an AI's tab, prompt open, no account picker: a `model_effort_keys` chord (the draft stays and returns after),
or Enter on a draft of `/model` or `/effort` alone (the draft goes). On touch screens, the touch menu's rows. Closes if
its tab leaves the front or a secret ask appears.

**Rows.** A heading (window.star literal), then the catalog's models (no "default"), a model that resolves to another
shown "value → target", or the current model's efforts; none: one literal line (`window.star:1064`). Lit at opening: the
current model or effort (else the catalog's default effort), else the first.

**Keys** (all bindings but `select_tab` removed, `window.star:1071`): Up and Down light previous and next, wrapping; the
picker's own chord lights the next, wrapping; the other picker's chord switches picker; Enter chooses; Escape
(`picker:close`) closes, nothing chosen, the draft as it was.

**Choose.** `sounds.confirm`; the draft becomes "/model value" or "/effort value" and is entered as Enter enters it (the
server decides); the earlier draft returns.

**Clicks.** A row chooses. A finger tap outside: as Escape. A mouse click outside: nothing.

**Sounds.** `sounds.dialog` on open; `sounds.step` on a move; `sounds.confirm`; `sounds.cancel` on Escape or a tap
outside.

## 5. Bars (T6)

### Find bar

**What.** A row over an AI tab's transcript: a field, a count, two step buttons (`findBar`, `view.cpp:4016`). Not a
modal.

**When.** `find_keys` open on an AI's tab with the prompt open (`window.star:1155-1157`); it opens focused, its text
selected. Closes when another tab comes in front (`view.cpp:7930-7933`).

**Look.** Placed above the transcript (`window.star:1162-1164`): a row, `find bar gap`, padding `find bar padding top
and bottom` and `ui_style.column_inset` at the sides. The field (`find field width`); the count in BodySmall, status
tone: empty with no query, `ui_text.find_none`, else `ui_text.find_count` (or `find_count_loading` while history
loads) with `{current}` and `{total}` (ending "+" past `kMaxMatches`); then ghost small buttons `ui_text.find_previous`
and `ui_text.find_next`. Matches are lit in `ui_colors.find_match`, the current one in `ui_colors.find_current`.

**Keys** (`find_bar_keys`, bound last so they win, `window.star:1158-1161`): next, previous, close. Plain Up and Down
leave account switching. `find_keys` next and previous step too. Typing edits the query and searches again. Steps wrap
(`src/transcript_find.cpp:157-167`).

**Clicks.** The buttons step. Closing returns the focus to the prompt. **Sounds.** None.

### Phone terminal key row

**What.** Keys a phone keyboard lacks, under a remote terminal's screen (`src/remote_terminals.cpp:221-247`).

**When.** iOS only (`RemoteTerminals`, `src/main_ios.cpp:403`), on a terminal tab.

**Look.** A wrapping row (`key row gap`, `key row padding`) of large buttons, `key caps` in order (C++ literal labels), a
spacer, then close at the right end. Caps are disabled while the terminal is not running.

**Taps.** esc, tab and the arrows send that key. ctrl latches Control for the next key (from the row or the keyboard),
shown selected while latched, then drops. close ends the shell and closes the tab, as Command-W.

### Attachment tray

**What.** Files and images waiting above the prompt (`attachmentStrip`, `view.cpp:1656`).

**When.** While the active tab has pending attachments.

**Look.** `prompt_style.width` wide, on the prompt's left edge, wrapping, gaps `ui_style.footer_padding` across, down and
below. At most `ui_style.attachment_stamp_stack` stamps, the newest, each `ui_style.attachment_stamp_size` square: an
image its own bubble (cover-fit, corners `transcript_style.radius` capped at a quarter of its side, no frame); another
file a document glyph; loading a dotted glyph (faint); failed a warning glyph (danger); a glyph is half the stamp in a
`prompt_style.fill` frame with a `prompt_style.border` hairline at `ui_style.output_border_width`. Beyond the stack,
`ui_text.attachment_more` with `{count}` (Meta). Under the row, per failure, `ui_text.attachment_failed` with `{reason}`
(BodySmall, danger). No names or sizes.

**Keys and clicks.** A click on a stamp does nothing (Glenn, 2026-12-03, `view.cpp:1653`: "please don't do that.").
`ui_keys.remove_attachment` with the caret at the prompt's start removes the newest (`view.cpp:6627-6632`). The
clear-draft binding removes all.

### Voice and mic controls

**What.** The phone's microphones (`menuTalk` `view.cpp:1073`; `promptMic` `view.cpp:1748`; docs/voice.md).

**When.** iOS only (`VoiceWindow`, `src/main_ios.cpp:765`), while `phone.voice`. The prompt mic hides while the list
shows or a picker or selector has the input.

**List talk area** (bottom of the phone menu, centred, `phone talk area padding`): while listening, what is heard
(Body); else after a turn, the line naming who it went to (BodySmall), the reply's last `kTail` bytes after "…"
(Body), and a small ghost "Open {AI}" button (C++ literal, right chevron) that opens that AI's tab; else the last line
(BodySmall). Then the mic: Primary, large, icon Stop while listening else Audio, selected while listening, its label by
state (C++ literals).

**Prompt mic.** Ghost, medium, at the right end of the prompt's box (`prompt mic size`); icon Stop while listening else
Audio; selected while listening or asking permission.

**Taps.** Either presses the voice turn (`VoiceTurn::press`, `src/voice/voice_turn.cpp:67`): idle, it asks permission the
first time, then listens; listening, it stops and finishes.

## 6. Per platform

| surface | macOS | Linux | Windows | iOS | Android |
|---|---|---|---|---|---|
| policy modals, help, selectors, pickers | yes | yes | yes | yes | yes |
| Prax dialogs placed | centred | centred | centred | top | top |
| lock screen | `--locked` fixture | fixture | fixture | live, Tap words | none |
| server dialog | none | none | none | no server named | no server named |
| session menu by pointer | yes | yes | yes | no (keys) | no (keys) |
| touch account menu | no | no | no | yes | yes |
| phone menu and back bar | no | no | no | phone idiom | phone idiom |
| terminal key row | no | no | no | yes | no |
| voice and mic | no | no | no | yes | no |
| help key names | Mac | PC | PC | Mac | Mac |
| help esc key by finger | no | no | no | no hardware keyboard | no hardware keyboard |
| finger tap outside a selector | no | no | no | yes | yes |

The session menu stops following tab keys when `PrAppKey_Meta` goes down or up (`view.cpp:9752`); off macOS Command is
Alt (`src/style.h`), so letting go of Alt may not end it there (see Undetermined).

## 7. Disagreements

1. `message_card.fill`: "#303030" at config.json vs `0xffffff` at `src/window_app.h:176` (C++ fallback).
2. `message_card.ink`: "#ffffff" at config.json vs `0` at `src/window_app.h:177`.
3. `message_card.side_extension`: 20 at config.json (and `accounts.star:9`) vs `0` at `src/window_app.h:182`.
4. `centered_account_menu`: true at config.json vs False at `window.star:1006` and false at `src/window_app.h:355`.
5. `sign_in_on_select`: true at config.json vs False at `window.star:1007` and `accounts.star:29`, false at
   `src/window_app.h:356`.
6. Help layout, 13 values, `window.star:_HELP_LAYOUT` vs `src/help_sheet.h:49-53`: title_size 26 vs 36, intro_size 20
   vs 22, section_size 23 vs 27, line_height 1.35 vs 1.4, row_gap 0.25 vs 0.45, heading_gap 0.35 vs 0.55, group_gap 1.0
   vs 1.6, section_gap 0.5 vs 0.9, intro_gap 1.1 vs 2.2, margin 1.3 vs 2.0, column_gap 2.0 vs 2.6, key_gap 0.8 vs 1.1,
   max_columns 3 vs 4.
7. Help colours, `window.star:411-419` (OKLCH) vs `src/help_sheet.h:65-67` (sRGB): background, title, intro, section,
   heading, key_fill and rule differ by up to 0.024 a channel once converted; key and text agree.
8. Disconnected card: the comment at `view.cpp:8380` ("Still: no pulse, no motion, nothing that asks for another frame")
   and AGENTS.md ("one still card … It never blinks") vs code: `modalOutline(card)` (`view.cpp:8385`) pulses and asks
   for frames while `transcript_style.idle_animations` is true (config.json) and reduced motion is off.
9. Picker placement: AGENTS.md ("Menus anchored to a control (the account menu under a tab, the model and effort pickers
   on the prompt) stay anchored") vs code: the pickers are drawn by `accountSelector` in `popupLayer`, centred on the
   whole window (`view.cpp:1494`).
10. Sign-in card: AGENTS.md ("a centered opaque rounded white card", "the white card with large black text") vs
    config.json `message_card.fill` "#303030" and `message_card.ink` "#ffffff"; and with `centered_account_menu` true the
    `sign_in` card is never drawn (`view.cpp:1576-1579`): the signed-out card is the Account selector.
11. /account card pick: AGENTS.md ("accepting (… a pick in the account or secret dialog) plays `sounds.confirm`") vs code:
    a pick in `account_modal` runs `selectorAction("login:…")` → `selectAccount` → `startLogin`, none of which plays a
    cue (`view.cpp:1374-1376`, `frame_host.cpp:1369`). The signed-in accounts dialog does play it (`view.cpp:7462-7463`).
12. Press outside Prax dialogs: AGENTS.md ("backing out (Escape, a press outside) `sounds.cancel` once") vs code: the ask
    card, vault pages, server dialog, accounts dialog and /account card close through Prax with no cue
    (`view.cpp:6954-6960`, `:7000-7005`, `:7413-7420`, `:7759-7763`). Only the policy modal plays it (`view.cpp:7695-7697`).
13. `cancel_cue`: `src/window_app.h:63` ("whether no (Escape, a press outside) plays the cancel cue") vs `dismissModal`,
    which plays `sounds.cancel` on Escape whatever `cancel_cue` says (`view.cpp:10089-10094`). And `answerModal` quotes
    Glenn, 2026-12-04, "Archive session popup, don't play anything on exit (esc)" (`view.cpp:9524-9525`) while the shipped
    `archive_session` keeps `cancel_cue` True (`window.star:251`, `:265`).
14. Help close keys: comment at `frame_host.cpp:2745` ("Escape and the help keys close it") vs `helpInput`: only
    `ui_keys.dismiss` closes (`view.cpp:10149-10157`).
15. Session menu wrap: `src/session_menu.h:15-16` ("move the light one row a press, wrapping at the ends") vs
    `ui_flags.session_menu_wrap_sessions` false: it stops at the ends.
16. Command-Up/Down repeat: `window.star:733` ("One step a press (not in repeating_keys)") vs `routeSessionMenu`: with
    the menu open, a held previous_session or next_session chord is a step key and repeats under
    `ui_flags.session_menu_repeats` (`view.cpp:9799-9824`).
17. Lock keys: `lockScreen` acts on `ui_keys.confirm` and `ui_keys.dismiss` (`view.cpp:7165-7167`) vs `lockScreenTakes`,
    which lets only plain Enter and plain Escape through (`frame_host.cpp:2484-2486`): a rebinding never reaches it.
18. Modal Enter: `ui_keys.confirm` "Enter" (config.json) vs the policy modal's yes, hard-coded `PrAppKey_Enter` with no
    modifiers (`frame_host.cpp:2756-2758`).
19. Mark place: `src/account_menu.h:130` ("shown before the current account") vs the menus, which draw it after the text
    (`view.cpp:7324`, `:7372`).

## 8. Undetermined

- Whether a mouse press outside `prKitDialog` (vault pages, server dialog, accounts dialog) closes it. Comments say "a
  press outside" (`view.cpp:6955`); `tests/window/test_modal_escape.cpp:436-520` tries finger taps only; the policy
  modal's mouse press is tested (`:389`). Prax's source is not in the repository.
- How Enter picks the /account card's lit row: no window binding runs while an account dialog is up
  (`view.cpp:7076-7078`, `frame_host.cpp:2787-2788`), so it is Prax's activation of the focused row (`view.cpp:1558-1562`).
- Whether Prax's modal cover, dimmed by `dimDialogBackdrop` (`view.cpp:1457-1468`), covers the tab strip.
- Whether Prax reports the PC's Alt as `PrAppKey_Meta`, which decides whether the session menu's following ends on
  letting go of Command off macOS (`view.cpp:9752`).
- The modal outline's exact colour and pulse: the caret's lamp (`scannerLamp`, `pipPulse`), owned by the prompt and
  motion parts.
