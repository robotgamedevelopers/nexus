# 02 Words, part A

This part is in two files. Part A (this file): conventions, sign-in, lock, accounts, model and effort, sessions,
prompt, attachments, transcript notices, server lines. Part B (02-words-b.md): find bar, secrets, connection, service
tabs, dashboard, terminals, phone and voice, notifications, launch, window commands, help sheet, clock.

This part holds every sentence, label, caption, problem line, notification and menu text the vanilla client window
shows, with its exact shipped value. Glyphs (marks, arrows used as icons) are in 03-chrome-roles-glyphs-b.md; key names on
the help sheet (`window.star:_HELP_KEY_NAMES`) and every card's layout, radius and keys are in 07-cards-menus-bars-a.md;
keys elsewhere are in 05-prompt-entry.md and 10-keys-behaviour-a.md. This part draws no shape of its own, so it names no
corner radius; each word's container (card, bubble, bar) is drawn by the part named beside it.

Line numbers: v1.0.19 (commit 8ed00239, the build that is live). Values are v1.0.19's. Where `origin/main` has merged a
change to a value, a "Merged, not yet live:" note follows the item. A Starlark or config.json change after v1.0.19 may
already be live by client hot reload (we cannot tell); those notes say so.

Terms used here:

- **Tab**: one page of the window, named in the tab strip: an AI's tab (its conversation), the dashboard, a terminal.
- **Transcript**: the column of bubbles in an AI's tab. A **notice** is a one-line bubble the window or server puts there.
- **Prompt**: the text field under the transcript; its text is the **draft**.
- **Problem line**: one short line the window shows above the prompt saying why a key or command did nothing. The next
  key clears it (05-prompt-entry.md).
- **Card**: a rounded panel over the dimmed window (07-cards-menus-bars-a.md).
- **Whole-window line**: one centred line in place of a tab's content (connecting, a terminal's or dashboard's problem).

The owner's rule over every fixed line (AGENTS.md, owner, 2026-12-02: "Please simplify text.", "SHORT ALWAYS"): "verb
and object, no articles, no possessives, no trailing explanation ... on the help sheet and in every fixed line nexus
shows."

## How words reach the window

The window gets its words from the client policy. `config.json`'s `ui_text` object (117 keys in v1.0.19) is passed
through unchanged by `window.star:909` and read by the window at `src/window_app.cpp:714`. The window's compiled
fallback (`src/ui_settings.h:30`, struct `UiText`) is generated from the same config.json by `cmake/ui_defaults.cmake`,
so no `ui_text` fallback differs from the shipped value. A person changes any of them with `ui_text.<key>`.

A `{name}` field is filled in one pass by `uiFormat` (`src/ui_settings.h:69`). There are no plural forms. Other config
word groups: `close_session`, `driver_messages`, `tab_labels`, `clock`, `transcript_style.compaction`,
`transcript_style.tool_previews`. `help.*` and `account_auto_label` are read by window.star with a Starlark default;
the shipped config has neither key.

Words written into window.star with no config key, and words in C++, are not yet configurable. A fork edits
window.star; a C++ word needs a code change.

Table columns: **key** is the config path, `window.star:<name>` for a Starlark literal, or
`const:<file>:<line>:<name>` for a C++ literal. **value** is exact. A joined sentence is written as quoted literal
parts and `<inserted value>` parts joined by `+`. **source** is `config.json` or `file:line`. **configurable** is
`yes` (the key column is the config key), or `no` (listed under "Not yet configurable").

## Sign-in

An AI's account can be signed out. Its tab then shows the account card (07-cards-menus-bars-a.md) titled
`ui_text.account_title`, with one row per account; Up and Down move, Enter signs in to the lit row, a click does the
same. While a sign-in runs, one line under the card says how it goes: what to do next, or why the sign-in page did not
open. These lines are for the person who started the sign-in, in the tab that started it. A secret-ask card (Secrets)
asks for a pasted sign-in code when the provider gives one.

### `ui_text` sign-in words

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.sign_in_title` | "Sign in" | config.json | yes |
| `ui_text.sign_in_action` | "Sign in to {account}" | config.json | yes |
| `ui_text.sign_in_hint` | "Press Enter or click to sign in." | config.json | yes |
| `ui_text.sign_in_locked` | "Unlock nexus to sign in." | config.json | yes |
| `ui_text.sign_in_other_tab` | "Continue this sign-in in the tab that started it." | config.json | yes |
| `ui_text.sign_in_other_window` | "This sign-in is open in another nexus window." | config.json | yes |
| `ui_text.sign_in_opening` | "Opening the sign-in page…" | config.json | yes |
| `ui_text.sign_in_bad_address` | "The sign-in address failed validation." | config.json | yes |
| `ui_text.sign_in_server_machine` | "Open nexus on the server machine to sign in." | config.json | yes |
| `ui_text.sign_in_callback_gone` | "The sign-in callback is no longer waiting. Retry when this attempt ends." | config.json | yes |
| `ui_text.sign_in_code_name` | "sign-in code" | config.json | yes |
| `ui_text.sign_in_code_hint` | "Paste the code here" | config.json | yes |

- `sign_in_title`: the account dialog's title when it picks a slot to sign in to (`src/view.cpp:7390`).
- `sign_in_action`, `sign_in_hint`: the older sign-in card's button and the line under it (`src/view.cpp:1588`,
  `:1598`); `{account}` is the account's label, else its name. That card shows only with `centered_account_menu` false;
  vanilla ships it true, so vanilla shows the account card instead.
- `sign_in_locked` to `sign_in_callback_gone`: why a clicked account's sign-in page did not open, tested in table order
  (`src/frame_host.cpp:429-458`).
- `sign_in_code_name`, `sign_in_code_hint`: the code ask card's subject and its one line (`src/frame_host.cpp:841-842`).

### Sign-in lines held in C++

| key | value | source | configurable |
|---|---|---|---|
| `const:src/frame_host.cpp:259:device-code` | "Enter the code " + `<code>` + " on the " + `<provider>` + " page that opened, and approve it there. nexus finishes signing in by itself." | src/frame_host.cpp:259 | no |
| `const:src/frame_host.cpp:263:providers` | "Claude", "Antigravity", "Grok", "Muse", "Codex" (claude, antigravity, grok, muse, codex) | src/frame_host.cpp:263-267 | no |
| `const:src/frame_host.cpp:289:not-a-code` | "That is not a sign-in code. Paste the code the sign-in page shows, on one line." | src/frame_host.cpp:289 | no |
| `const:src/frame_host.cpp:303:code-submitted` | "Code submitted. Waiting for " + `<provider>` + " to finish signing in…" | src/frame_host.cpp:303 | no |
| `const:src/frame_host.cpp:480:forward-failed-why` | "nexus could not open the sign-in connection: " + `<missing>` + "." | src/frame_host.cpp:480 | no |
| `const:src/frame_host.cpp:482:forward-failed-codex` | "nexus could not open the sign-in connection. Check SSH to the server and close any other Codex login using port 1455, then click your account again." | src/frame_host.cpp:482 | no |
| `const:src/frame_host.cpp:483:forward-failed` | "nexus could not connect to the private sign-in page over SSH. Click the account to retry." | src/frame_host.cpp:483 | no |
| `const:src/frame_host.cpp:520:bad-address` | `<account>` + "'s sign-in address failed validation. Restart sign-in on the server." | src/frame_host.cpp:520 | no |
| `const:src/frame_host.cpp:565:waiting-page` | "Waiting for the " + `<provider>` + " sign-in page from the server. If none opens, " + "open nexus on the server machine to sign in." | src/frame_host.cpp:565 | no |
| `const:src/frame_host.cpp:667:code-unfinished-claude` | "Claude did not complete sign-in after you submitted the code. Click your account to open a fresh Claude sign-in page." | src/frame_host.cpp:667 | no |
| `const:src/frame_host.cpp:669:code-unfinished-other` | "Antigravity did not complete sign-in after you submitted the code. Click your account to open a fresh Google sign-in page." | src/frame_host.cpp:669 | no |
| `const:src/frame_host.cpp:1083:switching` | "Switching accounts. Your draft is kept." | src/frame_host.cpp:1083 | no |
| `const:src/frame_host.cpp:1091:reconnect-draft` | "Reconnect to the nexus server to sign in. Your draft is kept." | src/frame_host.cpp:1091 | no |
| `const:src/frame_host.cpp:1099:server-machine-draft` | "Open nexus on the server machine to sign in to " + `<account name>` + ". Your draft is kept." | src/frame_host.cpp:1099 | no |
| `const:src/frame_host.cpp:1104:other-window` | "This sign-in is open in another nexus window." (also `:1303`) | src/frame_host.cpp:1104 | no |
| `const:src/frame_host.cpp:1108:other-tab` | "Continue this sign-in in the tab that started it." | src/frame_host.cpp:1108 | no |
| `const:src/frame_host.cpp:1117:waiting-server` | "Waiting for the server to open sign-in…" | src/frame_host.cpp:1117 | no |
| `const:src/frame_host.cpp:1123:signing-in` | "Signing in to " + `<label or name>` + "…" (also `:1313`) | src/frame_host.cpp:1123 | no |
| `const:src/frame_host.cpp:1270:reconnect` | "Reconnect to the nexus server to sign in." | src/frame_host.cpp:1270 | no |
| `const:src/frame_host.cpp:1298:server-machine` | "Open nexus on the server machine to sign in to " + `<label or name>` + "." | src/frame_host.cpp:1298 | no |
| `const:src/frame_host.cpp:1398:did-not-finish` | "The sign-in to " + `<label or name>` + " did not finish. Retry /select for this account." | src/frame_host.cpp:1398 | no |

- `<provider>` is the display name from `:263-267`; a provider not listed shows its id.
- `:1083`-`:1123` answer a row chosen on the card; `:1270`-`:1313` answer `/select <email>`. `code-submitted`,
  `switching`, `waiting-server` and `signing-in` are progress lines: they show while the step runs and end at the next
  action or when the sign-in is answered.
- `:666-670`: any provider other than "claude" gets the Antigravity/Google sentence (Disagreements).
- Merged, not yet live (#1005, 7bb1eccb): `code-submitted`, `switching`, `waiting-server` and `signing-in` are removed;
  the card says nothing while a sign-in starts. #973: `did-not-finish` says "Retry /account for this account."

### Sign-in callback gate (`src/signin_gate.cpp`)

When the window cannot receive a sign-in's callback on this machine, the gate's reason becomes the sign-in line as
given. These start lower-case and end with no full stop, unlike the other sign-in lines.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/signin_gate.cpp:187:no-sockets` | "the sockets could not be started" | src/signin_gate.cpp:187 | no |
| `const:src/signin_gate.cpp:195:no-callback` | "the sign-in's callback cannot be received on this machine: " + `<why>` (`:206` adds "[::1] " before `<why>`) | src/signin_gate.cpp:195 | no |
| `const:src/signin_gate.cpp:234:callback-stopped` | "the sign-in's callback stopped being received: " + `<error>` | src/signin_gate.cpp:234 | no |
| `const:src/signin_gate.cpp:43:error-n` | "error " + `<n>` | src/signin_gate.cpp:43 | no |
| `const:src/signin_gate.cpp:97:socket` | "socket: " + `<error>` | src/signin_gate.cpp:97 | no |
| `const:src/signin_gate.cpp:112:port` | "port " + `<port>` + ": " + `<error>` | src/signin_gate.cpp:112 | no |

## Lock screen

When nexus locks (sleep, screen lock, idle, going to the background), the window hides everything behind the lock card
(07-cards-menus-bars-a.md): a title and one line. Return or a click on the line asks the system to unlock (Touch ID,
Windows Hello); on touch, a tap. The title changes while the system prompt is up, and the line says why it locked or
why the unlock failed.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.lock_title` | "nexus is locked" | config.json | yes |
| `ui_text.lock_title_prompting` | "nexus is waiting for you" | config.json | yes |
| `ui_text.lock_prompting` | "Confirm it is you with {method}." | config.json | yes |
| `ui_text.lock_again_key` | "Press Return or click here to unlock with {method}." | config.json | yes |
| `ui_text.lock_again_tap` | "Tap to unlock with {method}." | config.json | yes |
| `ui_text.lock_sleep` | "Locked when this computer went to sleep. {again}" | config.json | yes |
| `ui_text.lock_screen_lock` | "Locked when the screen locked. {again}" | config.json | yes |
| `ui_text.lock_session_switch` | "Locked when another user session took the screen. {again}" | config.json | yes |
| `ui_text.lock_background` | "Locked when nexus went to the background. {again}" | config.json | yes |
| `ui_text.lock_idle` | "Locked after a while without use. {again}" | config.json | yes |
| `ui_text.lock_detail` | " ({detail})" | config.json | yes |
| `ui_text.lock_failed` | "Not unlocked: {method} did not confirm you{detail}. {again}" | config.json | yes |
| `ui_text.lock_cancelled` | "Not unlocked: the prompt was cancelled{detail}. {again}" | config.json | yes |
| `ui_text.lock_unavailable` | "Not unlocked: {method} is not available{detail}. Set it up in the system's settings, then {retry}" | config.json | yes |
| `ui_text.lock_retry_key` | "press Return or click here." | config.json | yes |
| `ui_text.lock_retry_tap` | "tap here." | config.json | yes |
| `ui_text.lock_method_macos` | "Touch ID or your password" | config.json | yes |
| `ui_text.lock_method_windows` | "Windows Hello" | config.json | yes |
| `ui_text.lock_method_linux` | "your desktop's own screen lock" | config.json | yes |
| `ui_text.lock_method_ios_face_id` | "Face ID or your passcode" | config.json | yes |
| `ui_text.lock_method_ios_touch_id` | "Touch ID or your passcode" | config.json | yes |
| `ui_text.lock_method_ios_passcode` | "your passcode" | config.json | yes |
| `const:src/lock_linux.cpp:18:no-unlock` | "nexus has no unlock of its own on Linux: the signed-in desktop session is the access control" | src/lock_linux.cpp:18 | no |
| `const:src/lock_win.cpp:64:no-window` | "no window to ask over" | src/lock_win.cpp:64 | no |
| `const:src/lock_win.cpp:85:result-n` | "result " + `<n>` | src/lock_win.cpp:85 | no |
| `const:src/lock_win.cpp:94:error-code` | "error " + `<code>` | src/lock_win.cpp:94 | no |
| `const:src/lock_mac.mm:58:no-way` | "no way to authenticate" (also `src/lock_ios.mm:51`) | src/lock_mac.mm:58 | no |
| `const:src/lock_mac.mm:67:system-reason` | @"unlock nexus" (`src/lock_win.cpp:73`: L"unlock nexus") | src/lock_mac.mm:67 | no |
| `const:src/lock_ios.mm:60:system-reason` | @"Unlock nexus" | src/lock_ios.mm:60 | no |

- Title: `lock_title_prompting` while the system prompt is up, else `lock_title` (`src/client_lock.cpp:60`).
- Line: while prompting, `lock_prompting`; else the reason's sentence (`src/client_lock.cpp:78-85`) with `{again}` =
  `lock_again_tap` on touch, else `lock_again_key`; `{retry}` likewise; `{detail}` = `lock_detail` around the
  system's detail, or nothing (`:69-73`). The C++ details above and the system's own error text fill `{detail}`.
- `{method}`: macOS `src/lock_mac.mm:49`, Windows `src/lock_win.cpp:56`, Linux `src/lock_linux.cpp:14` (always
  unavailable, with `no-unlock`), iOS by the device's biometry (`src/lock_ios.mm:38-40`). Android: Undetermined.
- `system-reason`: the words inside the operating system's own authentication dialog.

## Accounts

An AI's tab has an account. `/account` opens the account dialog listing the AI's signed-in accounts plus a row to log
in to another; `/select <email>` switches to one; `/logout` asks before signing out. Up, Down, Enter and Escape move,
choose and close (`account_picker_keys`, 07-cards-menus-bars-a.md); a click or tap also chooses. When the AI runs out of
its model's credits, a limit choice panel offers another account or model with two buttons, each also on a key.

### Account dialog, rows and refusals

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.account_title` | "Account" | config.json | yes |
| `ui_text.no_linked_accounts` | "No accounts are linked to this AI." | config.json | yes |
| `ui_text.no_signed_in_account` | "{ai} has no signed-in account." | config.json | yes |
| `ui_text.sign_in_another` | "Log in to a new account…" | config.json | yes |
| `ui_text.open_ai_account` | "Open an AI's tab to choose its account." | config.json | yes |
| `ui_text.connect_choose_account` | "Connect to the nexus server to choose an account." | config.json | yes |
| `ui_text.account_switch_pending` | "{ai} has no accounts on this server, or a switch is on its way." | config.json | yes |
| `ui_text.select_usage` | "Use {command} followed by one account email." | config.json | yes |
| `account_auto_label` | "auto" | window.star:921 | yes |
| `const:src/account_menu.h:102:no-such-account` | "No account " + `<typed>` + " here. " + ("This AI has no accounts." or "Accounts: " + `<rows joined by ", ">`) | src/account_menu.h:102 | no |
| `const:src/account_picker.h:49:auto-clash` | `<label>` + " (account)" | src/account_picker.h:49 | no |

- `account_title`: the dialog's title (`src/view.cpp:7390`, `:7431`) and the signed-out card's first row
  (`accounts.star:36`). `no_linked_accounts`: the only row with no accounts (`:7432`). `no_signed_in_account`: the
  dialog's line with none signed in (`:7441`). `sign_in_another`: the last row (`:7323`, `:7336`, `:7355`, `:7370`).
- `open_ai_account`, `connect_choose_account`, `account_switch_pending`: problem lines for an account action off an AI
  tab, while disconnected, or with no rows (`src/view.cpp:9241-9254`).
- `select_usage`: `/select` with more than one word after it (`src/view.cpp:7954`); `{command}` is "/select".
  `no-such-account`: `/select <x>` naming no row (`src/view.cpp:7959`).
- `account_auto_label` (C++ default `src/window_app.cpp:973`, the same): the auto-switching row's label; an account
  labelled the same reads `auto-clash`.
- Merged, not yet live (#973): `/account <email>` replaces `/select <email>`; `{command}` becomes "/account".

### Account caption (not drawn in vanilla)

| key | value | source | configurable |
|---|---|---|---|
| `const:src/frame_host.cpp:1614:caption` | "Account · " + `<label or name>`; auto mode: "Account · " + `<mode>` (+ " (" + `<label>` + ")"); none: "Account · None" or "Account · " + `<label>` | src/frame_host.cpp:1614-1628 | no |

Drawn under the tab strip only with `centered_account_menu` false (`src/view.cpp:2050`).

### Log out

`/logout` with Enter opens a dialog with a title, a question, a smaller line, and two buttons, Cancel and Log out
(`src/view.cpp:7412-7426`; layout and keys in 07-cards-menus-bars-a.md). Log out signs the AI out of the account.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.sign_out_title` | "Log out" | config.json | yes |
| `ui_text.logout_confirmation` | "Sign {ai} out of {account}? This deletes its saved login." | config.json | yes |
| `ui_text.logout_needs_sign_in` | "{ai} will ask you to sign in." | config.json | yes |
| `ui_text.cancel` | "Cancel" | config.json | yes |
| `ui_text.logout_failed` | "Could not sign out. Your account is unchanged." | config.json | yes |
| `ui_text.connect_sign_out` | "Connect to the nexus server to sign out." | config.json | yes |
| `ui_text.enable_sign_out` | "Enable the sign_out operation in the client prompt policy to use /logout." | config.json | yes |
| `const:src/frame_host.cpp:1432:reconnect-sign-out` | "Reconnect to the nexus server before signing out." (also `:1734`) | src/frame_host.cpp:1432 | no |
| `const:src/frame_host.cpp:1437:unconfirmed` | "The server has not confirmed a selected account for this conversation." (also `:1739`) | src/frame_host.cpp:1437 | no |
| `const:src/frame_host.cpp:1449:selection-changed` | "The selection changed. Open /logout in the conversation you want to sign out." | src/frame_host.cpp:1449 | no |
| `const:src/frame_host.cpp:1744:finish-selecting` | "Finish selecting the account before signing out." | src/frame_host.cpp:1744 | no |
| `const:src/frame_host.cpp:1758:use-enter` | "Use Enter in the AI prompt to sign out." | src/frame_host.cpp:1758 | no |

- `sign_out_title` is the dialog's title and its confirm button (`src/view.cpp:7390`, `:7418`); `cancel` the other
  button (`:7417`). `logout_confirmation` is the question, `{ai}` the AI's display name, `{account}` the account
  (`:7413`); `logout_needs_sign_in` the small line under it (`:7414`). `logout_failed`: Log out found nothing to sign
  out (`:7424`).
- `connect_sign_out`: `/logout` while disconnected (`src/view.cpp:5810`, `:9262`). `enable_sign_out`: a policy that
  gives no sign-out operation (`:5817`).
- Merged, not yet live: #996 replaces this dialog with a modal that is the question alone, `ui_text.sign_out_title` +
  " of {account}?" ("Log out of {account}?", `modals.logout.title`), Enter yes and Escape no; `cancel`,
  `logout_confirmation` and `logout_needs_sign_in` are then read nowhere. #990 (fab7e93a, 4badcade): "log out" for
  "sign out" in `selection-changed` ("... you want to log out of."), `use-enter` ("... to log out."),
  `connect_sign_out` ("... to log out."), `logout_failed` ("Could not log out. ..."), `logout_confirmation` ("Log {ai}
  out of {account}? ..."); the config parts may be live by client hot reload (cannot tell).

### Limit choice panel (out of Fable)

When the AI's model runs out of credits, the panel under the transcript asks what to do. Its two buttons name their keys
as the help sheet prints them (Command-Shift-A for the account, Command-Shift-O for the model; `limit_choice_keys`,
10-keys-behaviour-a.md).

| key | value | source | configurable |
|---|---|---|---|
| `window.star:limit.reconnecting` | "Reconnecting to resume the Fable choice…" | window.star:874 | no |
| `window.star:limit.both` | "Out of Fable. Switch to another account or drop to " + `<model>` + "?" | window.star:877 | no |
| `window.star:limit.account` | "Out of Fable. Switch to another account?" | window.star:879 | no |
| `window.star:limit.model` | "Out of Fable. Drop to " + `<model>` + "?" | window.star:881 | no |
| `window.star:limit.none` | "Out of Fable. No other account or model is available." | window.star:883 | no |
| `window.star:limit.account_button` | "Switch to " + `<account>` + "  " + `<key>` | window.star:889 | no |
| `window.star:limit.model_button` | "Use " + `<model>` + "  " + `<key>` | window.star:894 | no |
| `window.star:limit.opus` | "Opus" | window.star:872 | no |

`<model>` is "Opus" for the id "opus", else the id. Two spaces stand before `<key>`. "Fable" is fixed whatever model
ran out.

## Model and effort

`/model` and `/effort` alone (or Command-M and Command-E) open a picker listing what the AI's harness reports; Up, Down,
Enter and Escape move, choose and close (07-cards-menus-bars-b.md). On touch, the account drop menu under the tab holds the
same choices as rows.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.hide_mode_item` | "Hide mode" | config.json | yes |
| `ui_text.model_item` | "Model: {model}" | config.json | yes |
| `ui_text.model_item_unknown` | "Model" | config.json | yes |
| `ui_text.effort_item` | "Effort: {effort}" | config.json | yes |
| `ui_text.effort_item_unknown` | "Effort" | config.json | yes |
| `window.star:picker.heading` | "Model" or "Effort" | window.star:974 | no |
| `window.star:picker.empty` | "No choices reported yet" | window.star:976 | no |
| `window.star:picker.resolved` | `<value>` + " → " + `<target>` | window.star:979 | no |

- `*_item`: rows of the touch account drop menu (`src/view.cpp:9288-9293`); `_unknown` when not known.
- The picker: its heading row, an empty row, and each choice; an alias that resolves to another id reads "alias → id".

## Sessions

An AI's tab shows one session (a conversation with its own transcript on the server); an AI may have several. Command-N
makes a new session of the AI and shows it. The session menu under the tab lists them by a label. `/close` asks, then
closes the session shown. Refusals show as the problem line.

| key | value | source | configurable |
|---|---|---|---|
| `close_session.confirm` | "/close confirm" | config.json | yes |
| `close_session.ask` | "Press Enter to close this session. Its place under the session limit is freed, the server keeps its transcript and never reuses its id, and a new session with this AI starts. Clear the prompt to keep it open." | config.json | yes |
| `ui_text.close_needs_ai` | "Select an AI conversation connected to its server to close its session." | config.json | yes |
| `window.star:close_words` | "Type /close and press Enter: it asks before it closes this session." | window.star:1110 | no |
| `const:src/sync/tab_sessions.cpp:58:unnamed` | "new session" | src/sync/tab_sessions.cpp:58 | no |
| `const:src/sync/tab_sessions.cpp:17:primary` | "The primary conversation is one session." | src/sync/tab_sessions.cpp:17 | no |
| `const:src/sync/tab_sessions.cpp:18:none-yet` | "This tab shows no session to make another of yet." | src/sync/tab_sessions.cpp:18 | no |
| `const:src/sync/tab_sessions.cpp:19:being-made` | "A new session with " + `<ai>` + " is being made." | src/sync/tab_sessions.cpp:19 | no |
| `const:src/sync/tab_sessions.cpp:21:at-most` | "nexus keeps at most " + `<16>` + " sessions open; close one first." | src/sync/tab_sessions.cpp:21 | no |
| `const:src/frame_host.cpp:1940:no-close` | "This tab shows no session the server can close." | src/frame_host.cpp:1940 | no |

- A session's label is its newest person prompt's first non-empty line, cut to `kSessionLabelChars` characters with
  "…" (`src/sync/tab_sessions.cpp:34-52`); with no prompt, `unnamed`.
- `/close` alone puts `close_session.confirm` in the draft and shows `close_session.ask` as a notice; Enter on that
  draft closes (`window.star:1104-1108`). `/close` with other words shows `close_words`. `close_session` is copied in
  `window.star:216-218` (same words; config.json supplies the value).
- `<16>` is `Limits{}.sessions` (`src/sync/hub.h:174`). `<ai>` is the AI's name as the server holds it.
- Merged, not yet live: #996 makes `unnamed` the key `ui_text.session_unnamed` ("new session"), adds
  `ui_text.session_new_prompt` ("Let's begin", sent by itself to a session Command-N made), drops `being-made` (a
  second press says nothing), and adds "Left the new session before it was made: what you entered is held, unsent.",
  "Closed the new session before it was made: ..." and "The new session was not made: what you entered is held,
  unsent.". #944 adds Command-W's "Archive session?" modal and "This tab shows no session that can be archived.". #942
  adds `/name <words>` ("Name session"). #1005 removes the server's closed-session line (Server lines).

## Prompt and sending

These are problem lines for a draft the window would not send, and the line after a lost link.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.prompt_failure` | "Prompt application: {reason}" | config.json | yes |
| `ui_text.prompt_limit` | "draft exceeds the prompt limit" | config.json | yes |
| `ui_text.combined_message_limit` | "The combined message exceeds 32 KB. Shorten the current line before adding it." | config.json | yes |
| `ui_text.cut_prompt` | "{omitted} of {given} bytes were left out: the prompt holds 32 KB." | config.json | yes |
| `ui_text.stop_needs_ai` | "Select an AI conversation to stop its current turn." | config.json | yes |
| `const:src/frame_host.cpp:614:link-cut` | "The link to the server ended before the server acknowledged " + `<n>` + (" action" or " actions") + " from this window; " + ("it" or "they") + " may not have arrived and " + ("was" or "were") + " not sent again." | src/frame_host.cpp:614 | no |
| `const:src/frame_host.cpp:618:one-back` | " The message is back in its tab: check the conversation, then press Enter to send it." | src/frame_host.cpp:618 | no |
| `const:src/frame_host.cpp:619:all-back` | " The messages are back in their tabs: check each conversation, then press Enter to send them." | src/frame_host.cpp:619 | no |
| `const:src/frame_host.cpp:620:some-back` | " The messages among them are back in their tabs: check each conversation, then press Enter to send them." | src/frame_host.cpp:620 | no |
| `const:src/frame_host.cpp:1017:switch-failed` | "The switch did not happen: the message is back in its queue." | src/frame_host.cpp:1017 | no |
| `const:src/frame_host.cpp:1780:no-session` | "No session with " + `<AI>` + " yet: the prompt is kept." | src/frame_host.cpp:1780 | no |
| `const:src/sync/client.cpp:76:too-long` | "This prompt is " + `<n>` + " KiB; the limit is " + `<limit>` + " KiB." | src/sync/client.cpp:76 | no |
| `const:src/frame_host.cpp:1660:goal-stop` | "Reconnect to the server to stop this goal. It may still be running." | src/frame_host.cpp:1660 | no |

- `prompt_failure`: the policy refused the key; `{reason}` is the policy's, else `prompt_limit` (`src/view.cpp:5773`).
  `combined_message_limit`: adding to a held bubble would pass 32 KB (`:5881`). `stop_needs_ai`: `/stop` off an AI tab
  (`:5838`).
- `cut_prompt`: a paste or recall cut to fit (`src/view.cpp:9055`); numbers grouped with "," every three digits
  (`grouped`, `:9013`). "32 KB" is text beside `kPromptBytes` (`src/view.h:1051`, 32768); changing one does not change
  the other.
- `link-cut` is followed by one of the three "back" tails when held prompts came back.
- Merged, not yet live (#998): `ui_text.policy_refused` "Settings edit refused: {why}. The last good settings stay.",
  the problem line for a refused live client-policy edit.

## Attachments

A paste of a file, an image, or 4 KiB or more of text becomes a chip above the prompt (05-prompt-entry.md). These words
name chips past the shown ones, say why one failed, and refuse a paste.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.attachment_more` | "+{count}" | config.json | yes |
| `ui_text.attachment_failed` | "Attachment failed: {reason}" | config.json | yes |
| `ui_text.clipboard_file_failed` | "Could not read {file} from the clipboard." | config.json | yes |
| `ui_text.clipboard_failed` | "Could not read the clipboard." | config.json | yes |
| `ui_text.clipboard_empty` | "No files could be read from the clipboard." | config.json | yes |
| `ui_text.clipboard_size` | "Paste individual files up to 32 MiB each." | config.json | yes |
| `ui_text.clipboard_image_failed` | "The clipboard image could not be read within the 32 MiB limit." | config.json | yes |
| `const:src/main.cpp:467:read-too-big` | `<clipboard_file_failed>` + " Attachments support 32 MiB per file." | src/main.cpp:467 | no |
| `const:src/main.cpp:473:read-gone` | `<clipboard_file_failed>` + " Check that it is still there and readable, and paste it again." | src/main.cpp:473 | no |
| `const:src/frame_host.cpp:1770:uploading` | "An attachment is uploading. Send this bubble when it finishes." | src/frame_host.cpp:1770 | no |
| `const:src/frame_host.cpp:1808:marker` | "[" + (`<name>` or "Pasted") + " (" + `<bytes>` + " bytes) #" + `<id>` + "]" | src/frame_host.cpp:1808 | no |
| `const:src/frame_host.cpp:1854:upload-failed-why` | "Attachment upload failed for " + `<file>` + ": " + `<missing>` + "." | src/frame_host.cpp:1854 | no |
| `const:src/frame_host.cpp:1862:upload-failed` | "Attachment upload failed for " + `<file>` + ". " + (`<server's error>` or "Check the server connection and nexus-receive installation.") | src/frame_host.cpp:1862 | no |
| `const:src/frame_host.cpp:1873:paths-too-long` | "Attachment paths exceed the prompt limit." | src/frame_host.cpp:1873 | no |
| `const:src/frame_host.cpp:2156:ios-no-attach` | "Attaching " + `<name>` + " is not available on iOS yet; nothing was sent." | src/frame_host.cpp:2156 | no |
| `const:src/frame_host.cpp:2163:bad-filename` | "Cannot attach a file with this filename." | src/frame_host.cpp:2163 | no |
| `const:src/frame_host.cpp:2167:staged-limit` | "Attachments support 128 MiB staged at once: send or remove some first." | src/frame_host.cpp:2167 | no |
| `const:src/frame_host.cpp:2200:file-limit` | "Attachments support 32 MiB per file." | src/frame_host.cpp:2200 | no |
| `const:src/frame_host.cpp:2723:paste-limit` | "The paste exceeds the 32 MiB attachment limit." | src/frame_host.cpp:2723 | no |
| `const:src/frame_host.cpp:2724:paste-name` | "pasted.txt" | src/frame_host.cpp:2724 | no |
| `const:src/main.cpp:648:paste-image-name` | "pasted-image.png" | src/main.cpp:648 | no |

- `attachment_more` (`src/view.cpp:1729`); `attachment_failed` on a failed chip, `{reason}` one of the reasons here
  (`:1735`). `clipboard_*`: `src/main.cpp:536-641`.
- `marker`: the line each attached file adds ahead of the prompt text when sent; a large text paste is named "Pasted".
  The AI receives it, and it shows in the person's bubble.
- `ios-no-attach`: iOS builds only (`#if !NEXUS_PROCESSES`).

## Transcript notices

The window's and server's lines inside an AI's transcript. Bubble look is 04-transcript.md.

### Details, bus line, credits, compaction

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.show_details` | "Details" | config.json | yes |
| `ui_text.hide_details` | "Hide details" | config.json | yes |
| `ui_text.bus_label` | "message from {sender}" | config.json | yes |
| `ui_text.credits_out` | "Out of credits" | config.json | yes |
| `ui_text.credits_resets_at` | "Resets at {weekday} {day} {month}, {hour12}:{minute} {ampm}" | config.json | yes |
| `transcript_style.compaction.running` | "Compacting…" | config.json | yes |
| `transcript_style.compaction.done` | "Compacted" | config.json | yes |
| `const:src/sync/mirror.cpp:28:not-shown` | `<n>` + (" earlier entry not shown" or " earlier entries not shown") | src/sync/mirror.cpp:28 | no |

- `show_details` / `hide_details`: a button under a driver's error notice that shows or hides its technical text
  (`src/view.cpp:2001`). A click toggles it; its keyboard path is Undetermined.
- `bus_label`: the line above another AI's bus message (`src/view.cpp:3892`).
- `credits_*`: the out-of-credits bubble's bold first line and its reset time in local time (`src/view.cpp:5410-5412`);
  `{weekday}`, `{month}`, `{ampm}` take `clock.*` names. Owner (AGENTS.md, Glenn 2026-11-30): "show a dark red bubble
  "Out of credits" with bold white text", "Resets at <date and time>".
- `compaction.*`: the compaction bubble while it runs and after; C++ defaults the same (`src/window_app.h:258-259`).
- `not-shown`: top of a transcript the server did not send whole (`src/sync/mirror.cpp:238`).
- The account-switch bubble's words are the server's; the window matches "Switched to " (`src/model.h:27`).

### Tool lines

The one-line summary a tool call shows, by tool name. A tool not listed shows its own summary. The C++ default map is
empty (`src/window_app.h:223`).

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.tool_previews.Read` | "Read {filename}" (also `read_file`) | config.json | yes |
| `transcript_style.tool_previews.Write` | "Write {filename}" (also `write_file`) | config.json | yes |
| `transcript_style.tool_previews.Edit` | "Edit {filename}" (also `MultiEdit`, `NotebookEdit`, `edit_file`) | config.json | yes |
| `transcript_style.tool_previews.delete_file` | "Delete {filename}" | config.json | yes |
| `transcript_style.tool_previews.create_directory` | "Create {filename}" | config.json | yes |
| `transcript_style.tool_previews.ToolSearch` | "Find tool {selection}" | config.json | yes |
| `transcript_style.tool_previews.TaskStop` | "Stop task" | config.json | yes |
| `transcript_style.tool_previews.TaskGet` | "Get task" | config.json | yes |
| `transcript_style.tool_previews.TaskList` | "List tasks" | config.json | yes |
| `transcript_style.tool_previews.TaskOutput` | "Read task output" | config.json | yes |
| `transcript_style.tool_previews.TaskUpdate` | "Update task" | config.json | yes |
| `transcript_style.tool_previews.TaskCreate` | "Create task" | config.json | yes |
| `transcript_style.tool_previews.Monitor` | "Monitor {tail_file}" | config.json | yes |

### Driver messages

When an AI's harness reports a known error, the server words it with these and the window shows it as a notice with the
Details button. Worded by the server policy (`policy/rules/server/conversation.star:171-173`). They use `{AI}`, not
`{ai}`.

| key | value | source | configurable |
|---|---|---|---|
| `driver_messages.conversation_not_resumed` | "{AI}'s {harness} couldn't find the earlier conversation, so it carries on in a fresh one." | config.json | yes |
| `driver_messages.model_unavailable` | "{AI}'s {harness} doesn't offer that model, so it keeps the one it had. /model lists the choices." | config.json | yes |
| `driver_messages.effort_unavailable` | "{AI}'s {harness} doesn't offer that effort level, so it keeps the one it had. /effort lists the choices." | config.json | yes |
| `driver_messages.setting_refused` | "{harness} didn't recognise that setting, so {AI} keeps the one it had." | config.json | yes |
| `driver_messages.image_not_seen` | "{AI} couldn't see the pasted image as a picture and got its file path instead. Paste a smaller image to have it seen." | config.json | yes |
| `driver_messages.extra_usage` | "{AI}'s {harness} account is now using paid extra usage. {AI} carries on." | config.json | yes |

### Reply images

An image path in an AI's reply is drawn as the picture. Until it loads, or when it cannot be shown, a bracketed line
stands in its place.

| key | value | source | configurable |
|---|---|---|---|
| `ui_text.image_more` | "[More images not shown: one reply shows at most {count}.]" | config.json | yes |
| `ui_text.image_named` | "{alt} ({path})" | config.json | yes |
| `ui_text.image_no_session` | "[Image not shown: {image}: this tab has no session yet.]" | config.json | yes |
| `ui_text.image_waiting` | "[Image {image}: asking the server for it.]" | config.json | yes |
| `ui_text.image_not_shown` | "[Image not shown: {image}: {reason}.]" | config.json | yes |
| `ui_text.image_undecodable` | "it did not decode ({status})" | config.json | yes |
| `const:src/reply_images.cpp:46:not-image` | "what came is no image: " + `<why>` | src/reply_images.cpp:46 | no |
| `const:src/reply_images.cpp:52:refused` | "the server refused it and gave no reason" | src/reply_images.cpp:52 | no |
| `const:src/reply_images.cpp:60:unreached` | "the server could not be reached for it (" + `<3>` + " tries)" + (": " + `<why>`) | src/reply_images.cpp:60 | no |
| `const:src/frame_host.cpp:2783:no-server` | "this window has no server to ask for images" | src/frame_host.cpp:2783 | no |
| `const:src/view.cpp:4669:path-inline` | (`<alt>` + " ") + "(" + `<path>` + ")" | src/view.cpp:4669 | no |
| `const:src/chat_markdown.cpp:152:link-url` | " (" + `<url>` + ")" | src/chat_markdown.cpp:152 | no |

- `{image}` is the path, or `image_named` with alt text (`src/view.cpp:2972-3011`). `{count}` is 8
  (`src/reply_images.h:56`). `{reason}` is a C++ reason above or `image_undecodable`.
- `path-inline`: an image path in a non-AI message stays words. `link-url`: a link's address written after its text in
  the plain form (Undetermined).

### `/usage` and cost report

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:76:session-usage` | "Session usage" | src/view.cpp:76 | no |
| `const:src/view.cpp:85:usage-by-model` | "Usage by model" | src/view.cpp:85 | no |
| `const:src/view.cpp:100:api-time` | "API time" | src/view.cpp:100 | no |
| `const:src/view.cpp:101:elapsed` | "Elapsed time" | src/view.cpp:101 | no |
| `const:src/view.cpp:102:code-changes` | "Code changes" | src/view.cpp:102 | no |
| `const:src/view.cpp:107:price-sep` | "  ·  " | src/view.cpp:107 | no |
| `const:src/view.cpp:4554:usage` | "Usage" | src/view.cpp:4554 | no |
| `const:src/view.cpp:4534:api-rate` | "Using API Rate" | src/view.cpp:4534 | no |

A harness cost report (a notice starting "Total cost:", `src/view.cpp:71`) is redrawn as a card: heading
`session-usage`, group `usage-by-model`, and "Total duration (API)", "Total duration (wall)", "Total code changes"
renamed. The subscription grid (a notice starting "**Usage**") gets heading `usage` and footer `api-rate` when the
server sent it. `/info` shows the server's labels only (04-transcript.md).

## Server lines in the conversation

In v1.0.19 the server writes some lines of its own into a session's transcript as notices. The owner's newest ruling
(AGENTS.md, Glenn 2026-12-04: "remove arll these, log only.", "I'm talking only about what i see.") is that the server
writes nothing of its own into a conversation; v1.0.19 differs (Disagreements). Server words are not configurable.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/sync/hub.cpp:505:closed` | "Session " + `<id>` + " was closed. Its transcript is kept on the server; its place is free for a new session." | src/sync/hub.cpp:505 | no |
| `const:src/sync/hub.cpp:1648:compacted` | "Context compacted for the next turn." | src/sync/hub.cpp:1648 | no |
| `const:src/sync/hub.cpp:1761:goal-not-set` | "The goal was not set: it did not reach " + `<ai>` + " (the notice above says why)." | src/sync/hub.cpp:1761 | no |
| `const:src/sync/hub.cpp:1809:old-reminder` | "The old text reminder ended. To set this goal in Codex, enter /goal " + `<goal>` | src/sync/hub.cpp:1809 | no |
| `const:src/sync/hub.cpp:1841:goal-refused` | "The goal command was not taken by " + `<ai>` + "'s harness: " + (`<cause>` or "it gave no reason") | src/sync/hub.cpp:1841 | no |
| `const:src/sync/hub.cpp:2236:ai-removed` | `<ai>` + " was taken out of ais.json (" + `<cause>` + "), so nexus-server stopped any work running in this session and ended its driver. This session, its transcript and its queued prompts are kept, and the queued prompts go on if " + `<ai>` + " is added to ais.json again." | src/sync/hub.cpp:2236 | no |
| `const:src/sync/hub.cpp:2998:sign-in-refused` | "Could not sign in to " + `<account>` + ": " + `<refused>` + "." | src/sync/hub.cpp:2998 | no |
| `const:src/server/drivers.cpp:491:background-ended` | "nexus ended the background work " + `<ai>` + "'s driver had started, with the driver (" + `<what>` + "); " + `<ai>` + " is told at its next prompt." | src/server/drivers.cpp:491 | no |
| `const:src/server/drivers.cpp:1112:old-build` | "This Codex driver is still running an older build. Retry /goal once its replacement starts." | src/server/drivers.cpp:1112 | no |
| `const:src/server/drivers.cpp:1166:goal-not-queued` | "The native goal was not queued: this driver is still running an older build. Retry /goal once its replacement starts." | src/server/drivers.cpp:1166 | no |
| `const:src/server/server.cpp:2465:renewal-deferred` | "The renewal of " + `<account>` + "'s login has not reached Anthropic for " + `<n>` + " minutes; nexus keeps trying, and the login is kept. Check this machine's network." | src/server/server.cpp:2465 | no |
| `const:src/server/supervisor.cpp:762:stopped` | "Stopped." (also `:768`, `:776`, `:1113`) | src/server/supervisor.cpp:762 | no |

- `sign-in-refused` and `renewal-deferred` go to every session on the account (`tellAccount`). The friend notes riding
  on a prompt are also written as a bus entry from "friends" (`src/sync/hub.cpp:1209`, `:1746`).
- Merged, not yet live (#1005, c5f51233, a61c0a16, b3964132): every line in this table becomes one server log line
  and nothing in the transcript.

## Disagreements

1. Server lines in a conversation (`src/sync/hub.cpp:505`, `:1648`, `:1761`, `:1809`, `:1841`, `:2236`, `:2998`;
   `src/server/drivers.cpp:491`, `:1112`, `:1166`; `src/server/server.cpp:2465`; `src/server/supervisor.cpp:762`)
   vs AGENTS.md (Glenn, 2026-12-04): "The server writes nothing of its own into a conversation; it logs" ("remove arll
   these, log only."). Fixed on main by #1005.
2. Sign-in progress captions (`src/frame_host.cpp:303`, `:1083`, `:1117`, `:1123`, `:1313`) and vault progress lines
   (`ui_text.vault_saving`, `vault_opening`, `vault_saved`; `src/frame_host.cpp:800`, `:821`) vs AGENTS.md (Glenn,
   2026-12-01): a sign-in's "card carries no status text" ("Stop showing me status text in the popup"). Fixed on main
   by #1005.
3. "sign out" wording in v1.0.19 (`ui_text.connect_sign_out`, `logout_confirmation`, `logout_failed`;
   `src/frame_host.cpp:1432`, `:1449`, `:1744`, `:1758`; `window.star:137`, `:1116`) vs the owner's ruling (Glenn,
   2026-12-02, #731: "/logout -> Sign out?" / "Log out!"). Mostly fixed on main by #990; `window.star:137` still says
   "signs out" on main.
4. The /logout dialog (`src/view.cpp:7412-7426`: title, question, small line, Cancel and Log out buttons) vs AGENTS.md
   (Glenn, 2026-12-04): "no rounded yes/no buttons", "just the question.", "enter/esc are implicit.". Fixed on main by
   #996.
5. `ui_text.sign_in_server_machine` vs `src/frame_host.cpp:565`, `:1099`, `:1298` (longer forms naming the account).
6. `ui_text.sign_in_bad_address` vs `src/frame_host.cpp:520` (names the account, adds "Restart sign-in on the
   server.").
7. `ui_text.sign_in_other_window` / `sign_in_other_tab` copied as literals at `src/frame_host.cpp:1104`, `:1303`,
   `:1108`; a reworded key does not reach them.
8. `ui_text.connect_sign_out` "Connect to ... to sign out." vs `src/frame_host.cpp:1432`, `:1734` "Reconnect to ...
   before signing out."
9. `ui_text.clipboard_size` vs `src/frame_host.cpp:2200` and `src/main.cpp:467` "Attachments support 32 MiB per
   file." and `src/frame_host.cpp:2723`.
10. `close_session.*` (config.json) copied in `window.star:_CLOSE_SESSION` (`:216-218`); same words; config.json
    supplies the value.
11. `ui_text.image_named` "{alt} ({path})" vs hand-built `src/view.cpp:4669`.
12. `src/account_menu.h:33` `kSignInAnotherRow` copies `ui_text.sign_in_another`, and `account_menu.h:65` builds a row
    from the copy; the drawn dialog rows use the key (`src/view.cpp:7323-7370`).
13. `src/view.cpp:9028` `cutLine` reads compiled `UiText{}.cut_prompt`, not the live key; the window uses the live key
    (`:9055`).
14. "32 KB" in `ui_text.combined_message_limit` and `cut_prompt` vs "32 KiB" (`src/frame_host.cpp:1709`) and "KiB"
    (`src/sync/client.cpp:76`); the text does not follow `kPromptBytes` (`src/view.h:1051`).
15. `ui_text.cut_prompt` has no singular: "1 of 1 bytes were left out".
16. `src/frame_host.cpp:669` calls every non-Claude code-paste provider "Antigravity" and its page "Google".
17. System unlock reason "unlock nexus" (`src/lock_mac.mm:67`, `src/lock_win.cpp:73`) vs "Unlock nexus"
    (`src/lock_ios.mm:60`).
18. Placeholders: `ui_text` uses `{ai}`, `driver_messages` uses `{AI}`.
19. The limit panel says "Fable" and maps only "opus" to "Opus" (`window.star:872-883`), whatever model ran out.
20. AGENTS.md "Fixed text is short, always" (owner, 2026-12-02: "no trailing explanation") vs long shipped lines such
    as `ui_text.restart_unsupported`, `close_session.ask`, `src/frame_host.cpp:201`, `:614-621`.

## Merged, not yet live

Notes stand inline under each item. Pointers: Sign-in (#1005, #973); Accounts (#973, #996, #990); Sessions (#996,
#944, #942, #1005); Prompt and sending (#998); Server lines (#1005). Command-L "Load" (load a session) is PR #986, in
progress (open, unmerged).

## Not yet configurable

Every row marked `no` above. Grouped:

- Sign-in lines: `src/frame_host.cpp:259-1398` (`device-code` to `did-not-finish`); provider names `:263-267`.
- Sign-in gate reasons: `src/signin_gate.cpp:43-234`.
- Lock details and system reasons: `src/lock_linux.cpp:18`, `src/lock_win.cpp:64-94`, `src/lock_mac.mm:58-67`,
  `src/lock_ios.mm:51-60`.
- Account lines: `src/account_menu.h:102`, `src/account_picker.h:49`, `src/frame_host.cpp:1614-1628`,
  `:1432-1758`.
- Limit panel words: `window.star:872-894`.
- Picker words: `window.star:974-979`.
- Session words: `src/sync/tab_sessions.cpp:17-58`, `src/frame_host.cpp:1940`, `window.star:1110`.
- Send and link lines: `src/frame_host.cpp:614-621`, `:1017`, `:1660`, `:1780`; `src/sync/client.cpp:76`.
- Attachment lines: `src/main.cpp:467-648`, `src/frame_host.cpp:1770-2724`.
- Transcript lines: `src/sync/mirror.cpp:28`, `src/reply_images.cpp:46-60`, `src/frame_host.cpp:2783`,
  `src/view.cpp:4669`, `src/chat_markdown.cpp:152`, `src/view.cpp:76-107`, `:4534`, `:4554`.
- Server lines: `src/sync/hub.cpp:505-2998`, `src/server/drivers.cpp:491-1166`, `src/server/server.cpp:2465`,
  `src/server/supervisor.cpp:762`.

## Undetermined

- Android lock words: no Android authenticator in `src/` (only `lock_mac.mm`, `lock_win.cpp`, `lock_linux.cpp`,
  `lock_ios.mm`, `ios_lock.cpp`); whether Android locks and what it names is not determined from `src/main_android.cpp`.
- Server lines beyond the table above (other notices in `src/sync/hub.cpp`, `src/server/*`, `policy/rules/server/*.star`:
  account-switch, sign-in and sign-out notices, `/usage`, `/info`, `/goal` answers, a turn cut short): not catalogued.
- `src/chat_markdown.cpp:152` " (url)": written into a link for the plain/voice form; whether the transcript draws it was
  not traced.
- `src/main.cpp:1829` client bundle note: only for a customized bundle (not vanilla); its words are in
  `policy/stale.h`, not read.
- Whether the Details button (`src/view.cpp:2000-2005`) can take keyboard focus: it is a Prax kit button read by
  `prKitActivated`; whether Prax gives transcript buttons a focus path was not found in `src/`.
