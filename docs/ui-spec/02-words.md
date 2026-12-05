# 01 Words (type T1)

Every sentence, label, caption, problem line, notification text and menu text the client window shows, with the value
vanilla nexus ships. Glyphs (marks, ellipses, arrows used as icons, key-cap symbols) are part T8; keys, layout, colour
and behaviour are other parts, named here only by key.

The owner's rule over all of it (AGENTS.md, owner 2026-12-02: "Please simplify text.", "SHORT ALWAYS"): "verb and
object, no articles, no possessives, no trailing explanation ... on the help sheet and in every fixed line nexus shows."

## How words reach the window

- `ui_text` (116 keys, `config.json`) passes through `window.star:996` unchanged and is read at
  `src/window_app.cpp:845`. Its C++ fallback (`src/ui_settings.h:30`) is generated from the same file by
  `cmake/ui_defaults.cmake`, so no `ui_text` fallback differs. Every key is configurable: `ui_text.<key>`.
- `{name}` fields are filled in one pass by `uiFormat` (`src/ui_settings.h`); there are no plural forms.
- Other word groups: `close_session`, `driver_messages`, `tab_labels`, `clock`, `transcript_style.compaction`,
  `transcript_style.tool_previews` (config.json); `help.*` (Starlark defaults; the shipped config has no `help` key).
- Words in `window.star` are configurable only where a key is named; C++ literals (keyed
  `const:src/<file>:<line>:<name>`) are not configurable.
- Notation for joined sentences: literal parts in double quotes, an inserted value as `<name>`, joined by `+`.

## Sign-in

### `ui_text` sign-in words

| key | value | source |
|---|---|---|
| `ui_text.sign_in_title` | "Sign in" | config.json |
| `ui_text.sign_in_action` | "Sign in to {account}" | config.json |
| `ui_text.sign_in_hint` | "Press Enter or click to sign in." | config.json |
| `ui_text.sign_in_locked` | "Unlock nexus to sign in." | config.json |
| `ui_text.sign_in_other_tab` | "Continue this sign-in in the tab that started it." | config.json |
| `ui_text.sign_in_other_window` | "This sign-in is open in another nexus window." | config.json |
| `ui_text.sign_in_opening` | "Opening the sign-in page…" | config.json |
| `ui_text.sign_in_bad_address` | "The sign-in address failed validation." | config.json |
| `ui_text.sign_in_server_machine` | "Open nexus on the server machine to sign in." | config.json |
| `ui_text.sign_in_callback_gone` | "The sign-in callback is no longer waiting. Retry when this attempt ends." | config.json |
| `ui_text.sign_in_code_name` | "sign-in code" | config.json |
| `ui_text.sign_in_code_hint` | "Paste the code here" | config.json |

- `sign_in_title`: the title of the account card when it picks a slot to sign in to (`src/view.cpp:7401`).
- `sign_in_action`, `sign_in_hint`: the sign-in card's button and the small line under it (`src/view.cpp:1591`,
  `:1601`). `{account}` is the account's label, else its name. The card shows only with `centered_account_menu` false;
  the shipped config sets it true, so the signed-out tab shows the account card instead (Accounts).
- `sign_in_locked` ... `sign_in_callback_gone`: the one line under an account the person clicked, saying why the
  sign-in page did not open, chosen in that order (`src/frame_host.cpp:431-460`).
- `sign_in_code_name`, `sign_in_code_hint`: the secret ask card for a pasted sign-in code: the thing asked for, and the
  card's line (`src/frame_host.cpp:851-852`, shown by `askLine`, Secrets).

### Sign-in lines held in C++ (`src/frame_host.cpp`)

| key | value | source |
|---|---|---|
| `const:src/frame_host.cpp:259:device-code` | "Enter the code " + `<code>` + " on the " + `<provider>` + " page that opened, and approve it there. nexus finishes signing in by itself." | src/frame_host.cpp:259 |
| `const:src/frame_host.cpp:264:provider-claude` | "Claude" | src/frame_host.cpp:264 |
| `const:src/frame_host.cpp:265:provider-antigravity` | "Antigravity" | src/frame_host.cpp:265 |
| `const:src/frame_host.cpp:266:provider-grok` | "Grok" | src/frame_host.cpp:266 |
| `const:src/frame_host.cpp:267:provider-muse` | "Muse" | src/frame_host.cpp:267 |
| `const:src/frame_host.cpp:268:provider-codex` | "Codex" | src/frame_host.cpp:268 |
| `const:src/frame_host.cpp:290:not-a-code` | "That is not a sign-in code. Paste the code the sign-in page shows, on one line." | src/frame_host.cpp:290 |
| `const:src/frame_host.cpp:482:forward-failed-why` | "nexus could not open the sign-in connection: " + `<missing>` + "." | src/frame_host.cpp:482 |
| `const:src/frame_host.cpp:484:forward-failed-codex` | "nexus could not open the sign-in connection. Check SSH to the server and close any other Codex login using port 1455, then click your account again." | src/frame_host.cpp:484 |
| `const:src/frame_host.cpp:485:forward-failed` | "nexus could not connect to the private sign-in page over SSH. Click the account to retry." | src/frame_host.cpp:485 |
| `const:src/frame_host.cpp:522:bad-address` | `<account>` + "'s sign-in address failed validation. Restart sign-in on the server." | src/frame_host.cpp:522 |
| `const:src/frame_host.cpp:567:waiting-page` | "Waiting for the " + `<provider>` + " sign-in page from the server. If none opens, " + "open nexus on the server machine to sign in." | src/frame_host.cpp:567 |
| `const:src/frame_host.cpp:669:code-unfinished-claude` | "Claude did not complete sign-in after you submitted the code. Click your account to open a fresh Claude sign-in page." | src/frame_host.cpp:669 |
| `const:src/frame_host.cpp:671:code-unfinished-other` | "Antigravity did not complete sign-in after you submitted the code. Click your account to open a fresh Google sign-in page." | src/frame_host.cpp:671 |
| `const:src/frame_host.cpp:1194:reconnect-sign-in-draft` | "Reconnect to the nexus server to sign in. Your draft is kept." | src/frame_host.cpp:1194 |
| `const:src/frame_host.cpp:1202:server-machine-draft` | "Open nexus on the server machine to sign in to " + `<account>` + ". Your draft is kept." | src/frame_host.cpp:1202 |
| `const:src/frame_host.cpp:1207:other-window` | "This sign-in is open in another nexus window." | src/frame_host.cpp:1207 |
| `const:src/frame_host.cpp:1211:other-tab` | "Continue this sign-in in the tab that started it." | src/frame_host.cpp:1211 |
| `const:src/frame_host.cpp:1371:reconnect-sign-in` | "Reconnect to the nexus server to sign in." | src/frame_host.cpp:1371 |
| `const:src/frame_host.cpp:1399:server-machine` | "Open nexus on the server machine to sign in to " + `<account>` + "." | src/frame_host.cpp:1399 |
| `const:src/frame_host.cpp:1404:other-window-2` | "This sign-in is open in another nexus window." | src/frame_host.cpp:1404 |
| `const:src/frame_host.cpp:1498:did-not-finish` | "The sign-in to " + `<account>` + " did not finish. Retry /account for this account." | src/frame_host.cpp:1498 |

- All are the one-line sign-in outcome or problem under the account card for the tab that started the sign-in.
  `:1194`-`:1211` answer an account chosen from the card; `:1371`-`:1404` answer `/account <email>`.
- `<provider>` is the provider display name from `:264-268`; a provider not listed shows its id as given.
- `:669-672`: any provider other than "claude" gets the Antigravity/Google sentence (see Disagreements).

### Sign-in callback gate (`src/signin_gate.cpp`)

The gate's reason becomes the sign-in problem line as given (`src/frame_host.cpp:373`).

| key | value | source |
|---|---|---|
| `const:src/signin_gate.cpp:187:no-sockets` | "the sockets could not be started" | src/signin_gate.cpp:187 |
| `const:src/signin_gate.cpp:195:no-callback` | "the sign-in's callback cannot be received on this machine: " + `<why>` | src/signin_gate.cpp:195 |
| `const:src/signin_gate.cpp:206:no-callback-v6` | "the sign-in's callback cannot be received on this machine: [::1] " + `<why>` | src/signin_gate.cpp:206 |
| `const:src/signin_gate.cpp:234:callback-stopped` | "the sign-in's callback stopped being received: " + `<error>` | src/signin_gate.cpp:234 |
| `const:src/signin_gate.cpp:43:error-n` | "error " + `<n>` | src/signin_gate.cpp:43 |
| `const:src/signin_gate.cpp:97:socket` | "socket: " + `<error>` | src/signin_gate.cpp:97 |
| `const:src/signin_gate.cpp:124:port` | "port " + `<port>` + ": " + `<error>` | src/signin_gate.cpp:124 |

These start lower-case and end with no full stop, unlike the other sign-in lines.

## Lock screen

| key | value | source |
|---|---|---|
| `ui_text.lock_title` | "nexus is locked" | config.json |
| `ui_text.lock_title_prompting` | "nexus is waiting for you" | config.json |
| `ui_text.lock_prompting` | "Confirm it is you with {method}." | config.json |
| `ui_text.lock_again_key` | "Press Return or click here to unlock with {method}." | config.json |
| `ui_text.lock_again_tap` | "Tap to unlock with {method}." | config.json |
| `ui_text.lock_sleep` | "Locked when this computer went to sleep. {again}" | config.json |
| `ui_text.lock_screen_lock` | "Locked when the screen locked. {again}" | config.json |
| `ui_text.lock_session_switch` | "Locked when another user session took the screen. {again}" | config.json |
| `ui_text.lock_background` | "Locked when nexus went to the background. {again}" | config.json |
| `ui_text.lock_idle` | "Locked after a while without use. {again}" | config.json |
| `ui_text.lock_detail` | " ({detail})" | config.json |
| `ui_text.lock_failed` | "Not unlocked: {method} did not confirm you{detail}. {again}" | config.json |
| `ui_text.lock_cancelled` | "Not unlocked: the prompt was cancelled{detail}. {again}" | config.json |
| `ui_text.lock_unavailable` | "Not unlocked: {method} is not available{detail}. Set it up in the system's settings, then {retry}" | config.json |
| `ui_text.lock_retry_key` | "press Return or click here." | config.json |
| `ui_text.lock_retry_tap` | "tap here." | config.json |
| `ui_text.lock_method_macos` | "Touch ID or your password" | config.json |
| `ui_text.lock_method_windows` | "Windows Hello" | config.json |
| `ui_text.lock_method_linux` | "your desktop's own screen lock" | config.json |
| `ui_text.lock_method_ios_face_id` | "Face ID or your passcode" | config.json |
| `ui_text.lock_method_ios_touch_id` | "Touch ID or your passcode" | config.json |
| `ui_text.lock_method_ios_passcode` | "your passcode" | config.json |

- Title: `lock_title_prompting` while the system's authentication prompt is up, else `lock_title`
  (`src/client_lock.cpp:60`).
- Line: while prompting, `lock_prompting`; otherwise the reason's sentence (`src/client_lock.cpp:78-85`) with
  `{again}` = `lock_again_tap` on touch, else `lock_again_key`; `{retry}` = `lock_retry_tap` or `lock_retry_key`;
  `{detail}` = `lock_detail` around the system's detail, or nothing when there is none (`:69-73`).
- `{method}` per platform: macOS `lock_method_macos` (`src/lock_mac.mm:49`), Windows `lock_method_windows`
  (`src/lock_win.cpp:56`), Linux `lock_method_linux` (`src/lock_linux.cpp:14`), iOS by the device's biometry
  (`src/lock_ios.mm:38-40`). Android: undetermined (see Undetermined).

Details and the system prompt's own reason, held in C++:

| key | value | source |
|---|---|---|
| `const:src/lock_linux.cpp:18:no-unlock` | "nexus has no unlock of its own on Linux: the signed-in desktop session is the access control" | src/lock_linux.cpp:18 |
| `const:src/lock_win.cpp:64:no-window` | "no window to ask over" | src/lock_win.cpp:64 |
| `const:src/lock_win.cpp:87:result-n` | "result " + `<n>` | src/lock_win.cpp:87 |
| `const:src/lock_win.cpp:94:error-code` | "error " + `<code>` | src/lock_win.cpp:94 |
| `const:src/lock_mac.mm:58:no-way` | "no way to authenticate" | src/lock_mac.mm:58 |
| `const:src/lock_ios.mm:51:no-way` | "no way to authenticate" | src/lock_ios.mm:51 |
| `const:src/lock_win.cpp:73:system-reason` | L"unlock nexus" | src/lock_win.cpp:73 |
| `const:src/lock_mac.mm:67:system-reason` | @"unlock nexus" | src/lock_mac.mm:67 |
| `const:src/lock_ios.mm:60:system-reason` | @"Unlock nexus" | src/lock_ios.mm:60 |

- `system-reason`: the words in the system's own authentication dialog. A system error's localized text is the
  detail where one is given. Linux always answers unavailable with `no-unlock`.

## Accounts

### Account card, menu rows and refusals

| key | value | source |
|---|---|---|
| `ui_text.account_title` | "Account" | config.json |
| `ui_text.no_linked_accounts` | "No accounts are linked to this AI." | config.json |
| `ui_text.no_signed_in_account` | "{ai} has no signed-in account." | config.json |
| `ui_text.sign_in_another` | "Log in to a new account…" | config.json |
| `ui_text.open_ai_account` | "Open an AI's tab to choose its account." | config.json |
| `ui_text.connect_choose_account` | "Connect to the nexus server to choose an account." | config.json |
| `ui_text.account_switch_pending` | "{ai} has no accounts on this server, or a switch is on its way." | config.json |
| `ui_text.select_usage` | "Use {command} followed by one account email." | config.json |
| `const:src/account_menu.h:105:no-such-account` | "No account " + `<typed>` + " here. " + ("This AI has no accounts." or "Accounts: " + `<list>`) | src/account_menu.h:105 |
| `const:src/account_picker.h:49:auto-clash` | `<label>` + " (account)" | src/account_picker.h:49 |
| `window.star:account_auto_label` | "auto" | window.star:1008 |

- `account_title`: the heading row of the account card (`/account`, or the signed-out tab's card), from
  `accounts.star:37` (`window["ui_text"].get("account_title", "Account")`) and `src/view.cpp:7401`, `:7427`.
- `no_linked_accounts`: the only row when the AI has no accounts (`src/view.cpp:7428`). `no_signed_in_account`: the
  account dialog's line when none is signed in (`:7437`).
- `sign_in_another`: the last row of the touch account drop menu and of the account dialog (`src/view.cpp:7346`,
  `:7366`, `:7448`).
- `open_ai_account`, `connect_choose_account`, `account_switch_pending`: problem lines for an account action on a
  non-AI tab, while disconnected, or with no account rows (`src/view.cpp:9543-9556`).
- `select_usage`: `/account` followed by more than one word (`src/view.cpp:8120`). `no-such-account`: `/account <x>`
  naming no row (`src/view.cpp:8125`); the list is the rows' texts joined by ", ".
- `account_auto_label` (configurable; not in config.json; C++ default `src/window_app.h:354` agrees): the auto row's
  label; an account labelled the same reads `auto-clash`.

### Account caption (not shown in vanilla)

| key | value | source |
|---|---|---|
| `const:src/frame_host.cpp:1761:caption` | "Account · " + `<label or name>` | src/frame_host.cpp:1761 |
| `const:src/frame_host.cpp:1773:caption-auto` | "Account · " + `<mode>` or "Account · " + `<mode>` + " (" + `<label>` + ")" | src/frame_host.cpp:1773 |
| `const:src/frame_host.cpp:1775:caption-none` | "Account · None" or "Account · " + `<label>` | src/frame_host.cpp:1775 |

Drawn only when `centered_account_menu` is false (`src/view.cpp:2053`); the shipped config sets it true.

### Sign-out

| key | value | source |
|---|---|---|
| `ui_text.sign_out_title` | "Log out" | config.json |
| `ui_text.connect_sign_out` | "Connect to the nexus server to sign out." | config.json |
| `ui_text.enable_sign_out` | "Enable the sign_out operation in the client prompt policy to use /logout." | config.json |
| `ui_text.logout_failed` | "Could not sign out. Your account is unchanged." | config.json |
| `window.star:_modals[logout].title` | sign_out + " of {account}?" | window.star:267 |
| `const:src/frame_host.cpp:1533:reconnect-sign-out` | "Reconnect to the nexus server before signing out." | src/frame_host.cpp:1533 |
| `const:src/frame_host.cpp:1538:unconfirmed` | "The server has not confirmed a selected account for this conversation." | src/frame_host.cpp:1538 |
| `const:src/frame_host.cpp:1550:selection-changed` | "The selection changed. Open /logout in the conversation you want to sign out." | src/frame_host.cpp:1550 |
| `const:src/frame_host.cpp:1881:reconnect-sign-out-2` | "Reconnect to the nexus server before signing out." | src/frame_host.cpp:1881 |
| `const:src/frame_host.cpp:1886:unconfirmed-2` | "The server has not confirmed a selected account for this conversation." | src/frame_host.cpp:1886 |
| `const:src/frame_host.cpp:1891:finish-selecting` | "Finish selecting the account before signing out." | src/frame_host.cpp:1891 |
| `const:src/frame_host.cpp:1905:use-enter` | "Use Enter in the AI prompt to sign out." | src/frame_host.cpp:1905 |

- The `/logout` modal's title is `ui_text.sign_out_title` joined in Starlark: "Log out of {account}?" in vanilla;
  `{account}` is filled by the window. Configurable: `modals.logout.title`.
- `connect_sign_out`: `/logout` typed while disconnected (`src/view.cpp:5806`, `:9565`). `enable_sign_out`: the
  policy gives no sign-out operation (`:5813`). `logout_failed`: the modal's yes found nothing to sign out (`:9535`).

### Limit offer card (out of Fable)

| key | value | source |
|---|---|---|
| `window.star:handle[limit].reconnecting` | "Reconnecting to resume the Fable choice…" | window.star:961 |
| `window.star:handle[limit].both` | "Out of Fable. Switch to another account or drop to " + model_name + "?" | window.star:964 |
| `window.star:handle[limit].account` | "Out of Fable. Switch to another account?" | window.star:966 |
| `window.star:handle[limit].model` | "Out of Fable. Drop to " + model_name + "?" | window.star:968 |
| `window.star:handle[limit].none` | "Out of Fable. No other account or model is available." | window.star:970 |
| `window.star:handle[limit].account_button` | "Switch to " + account + "  " + `<chord>` | window.star:976 |
| `window.star:handle[limit].model_button` | "Use " + model_name + "  " + `<chord>` | window.star:981 |
| `window.star:handle[limit].opus` | "Opus" | window.star:959 |

The caption and buttons of the limit choice panel on an AI tab. `model_name` is "Opus" for the model id "opus", else
the id. `<chord>` is the button's key named as the help sheet names keys (two spaces before it). The word "Fable" is
fixed whatever model ran out.

## Model and effort

| key | value | source |
|---|---|---|
| `ui_text.hide_mode_item` | "Hide mode" | config.json |
| `ui_text.model_item` | "Model: {model}" | config.json |
| `ui_text.model_item_unknown` | "Model" | config.json |
| `ui_text.effort_item` | "Effort: {effort}" | config.json |
| `ui_text.effort_item_unknown` | "Effort" | config.json |
| `window.star:handle[picker].heading_model` | "Model" | window.star:1062 |
| `window.star:handle[picker].heading_effort` | "Effort" | window.star:1062 |
| `window.star:handle[picker].empty` | "No choices reported yet" | window.star:1064 |
| `window.star:handle[picker].resolved` | value + " → " + target | window.star:1067 |

- `hide_mode_item`, `model_item*`, `effort_item*`: the rows of the touch account drop menu (`src/view.cpp:9597-9602`);
  the `_unknown` form when the model or effort is not known.
- The picker (`/model`, `/effort`, Command-M, Command-E): its heading, an empty row, and each choice; a model alias
  that resolves to another id reads "alias → id".

## Sessions

| key | value | source |
|---|---|---|
| `ui_text.session_unnamed` | "new session" | config.json |
| `ui_text.session_new_prompt` | "Let's begin" | config.json |
| `close_session.confirm` | "/close confirm" | config.json |
| `close_session.ask` | "Press Enter to close this session. Its place under the session limit is freed, the server keeps its transcript and never reuses its id, and a new session with this AI starts. Clear the prompt to keep it open." | config.json |
| `ui_text.close_needs_ai` | "Select an AI conversation connected to its server to close its session." | config.json |
| `window.star:_modals[archive_session].title` | "Archive session?" | window.star:265 |
| `window.star:handle[prompt_key].close_words` | "Type /close and press Enter: it asks before it closes this session." | window.star:1204 |
| `const:src/frame_host.cpp:1112:new-left` | "Left the new session before it was made: what you entered is held, unsent." | src/frame_host.cpp:1112 |
| `const:src/frame_host.cpp:1114:new-closed` | "Closed the new session before it was made: what you entered is held, unsent." | src/frame_host.cpp:1114 |
| `const:src/frame_host.cpp:1115:new-refused` | "The new session was not made: what you entered is held, unsent." | src/frame_host.cpp:1115 |
| `const:src/sync/tab_sessions.cpp:18:primary` | "The primary conversation is one session." | src/sync/tab_sessions.cpp:18 |
| `const:src/sync/tab_sessions.cpp:19:none-yet` | "This tab shows no session to make another of yet." | src/sync/tab_sessions.cpp:19 |
| `const:src/sync/tab_sessions.cpp:24:at-most` | "nexus keeps at most " + `<16>` + " sessions open; close one first." | src/sync/tab_sessions.cpp:24 |
| `const:src/frame_host.cpp:1629:no-archive` | "This tab shows no session that can be archived." | src/frame_host.cpp:1629 |
| `const:src/view.cpp:8241:no-archive-2` | "This tab shows no session that can be archived." | src/view.cpp:8241 |
| `const:src/frame_host.cpp:2121:no-close` | "This tab shows no session the server can close." | src/frame_host.cpp:2121 |

- `session_unnamed`: the label in the AI's session menu of a session with no name and no first prompt
  (`src/sync/tab_sessions.cpp:74`). `session_new_prompt`: sent by itself to a session Command-N made, once made
  (`src/frame_host.cpp:1068`; AGENTS.md, Glenn 2026-12-04: "please implicitly put in as if i typed it "Let's begin"").
  `""` sends nothing.
- `/close` alone puts `close_session.confirm` in the draft and shows `close_session.ask` as a notice; Enter on the
  confirm draft closes. `/close` with other words shows `close_words`. Configurable: `close_session.*`.
- `archive_session` modal: Command-W on an AI tab. It has no lines and no buttons (`_MODAL_DEFAULTS`); Enter is yes and
  Escape is no. Configurable: `modals.archive_session.title`.
- Command-N refusals (`tab_sessions.cpp`) show as the problem line (`src/frame_host.cpp:2099`). A second press while
  one is on its way says nothing. `<16>` is `Limits{}.sessions` (`src/sync/hub.h:174`).

## Prompt and sending

| key | value | source |
|---|---|---|
| `ui_text.prompt_failure` | "Prompt application: {reason}" | config.json |
| `ui_text.prompt_limit` | "draft exceeds the prompt limit" | config.json |
| `ui_text.combined_message_limit` | "The combined message exceeds 32 KB. Shorten the current line before adding it." | config.json |
| `ui_text.cut_prompt` | "{omitted} of {given} bytes were left out: the prompt holds 32 KB." | config.json |
| `ui_text.stop_needs_ai` | "Select an AI conversation to stop its current turn." | config.json |
| `const:src/frame_host.cpp:616:link-cut` | "The link to the server ended before the server acknowledged " + `<n>` + (" action" or " actions") + " from this window; " + ("it" or "they") + " may not have arrived and " + ("was" or "were") + " not sent again." | src/frame_host.cpp:616 |
| `const:src/frame_host.cpp:620:link-cut-one-back` | " The message is back in its tab: check the conversation, then press Enter to send it." | src/frame_host.cpp:620 |
| `const:src/frame_host.cpp:621:link-cut-all-back` | " The messages are back in their tabs: check each conversation, then press Enter to send them." | src/frame_host.cpp:621 |
| `const:src/frame_host.cpp:622:link-cut-some-back` | " The messages among them are back in their tabs: check each conversation, then press Enter to send them." | src/frame_host.cpp:622 |
| `const:src/frame_host.cpp:1027:switch-failed` | "The switch did not happen: the message is back in its queue." | src/frame_host.cpp:1027 |
| `const:src/frame_host.cpp:1944:no-session` | "No session with " + `<AI>` + " yet: the prompt is kept." | src/frame_host.cpp:1944 |
| `const:src/sync/client.cpp:77:too-long` | "This prompt is " + `<n>` + " KiB; the limit is " + `<limit>` + " KiB." | src/sync/client.cpp:77 |
| `const:src/frame_host.cpp:1807:goal-stop` | "Reconnect to the server to stop this goal. It may still be running." | src/frame_host.cpp:1807 |

- `prompt_failure`: the policy refused the prompt key; `{reason}` is the policy's reason, else `prompt_limit`
  (`src/view.cpp:5769`). `combined_message_limit`: adding to a held bubble would pass 32 KB (`:5877`).
- `cut_prompt`: a paste or recall cut to fit the prompt (`src/view.cpp:9265`); numbers are grouped with "," every
  three digits (`src/view.cpp:9223-9235`). The "32 KB" is written in the text beside `kPromptBytes`
  (`src/view.h:1100`, 32768); changing one does not change the other.
- `stop_needs_ai`: `/stop` off an AI tab (`src/view.cpp:5834`).
- `link-cut`: the link dropped with sends unacknowledged; one of the three "back" tails follows when held prompts came
  back. `goal-stop`: stopping a goal while disconnected.

## Attachments

| key | value | source |
|---|---|---|
| `ui_text.attachment_more` | "+{count}" | config.json |
| `ui_text.attachment_failed` | "Attachment failed: {reason}" | config.json |
| `ui_text.clipboard_file_failed` | "Could not read {file} from the clipboard." | config.json |
| `ui_text.clipboard_failed` | "Could not read the clipboard." | config.json |
| `ui_text.clipboard_empty` | "No files could be read from the clipboard." | config.json |
| `ui_text.clipboard_size` | "Paste individual files up to 32 MiB each." | config.json |
| `ui_text.clipboard_image_failed` | "The clipboard image could not be read within the 32 MiB limit." | config.json |
| `const:src/main.cpp:522:read-too-big` | `<failed>` + " Attachments support 32 MiB per file." | src/main.cpp:522 |
| `const:src/main.cpp:528:read-gone` | `<failed>` + " Check that it is still there and readable, and paste it again." | src/main.cpp:528 |
| `const:src/frame_host.cpp:1917:uploading` | "An attachment is uploading. Send this bubble when it finishes." | src/frame_host.cpp:1917 |
| `const:src/frame_host.cpp:1971:marker` | "[" + (`<name>` or "Pasted") + " (" + `<bytes>` + " bytes) #" + `<id>` + "]" | src/frame_host.cpp:1971 |
| `const:src/frame_host.cpp:2018:upload-failed-why` | "Attachment upload failed for " + `<file>` + ": " + `<missing>` + "." | src/frame_host.cpp:2018 |
| `const:src/frame_host.cpp:2026:upload-failed` | "Attachment upload failed for " + `<file>` + ". " + (`<server's error>` or "Check the server connection and nexus-receive installation.") | src/frame_host.cpp:2026 |
| `const:src/frame_host.cpp:2037:paths-too-long` | "Attachment paths exceed the prompt limit." | src/frame_host.cpp:2037 |
| `const:src/frame_host.cpp:2340:ios-no-attach` | "Attaching " + `<name>` + " is not available on iOS yet; nothing was sent." | src/frame_host.cpp:2340 |
| `const:src/frame_host.cpp:2347:bad-filename` | "Cannot attach a file with this filename." | src/frame_host.cpp:2347 |
| `const:src/frame_host.cpp:2351:staged-limit` | "Attachments support 128 MiB staged at once: send or remove some first." | src/frame_host.cpp:2351 |
| `const:src/frame_host.cpp:2384:file-limit` | "Attachments support 32 MiB per file." | src/frame_host.cpp:2384 |
| `const:src/frame_host.cpp:2944:paste-limit` | "The paste exceeds the 32 MiB attachment limit." | src/frame_host.cpp:2944 |
| `const:src/frame_host.cpp:2945:paste-name` | "pasted.txt" | src/frame_host.cpp:2945 |
| `const:src/main.cpp:703:paste-image-name` | "pasted-image.png" | src/main.cpp:703 |

- `attachment_more`: the count of chips past those shown in the tray (`src/view.cpp:1732`). `attachment_failed`: the
  failed chip's line, `{reason}` being one of the reasons in this table (`:1738`).
- `clipboard_*`: paste of files or an image (`src/main.cpp:591-696`). `<failed>` in `read-too-big` and `read-gone` is
  `clipboard_file_failed` filled with the file's name.
- `marker`: the line each attached file adds ahead of the prompt text when sent; a large text paste is named "Pasted"
  (the file `paste-name`). This text goes to the AI and shows in the person's bubble.
- `ios-no-attach`: iOS builds (`#if !NEXUS_PROCESSES`); every attach there says this. Other platforms never.

## Transcript notices

### Notice details, bus line, switch, credits, compaction

| key | value | source |
|---|---|---|
| `ui_text.show_details` | "Details" | config.json |
| `ui_text.hide_details` | "Hide details" | config.json |
| `ui_text.bus_label` | "message from {sender}" | config.json |
| `ui_text.credits_out` | "Out of credits" | config.json |
| `ui_text.credits_resets_at` | "Resets at {weekday} {day} {month}, {hour12}:{minute} {ampm}" | config.json |
| `transcript_style.compaction.running` | "Compacting…" | config.json |
| `transcript_style.compaction.done` | "Compacted" | config.json |
| `const:src/sync/mirror.cpp:28:not-shown` | `<n>` + (" earlier entry not shown" or " earlier entries not shown") | src/sync/mirror.cpp:28 |

- `show_details` / `hide_details`: the button under a driver's error notice that opens or closes its technical text
  (`src/view.cpp:2004`).
- `bus_label`: the line above a bus message's body (`src/view.cpp:3888`).
- `credits_out`, `credits_resets_at`: the out-of-credits bubble's first line (bold) and its reset line in local time
  (`src/view.cpp:5406-5410`); `{weekday}`, `{month}`, `{ampm}` use `clock.weekdays`, `clock.months`, `clock.am`,
  `clock.pm`. The words are owner-ruled (AGENTS.md, Glenn 2026-11-30: "show a dark red bubble "Out of credits" with
  bold white text", "Resets at <date and time>").
- `compaction.*`: the compaction bubble while it runs and after (AGENTS.md, 2026-12-01/04). The C++ defaults
  (`src/window_app.h:295-296`) are the same text.
- `not-shown`: a notice at the top of a transcript the server did not send whole (`src/sync/mirror.cpp:455`).
- The switch bubble's words are the server's; the window only matches "Switched to " (`src/model.h:27`).

### Tool lines

| key | value | source |
|---|---|---|
| `transcript_style.tool_previews.Read` | "Read {filename}" | config.json |
| `transcript_style.tool_previews.read_file` | "Read {filename}" | config.json |
| `transcript_style.tool_previews.Write` | "Write {filename}" | config.json |
| `transcript_style.tool_previews.write_file` | "Write {filename}" | config.json |
| `transcript_style.tool_previews.Edit` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.MultiEdit` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.NotebookEdit` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.edit_file` | "Edit {filename}" | config.json |
| `transcript_style.tool_previews.delete_file` | "Delete {filename}" | config.json |
| `transcript_style.tool_previews.create_directory` | "Create {filename}" | config.json |
| `transcript_style.tool_previews.ToolSearch` | "Find tool {selection}" | config.json |
| `transcript_style.tool_previews.TaskStop` | "Stop task" | config.json |
| `transcript_style.tool_previews.TaskGet` | "Get task" | config.json |
| `transcript_style.tool_previews.TaskList` | "List tasks" | config.json |
| `transcript_style.tool_previews.TaskOutput` | "Read task output" | config.json |
| `transcript_style.tool_previews.TaskUpdate` | "Update task" | config.json |
| `transcript_style.tool_previews.TaskCreate` | "Create task" | config.json |
| `transcript_style.tool_previews.Monitor` | "Monitor {tail_file}" | config.json |

The one-line summary a tool call shows, by tool name. A tool not listed shows its own summary. The C++ default map is
empty (`src/window_app.h:260`). `transcript_style.tool_prompts` and `hidden_notice_fragments` match text; they show no
words of their own (other parts).

### Driver messages (server words shown in the transcript)

| key | value | source |
|---|---|---|
| `driver_messages.conversation_not_resumed` | "{AI}'s {harness} couldn't find the earlier conversation, so it carries on in a fresh one." | config.json |
| `driver_messages.model_unavailable` | "{AI}'s {harness} doesn't offer that model, so it keeps the one it had. /model lists the choices." | config.json |
| `driver_messages.effort_unavailable` | "{AI}'s {harness} doesn't offer that effort level, so it keeps the one it had. /effort lists the choices." | config.json |
| `driver_messages.setting_refused` | "{harness} didn't recognise that setting, so {AI} keeps the one it had." | config.json |
| `driver_messages.image_not_seen` | "{AI} couldn't see the pasted image as a picture and got its file path instead. Paste a smaller image to have it seen." | config.json |
| `driver_messages.extra_usage` | "{AI}'s {harness} account is now using paid extra usage. {AI} carries on." | config.json |

Worded by the server policy (`policy/rules/server/conversation.star:177`), not the client; the window shows each as a
notice with the `show_details` button. They use `{AI}`, not `{ai}` as `ui_text` does.

### Reply images

| key | value | source |
|---|---|---|
| `ui_text.image_more` | "[More images not shown: one reply shows at most {count}.]" | config.json |
| `ui_text.image_named` | "{alt} ({path})" | config.json |
| `ui_text.image_no_session` | "[Image not shown: {image}: this tab has no session yet.]" | config.json |
| `ui_text.image_waiting` | "[Image {image}: asking the server for it.]" | config.json |
| `ui_text.image_not_shown` | "[Image not shown: {image}: {reason}.]" | config.json |
| `ui_text.image_undecodable` | "it did not decode ({status})" | config.json |
| `const:src/reply_images.cpp:46:not-image` | "what came is no image: " + `<why>` | src/reply_images.cpp:46 |
| `const:src/reply_images.cpp:52:refused` | "the server refused it and gave no reason" | src/reply_images.cpp:52 |
| `const:src/reply_images.cpp:60:unreached` | "the server could not be reached for it (" + `<3>` + " tries)" + (": " + `<why>`) | src/reply_images.cpp:60 |
| `const:src/frame_host.cpp:3004:no-server` | "this window has no server to ask for images" | src/frame_host.cpp:3004 |
| `const:src/view.cpp:4665:path-inline` | (`<alt>` + " ") + "(" + `<path>` + ")" | src/view.cpp:4665 |
| `const:src/chat_markdown.cpp:152:link-url` | " (" + `<url>` + ")" | src/chat_markdown.cpp:152 |

- An image in an AI's reply: `{image}` is the path, or `image_named` when it has alt text (`src/view.cpp:2966-2992`).
  `{count}` is 8 (`src/reply_images.h:56`). The `{reason}` is one of the C++ reasons above or `image_undecodable`.
- An image path in anyone else's message stays words, `path-inline` (`src/view.cpp:4665`).
- `link-url`: a markdown link written into the voice/plain form; undetermined whether the transcript draws it (see
  Undetermined).

### `/usage` and cost report

| key | value | source |
|---|---|---|
| `const:src/view.cpp:76:session-usage` | "Session usage" | src/view.cpp:76 |
| `const:src/view.cpp:85:usage-by-model` | "Usage by model" | src/view.cpp:85 |
| `const:src/view.cpp:100:api-time` | "API time" | src/view.cpp:100 |
| `const:src/view.cpp:101:elapsed` | "Elapsed time" | src/view.cpp:101 |
| `const:src/view.cpp:102:code-changes` | "Code changes" | src/view.cpp:102 |
| `const:src/view.cpp:107:price-sep` | "  ·  " | src/view.cpp:107 |
| `const:src/view.cpp:4550:usage` | "Usage" | src/view.cpp:4550 |
| `const:src/view.cpp:4530:api-rate` | "Using API Rate" | src/view.cpp:4530 |

- Cost report (older harness output starting "Total cost:"): heading `session-usage`, group `usage-by-model`, and
  "Total duration (API)", "Total duration (wall)", "Total code changes" renamed to `api-time`, `elapsed`,
  `code-changes`. Subscription grid (notice starting "**Usage**"): heading `usage`, footer `api-rate` when the server
  sent it. `/info`: the server's labels only.

## Find bar

| key | value | source |
|---|---|---|
| `ui_text.find_count` | "{current} of {total}" | config.json |
| `ui_text.find_count_loading` | "{current} of {total}, history still loading" | config.json |
| `ui_text.find_none` | "No matches" | config.json |
| `ui_text.find_previous` | "↑" | config.json |
| `ui_text.find_next` | "↓" | config.json |

The count beside the field (`src/view.cpp:4047-4052`), the loading form while older history is still coming; the two
ghost buttons' text (`:4058`, `:4060`). The arrows are text values of `ui_text`, listed here once; T8 refers to them.

## Secrets and vault

| key | value | source |
|---|---|---|
| `ui_text.secret_reveal` | "Hold to reveal" | config.json |
| `ui_text.secrets_usage` | "Use /secrets, /secrets NAME or /secrets set NAME." | config.json |
| `ui_text.secrets_needs_account` | "Select a connected AI account to open its vault." | config.json |
| `ui_text.vault_title` | "Secrets" | config.json |
| `ui_text.vault_enter_value` | "Enter the value, then press Return to save." | config.json |
| `ui_text.vault_save_failed` | "Could not save. Press Return to retry." | config.json |
| `ui_text.vault_unavailable` | "The vault is unavailable. Close and try again." | config.json |
| `ui_text.vault_failed` | "The vault request failed." | config.json |
| `ui_text.vault_empty` | "No stored secrets. Use /secrets set NAME to add one." | config.json |
| `const:src/view.cpp:6948:vault-title` | `<account>` + ": " + `<what>` | src/view.cpp:6948 |
| `const:src/view.cpp:10048:ask-line` | `<why>`, else `<what>`, else `<account>` + ": " + `<what>`; then `<asker>` + ": " + that line when an AI asks | src/view.cpp:10048 |

- The vault dialog's title is `vault-title`, with `<what>` = `vault_title` for the list page, or the secret's name
  (`src/frame_host.cpp:795`). Its line is `vault_enter_value`, `vault_save_failed`, `vault_unavailable`, `vault_failed`
  or `vault_empty` by state (`:798-841`). `secret_reveal`: the read page's hold button (`src/view.cpp:6983`).
- The ask card (an AI's secret ask, or a sign-in code) shows one line, `ask-line` (`src/view.cpp:7011`): "no title
  bar, no close button, no "asked by"" (comment at `src/view.cpp:6994`, Glenn 2026-12-03).
- `secrets_usage`, `secrets_needs_account`: `/secrets` with wrong words, or off an AI with an account
  (`src/view.cpp:5748`, `:5752`).

## Server and connection

| key | value | source |
|---|---|---|
| `ui_text.connecting_label` | "Connecting to nexus" | config.json |
| `ui_text.disconnected_label` | "Disconnected" | config.json |
| `const:src/sync/client.cpp:20:connecting-to` | "Connecting to " + `<host>` | src/sync/client.cpp:20 |
| `const:src/sync/client.cpp:22:failed` | `<host>` + ": " + `<problem>` | src/sync/client.cpp:22 |
| `const:src/sync/client.cpp:26:no-contact` | "No contact with " + `<host>` + " for " + `<n>` + " s" | src/sync/client.cpp:26 |
| `const:src/sync/formats.cpp:22:window-too-old` | "This window is too old for nexus-server (it reads state format " + `<n>` + ", and the server sends " + `<m>` + " or later): update nexus." | src/sync/formats.cpp:22 |
| `const:src/sync/formats.cpp:30:server-too-old` | "nexus-server is too old for this window (it sends state format " + `<n>` + ", and the window reads " + `<m>` + " or later): update nexus-server, then run `nexus-server stop` so the next window starts the new one." | src/sync/formats.cpp:30 |
| `const:src/frame_host.cpp:202:no-ais` | `<host>` + " has no AIs configured: add one to ~/.nexus/server/nexus-config/ais.json there (docs/accounts.md), then run `nexus-server config reload`." | src/frame_host.cpp:202 |
| `const:src/frame_host.cpp:205:no-ai-list` | `<host>` + " sends no list of AIs (a nexus-server before it), and holds no session to show an AI by: update nexus-server there." | src/frame_host.cpp:205 |

- `connecting_label`: the large centred line while the window first connects (`src/view.cpp:6003`).
- `disconnected_label`: the still card on every AI and dashboard tab one second after the link is lost
  (`src/view.cpp:8389`; AGENTS.md, owner 2026-11-29: "Just put up "Disconnected" in the center of each tab in a pop
  up."). A server that refused the window shows the refusal (`window-too-old` or `server-too-old`) in its place.
- The link status line (`connecting-to`, `failed`, `no-contact`) shows under a waiting dashboard and in the status
  panel. `no-ais` and `no-ai-list` are the whole-window line when the server gives no AI tab.

### Server dialog (iOS and Android)

| key | value | source |
|---|---|---|
| `ui_text.server_title` | "Server" | config.json |
| `ui_text.server_description` | "Your login and the server's name, as user@host." | config.json |
| `ui_text.server_placeholder` | "you@your-mac.your-tailnet.ts.net" | config.json |
| `ui_text.change_server` | "Change server" | config.json |
| `const:src/main_ios.cpp:192:kept` | "Kept. nexus connects to " + `<address>` + " the next time it opens." | src/main_ios.cpp:192 |
| `const:src/main_android.cpp:495:kept` | "Kept. nexus connects to " + `<address>` + " the next time it opens." | src/main_android.cpp:495 |
| `const:src/server_choice.cpp:35:shape` | "type the server as " + ("user@host" or "host or user@host") | src/server_choice.cpp:35 |
| `const:src/server_choice.cpp:39:too-long` | "the server is longer than " + `<max>` + " bytes" | src/server_choice.cpp:39 |
| `const:src/server_choice.cpp:44:one-word` | "the server is one word, " + `<shape>` + ", with no spaces or control characters" | src/server_choice.cpp:44 |
| `const:src/server_choice.cpp:55:no-user` | "there is no user before the @" | src/server_choice.cpp:55 |
| `const:src/server_choice.cpp:60:user-chars` | "the user takes letters, digits, ., _ and - only" | src/server_choice.cpp:60 |
| `const:src/server_choice.cpp:65:need-user` | "name the user too, as user@host: this device has no ssh config to supply one" | src/server_choice.cpp:65 |
| `const:src/server_choice.cpp:69:no-host` | "there is no host after the @" | src/server_choice.cpp:69 |
| `const:src/server_choice.cpp:74:ipv6` | "a bracketed host is an IPv6 address, as [::1]" | src/server_choice.cpp:74 |
| `const:src/server_choice.cpp:85:host-start` | "the host cannot start with - or ." | src/server_choice.cpp:85 |
| `const:src/server_choice.cpp:90:host-chars` | "the host takes letters, digits, ., - and : only" | src/server_choice.cpp:90 |

The dialog (`src/view.cpp:7754-7778`) asks for the server where the window has none to start with: the phone and
tablet apps. `change_server` is the button under the status line once one is kept (`src/view.cpp:9009`). The field's
problem line is one of the `server_choice.cpp` reasons or `kept`.

## Service tabs

| key | value | source |
|---|---|---|
| `ui_text.service_required` | "Connect to a server and configure a service for this tab type." | config.json |
| `ui_text.renderer_unavailable` | "The native renderer for this tab is unavailable. Check its registration." | config.json |
| `window.star:handle[window].unregistered` | "This tab type is no longer registered." | window.star:946 |
| `const:src/frame_host.cpp:1854:service-disconnected` | "The server is disconnected. The buffer is kept." | src/frame_host.cpp:1854 |
| `const:src/frame_host.cpp:1856:service-size` | "The service takes nonempty text of up to 32 KiB. The buffer is kept." | src/frame_host.cpp:1856 |
| `const:src/frame_host.cpp:1868:service-missing` | "No conversation with " + `<service>` + " is available on the server. The buffer is kept." | src/frame_host.cpp:1868 |

Extension tabs (`tab_types` plugins; the shipped config declares none, so these do not show in vanilla).

## Dashboard

| key | value | source |
|---|---|---|
| `tab_labels.sprint` | "Dashboard" | config.json |
| `ui_text.dashboard_unavailable` | "this build has no dashboard" | config.json |
| `ui_text.dashboard_failed` | "Dashboard unavailable" | config.json |
| `const:src/board.cpp:537:waiting-lookup` | "waiting for nexus-server to say where this dashboard is" | src/board.cpp:537 |
| `const:src/board.cpp:1024:friends-heading` | "Friends" → "AIs" | src/board.cpp:1024 |
| `const:src/board.cpp:1027:friend-column` | "friend" → "AI" | src/board.cpp:1027 |
| `const:src/board.cpp:1029:wordmark` | "nexus" | src/board.cpp:1029 |

- `tab_labels.sprint`: the dashboard tab's label (`window.star:828`).
- The line in place of the page: `dashboard_unavailable` by default; `waiting-lookup` while the server has not said
  where the page is; `dashboard_failed` once a load failed (`src/view.cpp:2398-2405`). The load errors
  (`src/board.cpp:876-919`, `:125-127`) go to the log only (AGENTS.md, Glenn 2026-11-29: "that's a nasty error message
  there (long and farty)").
- `friends-heading`, `friend-column`: the window renames the dashboard page's own words when they are exactly "Friends"
  and "friend". `wordmark` sets the page's `wordmark` element; `ver` is set to the build version.

## Terminals

| key | value | source |
|---|---|---|
| `const:src/remote_terminals.cpp:294:title` | "Terminal" | src/remote_terminals.cpp:294 |
| `const:src/remote_terminals.cpp:127:at-limit` | "The server runs as many terminals as it can (" + `<16>` + "). Close this tab and one of the others, then open a terminal again." | src/remote_terminals.cpp:127 |
| `const:src/remote_terminals.cpp:129:not-started` | "The server did not start this terminal; its log says why. Close this tab and open another." | src/remote_terminals.cpp:129 |
| `const:src/remote_terminals.cpp:285:old-server` | "This server runs no terminals: it is older than they are. Update nexus-server, then open one again." | src/remote_terminals.cpp:285 |
| `const:src/sync/terminal_state.h:76:restarted` | "This terminal ended when nexus-server restarted." | src/sync/terminal_state.h:76 |
| `const:src/terminals.cpp:240:measure` | "Could not measure the terminal to start its shell. Close the tab and open it again." | src/terminals.cpp:240 |
| `const:src/remote_terminals.cpp:227:key-esc` | "esc" | src/remote_terminals.cpp:227 |
| `const:src/remote_terminals.cpp:227:key-tab` | "tab" | src/remote_terminals.cpp:227 |
| `const:src/remote_terminals.cpp:227:key-ctrl` | "ctrl" | src/remote_terminals.cpp:227 |
| `const:src/remote_terminals.cpp:248:close` | "close" | src/remote_terminals.cpp:248 |
| `const:src/terminal_launch.cpp:156:again` | "then open a new terminal tab" | src/terminal_launch.cpp:156 |
| `const:src/terminal_launch.cpp:160:wsl-missing` | "WSL2 is not installed: " + ("Windows gave no system directory to find wsl.exe in" or `<program>` + " was not found") + ". Install it with `wsl --install` in PowerShell and restart Windows, " + `<again>` | src/terminal_launch.cpp:160 |
| `const:src/terminal_launch.cpp:166:wsl-timeout` | "WSL2 did not answer: `" + `<command>` + "` did not finish within " + `<60>` + " seconds. Run `wsl --status` in PowerShell to see why, " + `<again>` | src/terminal_launch.cpp:166 |
| `const:src/terminal_launch.cpp:185:wsl-no-distro` | "WSL2 has no Linux distribution it can start: `" + `<command>` + "` " + ("was ended by signal " or "exited with status ") + `<code>` + (" and printed nothing" or ": " + `<said>`) + ". Install one with `wsl --install -d Ubuntu` in PowerShell (or run `wsl --status` to see what is wrong), " + `<again>` | src/terminal_launch.cpp:185 |

- `title`: a terminal tab's label until its program sets a title.
- The problem lines show centred in place of the terminal (`src/view.cpp:2369`).
- Key caps and `close`: the phone's terminal key row (iPhone idiom); the arrows beside them are T8.
- WSL lines: Windows only (local terminals run in WSL2). They end with no full stop.

## Phone and voice (iPhone idiom)

| key | value | source |
|---|---|---|
| `window.star:_phone.menu_rows[new_terminal]` | "New terminal" | window.star:860 |
| `window.star:_phone.menu_rows[hide_mode]` | "Hide mode" | window.star:861 |
| `const:src/view.cpp:1020:no-ais` | "No AIs yet: the server sends them once it is reached." | src/view.cpp:1020 |
| `const:src/view.cpp:1100:open-ai` | "Open " + `<AI>` | src/view.cpp:1100 |
| `const:src/view.cpp:1107:mic-asking` | "Allow…" | src/view.cpp:1107 |
| `const:src/view.cpp:1107:mic-listening` | "Done" | src/view.cpp:1107 |
| `const:src/view.cpp:1107:mic-speaking` | "Talk over" | src/view.cpp:1107 |
| `const:src/view.cpp:1107:mic-idle` | "Talk" | src/view.cpp:1107 |
| `const:src/voice/voice_turn.cpp:97:not-allowed` | "The microphone or speech recognition is not allowed for nexus. Allow both in Settings > Privacy & Security, then tap the microphone again." | src/voice/voice_turn.cpp:97 |
| `const:src/voice/voice_turn.cpp:124:to-ai` | "To " + `<AI>` | src/voice/voice_turn.cpp:124 |
| `const:src/voice/voice_turn.cpp:132:ambiguous` | `<A, B or C>` + "? Nothing was sent: say the name again, or edit the draft and send it." | src/voice/voice_turn.cpp:132 |
| `const:src/voice/voice_turn.cpp:139:heard-nothing` | "Heard nothing; nothing was sent." | src/voice/voice_turn.cpp:139 |
| `const:src/voice/voice_turn.cpp:142:no-ai-yet` | "No AI to send it to yet: the server sends them once it is reached. It is in the draft." | src/voice/voice_turn.cpp:142 |
| `const:src/voice/voice_turn.cpp:161:stopped` | "Speech recognition stopped without saying why." | src/voice/voice_turn.cpp:161 |
| `const:src/voice/voice_turn.cpp:164:in-draft` | " What was heard is in the draft." | src/voice/voice_turn.cpp:164 |
| `const:src/voice/voice_host.cpp:13:no-speech` | "This build of nexus has no speech recognition, so it cannot listen. Type the prompt instead." | src/voice/voice_host.cpp:13 |
| `const:src/voice/voice_host.cpp:66:code` | "(code)" | src/voice/voice_host.cpp:66 |
| `const:src/voice/speech_apple.mm:58:language` | "Speech recognition does not support the language " + `<lang>` + ". Set the device's language to one it supports (Settings > General > Language & Region)." | src/voice/speech_apple.mm:58 |
| `const:src/voice/speech_apple.mm:61:on-device` | "On-device speech recognition is not available for " + `<lang>` + " on this device, and nexus never sends what you say to a server. Turn on Siri once (Settings > Siri) so the device downloads its speech model, or pick a language with on-device support." | src/voice/speech_apple.mm:61 |
| `const:src/voice/speech_apple.mm:65:not-now` | "Speech recognition is not available right now. Try again in a moment." | src/voice/speech_apple.mm:65 |
| `const:src/voice/speech_apple.mm:75:stopped-error` | "Speech recognition stopped: " + `<description>` + " (" + `<domain>` + " " + `<code>` + "). Tap the microphone to try again." | src/voice/speech_apple.mm:75 |
| `const:src/voice/speech_apple.mm:136:restricted` | "Speech recognition is restricted on this device (Screen Time or a profile). Lift the restriction in Settings > Screen Time, then tap the microphone again." | src/voice/speech_apple.mm:136 |
| `const:src/voice/speech_apple.mm:138:speech-denied` | "Speech recognition is not allowed for nexus. Allow it in Settings > Privacy & Security > Speech Recognition, then tap the microphone again." | src/voice/speech_apple.mm:138 |
| `const:src/voice/speech_apple.mm:144:mic-denied` | "The microphone is not allowed for nexus. Allow it in Settings > Privacy & Security > Microphone, then tap the microphone again." | src/voice/speech_apple.mm:144 |
| `const:src/voice/speech_apple.mm:173:mic-start` | "The microphone could not start: " + `<description>` + ". Close any app recording audio, then tap the microphone again." | src/voice/speech_apple.mm:173 |
| `const:src/voice/speech_apple.mm:188:no-mic` | "No microphone is available. Connect one (or allow it in Settings), then tap the microphone again." | src/voice/speech_apple.mm:188 |
| `const:src/voice/speech_apple.mm:201:mic-start-2` | "The microphone could not start: " + `<description>` + ". Tap the microphone to try again." | src/voice/speech_apple.mm:201 |
| `const:src/voice/speech_apple.mm:330:no-file` | "No readable audio file at " + `<path>` + "." | src/voice/speech_apple.mm:330 |
| `const:cmake/ios_info.plist.in:92:mic-purpose` | "nexus listens while you hold a conversation by voice, and sends what you say to the AI you name." | cmake/ios_info.plist.in:92 |
| `const:cmake/ios_info.plist.in:94:speech-purpose` | "nexus turns what you say into a prompt on this device: your speech never leaves it." | cmake/ios_info.plist.in:94 |
| `const:cmake/ios_info.plist.in:96:network-purpose` | "nexus reaches your nexus-server over ssh and mosh when the server is on your local network." | cmake/ios_info.plist.in:96 |
| `const:cmake/ios_info.plist.in:98:faceid-purpose` | "nexus shows nothing until you unlock it with Face ID or your passcode." | cmake/ios_info.plist.in:98 |

- The phone menu (the list of tabs): its rows after the tabs are `menu_rows` (New terminal only while the window can
  open terminals). With no tabs, `no-ais` shows in the list.
- `open-ai` and the mic button's word sit at the bottom of the list; the voice line (`voice_turn.cpp`,
  `speech_apple.mm`) shows above them. `<AI>` is the AI's name with its first letter upper-cased.
- `code`: what speech says in place of a fenced code block when a reply is read aloud.
- `*-purpose`: the system's permission prompts on iOS (Info.plist).
- `no-file`: only for the `--voice-file` test launch.

## Notifications

| key | value | source |
|---|---|---|
| `ui_text.notification_question_title` | "{ai} has a question" | config.json |
| `ui_text.notification_finished_title` | "{ai} finished" | config.json |
| `ui_text.notification_failed_title` | "{ai} needs you" | config.json |
| `ui_text.notification_question_body` | "{ai} asked you something." | config.json |
| `ui_text.notification_finished_body` | "{ai} finished a long turn." | config.json |
| `ui_text.notification_failed_body` | "{ai} ran into a problem." | config.json |
| `const:src/desktop_notify.cpp:404:app-name` | "nexus" | src/desktop_notify.cpp:404 |
| `const:src/desktop_notify.cpp:410:action` | "Show" | src/desktop_notify.cpp:410 |
| `const:src/platform_win.cpp:282:tray-tip` | "nexus: an AI needs you" | src/platform_win.cpp:282 |
| `const:src/platform_win.cpp:300:balloon-title` | "nexus" | src/platform_win.cpp:300 |
| `const:src/platform_mac.mm:609:title-fallback` | @"nexus" | src/platform_mac.mm:609 |
| `const:src/platform_ios.mm:144:title-fallback` | @"nexus" | src/platform_ios.mm:144 |

- Title and body by reason (question, finished, failed) (`src/frame_host.cpp:2249-2259`). `{ai}` is the AI's name
  with its first letter upper-cased in C++. When the server gave text for the mark, that text replaces the body.
- Linux: sent with app name `app-name` and one action, `action`, which opens the session (`src/desktop_notify.cpp`).
- Windows: a balloon on a tray icon whose hover tip is `tray-tip`; an empty title falls back to `balloon-title`.
- macOS and iOS: an empty title falls back to `title-fallback`. Android: undetermined.

## Launch errors and window names

| key | value | source |
|---|---|---|
| `const:src/main.cpp:1103:hotkey-failed` | "nexus: the overlay hotkey (key code %u) did not register (status %d: %s), so only launching nexus shows the overlay; another app may hold the key: edit overlay_hotkey in the client profile" | src/main.cpp:1103 |
| `const:src/main.cpp:1106:hotkey-held` | "another app or the system holds it" | src/main.cpp:1106 |
| `const:src/main.cpp:1106:no-hotkeys` | "no global hotkeys" | src/main.cpp:1106 |
| `const:src/platform_win.cpp:129:log-footer` | "\n\nnexus writes its errors to " + `<log path>` + "." | src/platform_win.cpp:129 |
| `const:src/platform_win.cpp:131:box-title` | L"nexus" | src/platform_win.cpp:131 |
| `const:src/platform_linux.cpp:52:notice-title` | "nexus" | src/platform_linux.cpp:52 |
| `const:src/main.cpp:2127:restart-failed` | "Restart failed: " + `<why>` + ". This window keeps running." | src/main.cpp:2127 |
| `const:src/main.cpp:2376:window-title` | "nexus" | src/main.cpp:2376 |
| `const:src/main_ios.cpp:850:window-title` | "nexus" | src/main_ios.cpp:850 |
| `const:src/main_android.cpp:875:window-title` | "nexus" | src/main_android.cpp:875 |
| `const:src/hotkey_portal.cpp:25:portal-description` | "Show or hide nexus" | src/hotkey_portal.cpp:25 |

- `hotkey-failed`: the one launch failure told to the person. Windows: a message box titled `box-title` with
  `log-footer` added. Linux: a desktop notification titled `notice-title`. macOS and iOS: stderr only
  (`showLaunchError` is empty there).
- `restart-failed`: `/restart` could not restart the window; shown as the problem line.
- `portal-description`: the Linux shortcut dialog's name for the overlay hotkey (portal; not on GNOME or KDE).

## Window commands and other problem lines

| key | value | source |
|---|---|---|
| `ui_text.restart_unsupported` | "/restart is not supported here yet: quit nexus and start it again. The server and the AIs keep running either way." | config.json |
| `ui_text.quit_unsupported` | "This window cannot quit itself." | config.json |
| `ui_text.help_failed` | "/help: {reason}" | config.json |
| `ui_text.help_missing` | "the client policy gives no help sheet" | config.json |
| `const:src/ui_sounds.cpp:31:quiet-needs-ai` | "Select a connected AI conversation to change its sound." | src/ui_sounds.cpp:31 |
| `window.star:_REMOVED_COMMANDS[/select]` | "Use /account <email>." | window.star:105 |
| `window.star:_REMOVED_COMMANDS[/switch]` | "Use /account <email>." | window.star:105 |
| `window.star:_REMOVED_COMMANDS[/login]` | "Use /account <email>." | window.star:106 |
| `window.star:_COMMAND_PROBLEMS[/quiet]` | "/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on." | window.star:141 |
| `window.star:_COMMAND_PROBLEMS[/loud]` | "/loud takes nothing after it: it turns sounds back on." | window.star:142 |
| `window.star:_COMMAND_PROBLEMS[/quit]` | "/quit takes nothing after it: type /quit alone to quit this window." | window.star:143 |
| `window.star:_COMMAND_PROBLEMS[/logout]` | "/logout takes nothing after it: it signs out of this conversation's account." | window.star:144 |
| `window.star:_COMMAND_PROBLEMS[/secrets]` | "Use /secrets, /secrets NAME or /secrets set NAME." | window.star:145 |
| `window.star:_command_problem[/account]` | "Close the open picker first, then press Enter on " + name + "." | window.star:154 |
| `window.star:_command_problem[other]` | name + " takes nothing after it." + (" " + usage[0]) | window.star:156 |
| `window.star:handle[prompt_key].restart_words` | "/restart takes nothing after it. It restarts this window only, never the server or any AI's session." | window.star:1191 |
| `window.star:handle[prompt_key].logout_hint` | "Press Enter to sign out of the selected account." | window.star:1210 |

- `restart_unsupported`, `quit_unsupported`: a platform without restart or quit (`src/view.cpp:5826`, `:5863`).
  `help_failed`: the help event failed; `{reason}` is the policy's, else `help_missing` (`src/view.cpp:10031`).
- `quiet-needs-ai`: `/quiet` or `/loud` off a connected AI tab.
- Removed commands, typed with Enter, are never sent; the line shows as a notice. A window command with words after it
  it does not take shows its `_COMMAND_PROBLEMS` line, else `_command_problem`'s; `usage[0]` is the command's first
  help row as "<form>: <text>" (`window.star:136`). `/help <anything>` opens help and `/stop <anything>` stops, so
  those show no line. `logout_hint`: Command-Enter on a draft of exactly "/logout".
- Owner rule (Glenn, 2026-12-01, quoted at `window.star:139`): "Please do not show me noise like this" — one short line
  says what is wrong; never that something was not sent.

## Help sheet

### Sheet words

| key | value | source |
|---|---|---|
| `help.title` | "nexus help" | window.star:427 |
| `help.intro` | "" | window.star:428 |
| `help.close_text` | "Close" | window.star:429 |
| `help.version_format` | "nexus v{version}" | window.star:432 |
| `help.more_title` | "More" | window.star:433 |
| `window.star:_help_sheet.intro` | "Type to talk to this tab's AI: " + keys | window.star:682 |
| `window.star:_help_sheet.intro_hold` | submit + " queues, " + send + " sends." | window.star:679 |
| `window.star:_help_sheet.intro_send` | send + " sends." | window.star:681 |

- The shipped config has no `help` key; every `help.*` value above is the Starlark default (configurable:
  `help.<key>`).
- Title: `version_format` with the running version ("nexus v1.0.4"); `help.title` when the version is unknown or the
  format is "". Close: the close key's name and `close_text`.
- Intro: `help.intro` when set, else `_help_sheet.intro`. With `hold_on_enter` true (shipped) the keys part is
  `intro_hold`: on macOS "return queues, ⌘ return sends."; on Linux and Windows "Enter queues, Alt+Enter sends."
  (key names are T8 / the help part).
- `more_title`: the last group's title for rows no group takes (empty in vanilla).

### Group titles

| key | value | source |
|---|---|---|
| `window.star:_HELP_SECTIONS[all].title` | "" | window.star:357 |
| `window.star:_HELP_GROUPS[0].title` | "Essentials" | window.star:366 |
| `window.star:_HELP_GROUPS[1].title` | "AI" | window.star:367 |
| `window.star:_HELP_GROUPS[2].title` | "Sound" | window.star:372 |
| `window.star:_HELP_GROUPS[3].title` | "Prompt" | window.star:373 |
| `window.star:_HELP_GROUPS[4].title` | "Tabs" | window.star:377 |
| `window.star:_HELP_GROUPS[5].title` | "Conversation" | window.star:380 |
| `window.star:_HELP_GROUPS[6].title` | "Model and account" | window.star:382 |

Configurable: `help.sections`, `help.groups`. Which rows each group holds, and which are unlisted, is the help part.

### Command rows (`_COMMAND_HELP`)

| key | value | source |
|---|---|---|
| `window.star:_COMMAND_HELP[/clear]` | "Clear conversation" | window.star:66 |
| `window.star:_COMMAND_HELP[/compact]` | "Compact conversation" | window.star:67 |
| `window.star:_COMMAND_HELP[/goal <text>]` | "Set goal" | window.star:68 |
| `window.star:_COMMAND_HELP[/goal]` | "Show goal" | window.star:69 |
| `window.star:_COMMAND_HELP[/goal clear]` | "Clear goal" | window.star:70 |
| `window.star:_COMMAND_HELP[/name <words>]` | "Name session" | window.star:73 |
| `window.star:_COMMAND_HELP[/stop]` | "Stop AI" | window.star:74 |
| `window.star:_COMMAND_HELP[/model <model> <effort>]` | "Switch model" | window.star:77 |
| `window.star:_COMMAND_HELP[/effort <level>]` | "Set effort" | window.star:78 |
| `window.star:_COMMAND_HELP[/account <email>]` | "Switch account" | window.star:82 |
| `window.star:_COMMAND_HELP[/logout]` | "Log out" | window.star:83 |
| `window.star:_COMMAND_HELP[/usage]` | "Show usage" | window.star:84 |
| `window.star:_COMMAND_HELP[/info]` | "Show info" | window.star:85 |
| `window.star:_COMMAND_HELP[/help]` | "Show help" | window.star:86 |
| `window.star:_COMMAND_HELP[/quiet]` | "Mute sounds" | window.star:87 |
| `window.star:_COMMAND_HELP[/loud]` | "Unmute sounds" | window.star:88 |
| `window.star:_COMMAND_HELP[/restart]` | "Restart window" | window.star:89 |
| `window.star:_COMMAND_HELP[/close]` | "Close session" | window.star:90 |
| `window.star:_COMMAND_HELP[/quit]` | "Quit window" | window.star:91 |

The form (left, as typed) and its text (right). "/goal" (show) is never on the sheet (`_UNLISTED_FORMS`); /help,
/restart, /close and /quit are in `_HELP_UNLISTED`. Each row's text is also the usage line of `_command_problem`.
Configurable: `command_help` (`{"<form>": "<text>"}`) rewords or adds rows.

### Key rows (`_help_key_rows`)

| key | value | source |
|---|---|---|
| `window.star:_help_key_rows[send_now].hold` | "Send queue" | window.star:514 |
| `window.star:_help_key_rows[force_send]` | "Force full send" | window.star:515 |
| `window.star:_help_key_rows[hold]` | "Add prompt to queue" | window.star:516 |
| `window.star:_help_key_rows[send_now].plain` | "Send prompt" | window.star:518 |
| `window.star:_help_key_rows[stop]` | "Stop AI" | window.star:521 |
| `window.star:_help_key_rows[escape]` | "Close menu or hide nexus" | window.star:522 |
| `window.star:_help_key_rows[overlay]` | "Show or hide nexus" | window.star:523 |
| `window.star:_help_key_rows[help]` | "Show help" | window.star:525 |
| `window.star:_help_key_rows[model/effort]` | "Choose " + kind | window.star:529 |
| `window.star:_help_key_rows[account_switch]` | "Switch account (empty prompt)" | window.star:531 |
| `window.star:_help_key_rows[picker]` | "Move, pick or close menu" | window.star:533 |
| `window.star:_help_key_rows[complete]` | "Complete model or effort" | window.star:534 |
| `window.star:_help_key_rows[limit_account]` | "At limit: other account" | window.star:536 |
| `window.star:_help_key_rows[limit_model]` | "At limit: other model" | window.star:537 |
| `window.star:_help_key_rows[account_shortcut]` | "Account: " + command | window.star:539 |
| `window.star:_help_key_rows[account_picker_shortcut]` | "Account menu: " + command | window.star:541 |
| `window.star:_help_key_rows[tab_select].range` | "Go to tab 1 to " + str(len(tabs)) | window.star:546 |
| `window.star:_help_key_rows[tab_select].few` | "Go to tab by number" | window.star:548 |
| `window.star:_help_key_rows[tab_step]` | "Previous or next tab" | window.star:550 |
| `window.star:_help_key_rows[session_new]` | "New session with this AI" | window.star:551 |
| `window.star:_help_key_rows[session_step]` | "Session menu: previous or next" | window.star:553 |
| `window.star:_help_key_rows[terminal_open]` | "Open terminal" | window.star:554 |
| `window.star:_help_key_rows[tab_close]` | "Close terminal" | window.star:558 |
| `window.star:_help_key_rows[session_archive]` | "Archive session" | window.star:559 |
| `window.star:_help_key_rows[tab_move]` | "Move tab left or right" | window.star:561 |
| `window.star:_help_key_rows[dashboard_reload]` | "Reload dashboard" | window.star:562 |
| `window.star:_help_key_rows[tab_type]` | ("Open", "Close", "Run") + " " + title | window.star:564 |
| `window.star:_help_key_rows[scroll_page]` | "Scroll page" | window.star:571 |
| `window.star:_help_key_rows[scroll_top]` | "Go to oldest" | window.star:572 |
| `window.star:_help_key_rows[scroll_bottom]` | "Go to newest" | window.star:573 |
| `window.star:_help_key_rows[hide_mode]` | "Hide or show AI chatter" | window.star:574 |
| `window.star:_help_key_rows[quote_click]` | "Quote in prompt" | window.star:575 |
| `window.star:_help_key_rows[quote_click].key` | "double-click" | window.star:575 |
| `window.star:_help_key_rows[select_message]` | "Select message" | window.star:577 |
| `window.star:_help_key_rows[quote_selected]` | "Quote or drop selection" | window.star:578 |
| `window.star:_help_key_rows[copy_message]` | "Copy message" | window.star:579 |
| `window.star:_help_key_rows[find_open]` | "Find in conversation" | window.star:582 |
| `window.star:_help_key_rows[find_next]` | "Next match" | window.star:583 |
| `window.star:_help_key_rows[find_previous]` | "Previous match" | window.star:584 |
| `window.star:_help_key_rows[find_bar_step]` | "In find: next or previous" | window.star:586 |
| `window.star:_help_key_rows[find_bar_close]` | "Close find" | window.star:587 |
| `window.star:_help_key_rows[newline]` | "New line" | window.star:589 |
| `window.star:_help_key_rows[prompt_history]` | "Prompt history (empty prompt)" | window.star:594 |
| `window.star:_help_key_rows[clear_draft]` | "Clear prompt, queue and attachments" | window.star:595 |
| `window.star:_help_key_rows[select_edge]` | "Select to start or end" | window.star:597 |
| `window.star:_help_key_rows[word_move]` | "Move by word" | window.star:603 |
| `window.star:_help_key_rows[word_delete]` | "Delete word" | window.star:604 |
| `window.star:_help_key_rows[line_move]` | "Move up or down" | window.star:605 |
| `window.star:_help_key_rows[clipboard]` | "Copy, cut or paste" | window.star:607 |
| `window.star:_help_key_rows[remove_attachment]` | "Remove attachment" | window.star:608 |
| `window.star:_help_key_rows[zoom_in]` | "Larger text" | window.star:611 |
| `window.star:_help_key_rows[zoom_out]` | "Smaller text" | window.star:612 |
| `window.star:_help_key_rows[hide_app]` | "Hide nexus (keeps running)" | window.star:615 |

- With `hold_on_enter` true (shipped), the `send_now` row reads `.hold`, and `force_send` shows; false, `.plain`.
- A row shows only when its keys are bound (or it has fixed key text). Rows in `_HELP_UNLISTED` are left off the sheet
  in vanilla but listed here because a fork may list them back (`help.unlisted`). `hide_app` is macOS and iPad only.
- `account_switch`, `account_shortcut`, `account_picker_shortcut` and `dashboard_reload` have no keys in the shipped
  config, so they do not show.
- None of these texts is a config key; a fork edits the Starlark. Key names in the left column are the help part's.

## Tab and clock names

| key | value | source |
|---|---|---|
| `clock.weekdays` | ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"] | config.json |
| `clock.months` | ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"] | config.json |
| `clock.am` | "AM" | config.json |
| `clock.pm` | "PM" | config.json |

- These names fill the strip's clock (`window.star:_clock`; its format and visibility are the chrome part) and the
  credits reset line. Fallbacks in `window.star:9-10`, `:21` and `src/ui_settings.h` `UiClockNames` are the same.
- An AI tab's label is the AI's name with its first letter upper-cased (`window.star:828`); a dashboard's is
  `tab_labels.sprint`; a terminal's is its program's title, else `const:src/remote_terminals.cpp:294:title`.

## `ui_text` keys the window never shows

| key | value | source |
|---|---|---|
| `ui_text.cancel` | "Cancel" | config.json |
| `ui_text.logout_confirmation` | "Sign {ai} out of {account}? This deletes its saved login." | config.json |
| `ui_text.logout_needs_sign_in` | "{ai} will ask you to sign in." | config.json |
| `ui_text.secret_requested_by_app` | "asked by nexus" | config.json |
| `ui_text.secret_requested_by` | "asked by {asker}" | config.json |

No code in `src/`, `policy/rules/client/` or `policy/native/` reads these five. The window still accepts them (the
validator takes every generated key).

## Disagreements

1. `ui_text.logout_confirmation` (config.json) is never read; the `/logout` modal asks `window.star:_modals[logout].title`
   ("Log out of {account}?", `window.star:267`).
2. `ui_text.secret_requested_by` / `secret_requested_by_app` (config.json) are ignored; C++ prefixes `<asker>` + ": "
   (`src/view.cpp:10049`) and nothing for nexus.
3. `ui_text.cancel` and `ui_text.logout_needs_sign_in` (config.json) are read nowhere.
4. `ui_text.sign_in_server_machine` vs `src/frame_host.cpp:1202`, `:1399`, `:567` (longer forms naming the account).
5. `ui_text.sign_in_bad_address` vs `src/frame_host.cpp:522` (names the account, adds "Restart sign-in on the server.").
6. `ui_text.sign_in_other_window` / `sign_in_other_tab` repeated as literals at `src/frame_host.cpp:1207`, `:1404`,
   `:1211` (same words; a reworded key does not reach them).
7. `ui_text.connect_sign_out` "Connect to ... to sign out." vs `src/frame_host.cpp:1533`, `:1881` "Reconnect to ...
   before signing out."
8. `ui_text.clipboard_size` vs `src/frame_host.cpp:2384` and `src/main.cpp:522` "Attachments support 32 MiB per
   file." and `src/frame_host.cpp:2944`.
9. `window.star:_COMMAND_PROBLEMS[/secrets]` (`window.star:145`) repeats `ui_text.secrets_usage` word for word.
10. `close_session.*` (config.json) repeated in `window.star:_CLOSE_SESSION` (`:225-228`); same words today.
11. Same words twice: `window.star:861` "Hide mode" = `ui_text.hide_mode_item`; `window.star:1062` "Model"/"Effort" =
    `ui_text.model_item_unknown`/`effort_item_unknown`; `src/hotkey_portal.cpp:25` = `window.star:523` "Show or hide
    nexus"; `window.star:83` "Log out" = `ui_text.sign_out_title`.
12. `ui_text.image_named` "{alt} ({path})" vs hand-built `src/view.cpp:4665` for non-AI messages.
13. `src/account_menu.h:34` `kSignInAnotherRow` is a stale copy of `ui_text.sign_in_another` (drawn row uses the key).
14. `ui_text.session_new_prompt` "Let's begin" vs `src/frame_host.cpp:1067` `""` before the window has a look.
15. `src/view.cpp:9238` `cutLine` reads compiled `UiText{}.cut_prompt`, not the live key; only tests call it
    (`tests/window/test_input.cpp:9621`), the window uses the live key (`src/view.cpp:9265`).
16. "32 KB" in `ui_text.combined_message_limit` and `cut_prompt` vs "32 KiB" at `src/frame_host.cpp:1856` and "KiB" at
    `src/sync/client.cpp:77`; the text does not follow `kPromptBytes` (`src/view.h:1100`).
17. `ui_text.cut_prompt` has no singular: "1 of 1 bytes were left out" (`tests/window/test_input.cpp:9622`).
18. `src/frame_host.cpp:671` calls every non-Claude code-paste provider "Antigravity" and its page "Google".
19. System unlock reason "unlock nexus" (`src/lock_mac.mm:67`, `src/lock_win.cpp:73`) vs "Unlock nexus"
    (`src/lock_ios.mm:60`).
20. Placeholders: `ui_text` uses `{ai}`, `driver_messages` uses `{AI}`.
21. Limit offer says "Fable" and maps only "opus" to "Opus" (`window.star:959-970`), whatever model ran out.
22. Catalogue corrections: `src/main.cpp:1243` and `src/board.cpp:876-919` lines are log-only (or replaced by
    `ui_text.dashboard_failed`); the account caption (`src/frame_host.cpp:1761-1775`) is unreachable with shipped
    `centered_account_menu: true`.
23. AGENTS.md "Fixed text is short ... no trailing explanation" (owner, 2026-12-02) vs long shipped lines such as
    `ui_text.restart_unsupported`, `close_session.ask`, `src/frame_host.cpp:202`, `:616-623`.

## Undetermined

- Android lock method words: no `lock_android` authenticator found in `src/`; whether Android locks and what it names
  is not determined from `src/main_android.cpp`.
- Android notifications: no notification path found in `src/main_android.cpp` or `src/platform_*`.
- Link-layer problem text (ssh and mosh failures, host-key changes) reaches `linkStatus`'s `<problem>` from
  `src/link/*`; those sentences were not catalogued.
- Server-worded notices the transcript shows (account switch, sign-in and sign-out notices, `/usage`, `/info`,
  `/goal`, purchase-command refusals) are written in `policy/rules/server/*.star` and `src/server/*`; out of the
  client's scope here except `driver_messages`.
- `src/chat_markdown.cpp:152` " (url)": written into a link's text for the plain/voice form; whether the transcript
  draws it was not traced.
- `src/main.cpp:1923` `clientBundleNote` transcript line: only for a customized bundle, so not vanilla; its words are
  in `policy/stale.h`, not read.
