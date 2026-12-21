# 02 Words

Every sentence, label, caption, problem line, notification and menu text vanilla nexus shows the person. Glyphs are in
part 03; key names on the help sheet and every card's layout and keys are in part 07; other keys are in parts 05 and 10.
This part draws nothing, so it names no shape. Words are values: each group below has one short lead saying when its
words show, then a `| key | words |` table.

## 2.1 How words reach the window

The window takes its words from the client policy. `config.json`'s `ui_text` object is passed through unchanged by the
shipped Starlark and read by the window. The window's compiled fallbacks for the seven `ui_*` groups (including `ui_text`) are generated from the same
`config.json`, so no `ui_text` fallback differs from the shipped value. A person changes any word with `ui_text.<key>`. Other config word groups:
`close_session`, `driver_messages`, `tab_labels`, `clock`, `transcript_style.compaction`,
`transcript_style.tool_previews`, `command_help`, `help.*` and `account_auto_label` (the last two read with a Starlark
default; the shipped config has neither key).

A `{name}` field is filled in one pass. There are no plural forms. A key `window.star:<name>` is a Starlark literal a
fork edits; a key `(fixed) <name>` is a C++ literal no config changes. In the words, `<x>` is a value the window inserts,
"a / b" lists alternatives, and "(…)" around a part means it shows only when it applies.

Every fixed line aims at verb and object, with no articles, no possessives and no trailing explanation (R028). Many
shipped lines are longer; that is a style aim, not a pass/fail rule.

Two kinds of line recur:

- **Problem line**: one short line above the prompt saying why a key or command did nothing. The person's next key
  clears it (part 05). It is the window's own answer, never a transcript entry.
- **Whole-window line**: one centred line in place of a tab's content (connecting, a terminal's or dashboard's problem).

## 2.2 Sign-in

A signed-out AI's tab shows the account picker (R122); Enter on a row signs in to it (R124). The card carries no status
text while a sign-in runs (R123). A line under it says only what the person must do next, or why the sign-in page did
not open, in the tab that started it. A secret-ask card (2.12) asks for a pasted sign-in code when the provider gives
one.

Build this: no progress line shows during a sign-in ("Code submitted…", "Switching accounts…", "Waiting for the server
to open sign-in…", "Signing in to …"); each states nothing (R123).

| key | words |
|---|---|
| `ui_text.sign_in_title` | Sign in |
| `ui_text.sign_in_action` | Sign in to {account} |
| `ui_text.sign_in_hint` | Press Enter or click to sign in. |
| `ui_text.sign_in_locked` | Unlock nexus to sign in. |
| `ui_text.sign_in_other_tab` | Continue this sign-in in the tab that started it. |
| `ui_text.sign_in_other_window` | This sign-in is open in another nexus window. |
| `ui_text.sign_in_opening` | Opening the sign-in page… |
| `ui_text.sign_in_bad_address` | The sign-in address failed validation. |
| `ui_text.sign_in_server_machine` | Open nexus on the server machine to sign in. |
| `ui_text.sign_in_callback_gone` | The sign-in callback is no longer waiting. Retry when this attempt ends. |
| `ui_text.sign_in_code_name` | sign-in code |
| `ui_text.sign_in_code_hint` | Paste the code here |
| (fixed) device-code | Enter the code `<code>` on the `<provider>` page that opened, and approve it there. nexus finishes signing in by itself. |
| (fixed) providers | Claude, Antigravity, Grok, Muse, Codex (for claude, antigravity, grok, muse, codex; another shows its id) |
| (fixed) not-a-code | That is not a sign-in code. Paste the code the sign-in page shows, on one line. |
| (fixed) forward-failed-why | nexus could not open the sign-in connection: `<missing>`. |
| (fixed) forward-failed-codex | nexus could not open the sign-in connection. Check SSH to the server and close any other Codex login using port 1455, then click your account again. |
| (fixed) forward-failed | nexus could not connect to the private sign-in page over SSH. Click the account to retry. |
| (fixed) bad-address | `<account>`'s sign-in address failed validation. Restart sign-in on the server. |
| (fixed) waiting-page | Waiting for the `<provider>` sign-in page from the server. If none opens, open nexus on the server machine to sign in. |
| (fixed) code-unfinished | `<provider>` did not complete sign-in after you submitted the code. Click your account to open a fresh `<page>` sign-in page. |
| (fixed) reconnect | Reconnect to the nexus server to sign in. (" Your draft is kept." when a row was chosen) |
| (fixed) server-machine | Open nexus on the server machine to sign in to `<account>`. (" Your draft is kept." when a row was chosen) |
| (fixed) did-not-finish | The sign-in to `<account>` did not finish. Retry /account for this account. |

`sign_in_title` names the `/account` card (7.11) but is not drawn: the card's heading is `account_title`. `sign_in_action` and `sign_in_hint` belong to the older
sign-in card, shown only with `centered_account_menu` false (vanilla ships true). `sign_in_locked` to
`sign_in_callback_gone` say why a clicked account's page did not open, tested in table order. `<account>` is the
account's label, else its name.

Build this: the code-unfinished line names the provider the code was pasted for and its sign-in page (Claude's for
Claude, Google's for Antigravity).

When the window cannot receive a sign-in's callback on this machine, the reason becomes the sign-in line as given. These
start lower-case and end with no full stop.

| key | words |
|---|---|
| (fixed) no-sockets | the sockets could not be started |
| (fixed) no-callback | the sign-in's callback cannot be received on this machine: (`[::1] `)`<why>` |
| (fixed) callback-stopped | the sign-in's callback stopped being received: `<error>` |
| (fixed) error-n | error `<n>` |
| (fixed) socket | socket: `<error>` |
| (fixed) port | port `<port>`: `<error>` |

## 2.3 Lock

On iOS/iPadOS (and the desktop `--locked` screenshot fixture; live desktop builds remove Client Lock and Android
wires no lock screen), when nexus locks (sleep, screen lock, another user session, the background, idle), the lock card
(part 07) hides everything: a title and one line. The title changes while the system prompt is up; the line says why
it locked or why the unlock failed. `{again}` and `{retry}` take the tap form on touch, else the key form; `{detail}`
is `lock_detail` around the system's detail, or nothing. `{method}` is per platform (iOS by the device's biometry;
Linux is always unavailable, with no-unlock).

| key | words |
|---|---|
| `ui_text.lock_title` | nexus is locked |
| `ui_text.lock_title_prompting` | nexus is waiting for you |
| `ui_text.lock_prompting` | Confirm it is you with {method}. |
| `ui_text.lock_again_key` | Press Return or click here to unlock with {method}. |
| `ui_text.lock_again_tap` | Tap to unlock with {method}. |
| `ui_text.lock_sleep` | Locked when this computer went to sleep. {again} |
| `ui_text.lock_screen_lock` | Locked when the screen locked. {again} |
| `ui_text.lock_session_switch` | Locked when another user session took the screen. {again} |
| `ui_text.lock_background` | Locked when nexus went to the background. {again} |
| `ui_text.lock_idle` | Locked after a while without use. {again} |
| `ui_text.lock_detail` | ` ({detail})` |
| `ui_text.lock_failed` | Not unlocked: {method} did not confirm you{detail}. {again} |
| `ui_text.lock_cancelled` | Not unlocked: the prompt was cancelled{detail}. {again} |
| `ui_text.lock_unavailable` | Not unlocked: {method} is not available{detail}. Set it up in the system's settings, then {retry} |
| `ui_text.lock_retry_key` | press Return or click here. |
| `ui_text.lock_retry_tap` | tap here. |
| `ui_text.lock_method_macos` | Touch ID or your password |
| `ui_text.lock_method_windows` | Windows Hello |
| `ui_text.lock_method_linux` | your desktop's own screen lock |
| `ui_text.lock_method_ios_face_id` | Face ID or your passcode |
| `ui_text.lock_method_ios_touch_id` | Touch ID or your passcode |
| `ui_text.lock_method_ios_passcode` | your passcode |
| (fixed) no-unlock | nexus has no unlock of its own on Linux: the signed-in desktop session is the access control |
| (fixed) no-window | no window to ask over |
| (fixed) result-n | result `<n>` |
| (fixed) error-code | error `<code>` |
| (fixed) no-way | no way to authenticate |
| (fixed) system-reason | unlock nexus (macOS, Windows); Unlock nexus (iOS) |

system-reason is the line inside the operating system's own authentication dialog.

## 2.4 Accounts

`/account` opens the `/account` card (7.11), the AI's linked accounts; the touch account menu's accounts list (7.12)
is the AI's signed-in accounts plus a row to log in to another. `/account <email>` switches to one (R153). `/logout` asks, then logs the AI out of its account. The
account words say "log in" and "log out", never "sign in" or "sign out" for an account (R124; owner's wording,
2026-12-02).

| key | words |
|---|---|
| `ui_text.account_title` | Account |
| `ui_text.no_linked_accounts` | No accounts are linked to this AI. |
| `ui_text.no_signed_in_account` | {ai} has no signed-in account. |
| `ui_text.sign_in_another` | Log in to a new account… |
| `ui_text.open_ai_account` | Open an AI's tab to choose its account. |
| `ui_text.connect_choose_account` | Connect to the nexus server to choose an account. |
| `ui_text.account_switch_pending` | {ai} has no accounts on this server, or a switch is on its way. |
| `ui_text.select_usage` | Use {command} followed by one account email. ({command} is /account) |
| `account_auto_label` | auto |
| (fixed) auto-clash | `<label>` (account) |
| (fixed) no-such-account | No account `<typed>` here. This AI has no accounts. / Accounts: `<rows joined by ", ">` |
| (fixed) caption | Account · `<label or name>`; auto: Account · `<mode>` ( (`<label>`)); none: Account · None |

`account_title` heads the accounts list and the `/account` and signed-out cards; `no_linked_accounts` is the `/account`
card's only row with no accounts; `no_signed_in_account` the accounts list's line with none signed in, and
`sign_in_another` its last row. The next three are
problem lines off an AI tab, while disconnected, or with no rows. An account labelled the same as the auto row reads
auto-clash. The caption shows under the tab strip only with `centered_account_menu` false, so not in vanilla.

**Log out.** `/logout` with Enter opens a modal that is the question alone: Enter logs out, Escape keeps the account
(R114).

Build this: the logout modal reads `ui_text.sign_out_title` + " of {account}?", that is "Log out of {account}?", with no
buttons, no smaller line and no close box (R114).

| key | words |
|---|---|
| `ui_text.sign_out_title` | Log out |
| `ui_text.cancel` | Cancel (shipped in `config.json`, unused on screen: modals back out without a Cancel button) |
| `ui_text.logout_failed` | Could not log out. Your account is unchanged. |
| `ui_text.connect_sign_out` | Connect to the nexus server to log out. |
| `ui_text.enable_sign_out` | Enable the sign_out operation in the client prompt policy to use /logout. |
| (fixed) reconnect-log-out | Reconnect to the nexus server before logging out. |
| (fixed) unconfirmed | The server has not confirmed a selected account for this conversation. |
| (fixed) selection-changed | The selection changed. Open /logout in the conversation you want to log out of. |
| (fixed) finish-selecting | Finish selecting the account before logging out. |
| (fixed) use-enter | Use Enter in the AI prompt to log out. |

Build this: every account line says "log out" where v1.0.35 still says "sign out" (`window.star` `_COMMAND_PROBLEMS[/logout]`
and `hub.cpp` "Signing out would disconnect it.").

**Limit choice.** When the AI's model runs out of credits, a selection dialog asks what to do (7.13). Its two rows
name their keys as the help sheet prints them (`limit_choice_keys`, part 10), two spaces before the key; it has no
buttons (Rowan, 2026-12-05, under R229).
`<model>` is "Opus" for the id opus, else the id. "Fable" is fixed whatever model ran out.

| key | words |
|---|---|
| `window.star:limit.reconnecting` | Reconnecting to resume the Fable choice… |
| `window.star:limit.both` | Out of Fable. Switch to another account or drop to `<model>`? |
| `window.star:limit.account` | Out of Fable. Switch to another account? |
| `window.star:limit.model` | Out of Fable. Drop to `<model>`? |
| `window.star:limit.none` | Out of Fable. No other account or model is available. |
| `window.star:limit.account_button` | Switch to `<account>`  `<key>` |
| `window.star:limit.model_button` | Use `<model>`  `<key>` |

## 2.5 Model and effort

`/model` and `/effort` alone (or Command-M, Command-E) open a picker of what the AI's harness reports (R140). On touch,
the account drop menu under the tab holds the same choices as rows. A change prints nothing (R155).

| key | words |
|---|---|
| `ui_text.hide_mode_item` | Hide mode |
| `ui_text.model_item` | Model: {model} |
| `ui_text.model_item_unknown` | Model |
| `ui_text.effort_item` | Effort: {effort} |
| `ui_text.effort_item_unknown` | Effort |
| `window.star:picker.heading` | Model / Effort |
| `window.star:picker.empty` | No choices reported yet |
| `window.star:picker.resolved` | `<alias>` → `<id>` |

The `*_item` keys are the touch menu's rows, `_unknown` when the value is not known.

## 2.6 Sessions

An AI may have several sessions (R141). Command-N makes one and shows it at once, empty and typable, with no line
(R145); `ui_text.session_new_prompt` is sent hidden to the AI once the session exists (never drawn on screen and never
returned to `held` if creation fails). The session menu under the tab lists sessions by
label. Command-W asks "Archive <session name>?" for a dirty session or "Clear <session name>?" for the last
dirty session. The label falls back to `session_unnamed`. Clean sessions need no question.
Command-L and `/load` open the list of the AI's archived sessions (R152, R219, 7.17).
The December 8 and 10 decisions in `docs/merge.md` supersede R157. `/close` closes immediately and acts as
`/clear` on the last session. `/close all` stops and archives all sessions of this AI and leaves one fresh session.
Neither asks. `/merge` makes one session from all of them without asking. `/new` takes an optional name.
Setting or clearing a name writes nothing into the transcript (R143). Refusals of a session
action show as problem lines.

| key | words |
|---|---|
| `ui_text.session_unnamed` | new session |
| `ui_text.session_new_prompt` | Let's begin |
| `close_session.confirm` | /close confirm |
| `ui_text.close_needs_ai` | Select an AI conversation connected to its server to close its session. |
| `window.star:modals.archive_session.title` | Archive {session}? (`{session}`: the session's label, else `session_unnamed`) |
| `window.star:modals.clear_session.title` | Clear {session}? |
| (fixed) primary | The primary conversation is one session. |
| (fixed) none-yet | This tab shows no session to make another of yet. |
| (fixed) at-most | nexus keeps at most `<16>` sessions open; close one first. |
| (fixed) no-close | This tab shows no session the server can close. |
| (fixed) no-archive | This tab shows no session that can be archived. |
| (fixed) left-new | Left the new session before it was made: what you entered is held, unsent. |
| (fixed) closed-new | Closed the new session before it was made: what you entered is held, unsent. |
| (fixed) not-made | The new session was not made: what you entered is held, unsent. |
| `ui_text.load_title` | Load Session |
| `ui_text.load_empty` | No archived sessions |
| (fixed) load-primary | The primary conversation is one session: it has no archived sessions. |

A session's label is `/name` (`info.name`), else its harness name, else its first prompt name (`info.promptName`,
skipping `session_new_prompt`), else its **first** non-slash, non-opening person prompt's first non-empty line, cut to
`kSessionLabelChars` (48, fixed) characters with "…"; with none, `session_unnamed`. The older `close_session.confirm` form still works on Enter.
`<16>` is the session limit (fixed). A second Command-N while one is being made
says nothing. Load (7.17) uses the selection dialog: `ui_text.load_title` heads it, rows show the session label alone
(`archivedMs` is not formatted into row text), `ui_text.load_empty` shows once the whole list is known empty, and load
failures log to `stderr` only (nothing is drawn in the list). `load-primary` is the problem line for Command-L or
`/load` on the primary conversation's tab.

**Names (R144).** Bare `/name` changes nothing and answers in one bubble with the session's current name, `**Name**`
over `<name or session_unnamed>` (`ui_text.session_unnamed`, "new session", when the session has no name); `/name <text>`
sets the name silently; `/name clear` clears it silently.

## 2.7 Prompt and sending

Problem lines for a draft the window would not send, and the line after a lost link. Each keeps what the person sent
that was not sent (R095).

| key | words |
|---|---|
| `ui_text.prompt_failure` | Prompt application: {reason} |
| `ui_text.prompt_limit` | draft exceeds the prompt limit |
| `ui_text.combined_message_limit` | The combined message exceeds 32 KB. Shorten the current line before adding it. |
| `ui_text.cut_prompt` | {omitted} of {given} bytes were left out: the prompt holds 32 KB. |
| `ui_text.stop_needs_ai` | Select an AI conversation to stop its current turn. |
| (fixed) link-cut | The link to the server ended before the server acknowledged `<n>` action / actions from this window; it / they may not have arrived and was / were not sent again. |
| (fixed) one-back | ` The message is back in its tab: check the conversation, then press Enter to send it.` |
| (fixed) all-back | ` The messages are back in their tabs: check each conversation, then press Enter to send them.` |
| (fixed) some-back | ` The messages among them are back in their tabs: check each conversation, then press Enter to send them.` |
| (fixed) switch-failed | The switch did not happen: the message is back in its queue. |
| (fixed) no-session | No session with `<AI>` yet: the prompt is kept. |
| (fixed) too-long | This prompt is `<n>` KiB; the limit is `<limit>` KiB. |
| (fixed) goal-stop | Reconnect to the server to stop this goal. It may still be running. |

`prompt_failure`: the policy refused the key; `{reason}` is the policy's, else `prompt_limit`.
`combined_message_limit`: adding to the held bubble would pass 32 KB. `stop_needs_ai`: `/stop` off an AI tab.
`cut_prompt`: a paste or recall cut to fit; numbers grouped with "," every three digits. "32 KB" is text beside the
prompt limit (32768 bytes, fixed); changing one does not change the other. link-cut is followed by one of the three
"back" tails when held prompts came back.

Build this: the cut-prompt line everywhere reads the live `ui_text.cut_prompt`.

**Refused settings (R220).** A settings or policy change the window or server refuses draws nothing in the window: no
problem line, no notice, no transcript entry. Its reason goes to the log and to the tool answer of the AI that asked
for the change; with no requester, to the log only (`ui_text.policy_refused` was deleted from `config.json` in v1.0.35).

## 2.8 Attachments

A paste of a file, an image, or 4 KiB or more of text becomes a chip above the prompt (part 05). These words count the
chips past the shown ones, say why one failed, refuse a paste, and name what is sent.

| key | words |
|---|---|
| `ui_text.attachment_more` | +{count} |
| `ui_text.attachment_failed` | Attachment failed: {reason} |
| `ui_text.clipboard_file_failed` | Could not read {file} from the clipboard. |
| `ui_text.clipboard_failed` | Could not read the clipboard. |
| `ui_text.clipboard_empty` | No files could be read from the clipboard. |
| `ui_text.clipboard_size` | Paste individual files up to 32 MiB each. |
| `ui_text.clipboard_image_failed` | The clipboard image could not be read within the 32 MiB limit. |
| (fixed) read-gone | `<clipboard_file_failed>` Check that it is still there and readable, and paste it again. |
| (fixed) uploading | An attachment is uploading. Send this bubble when it finishes. |
| (fixed) marker | [`<name>` / Pasted (`<bytes>` bytes) #`<id>`] |
| (fixed) upload-failed-why | Attachment upload failed for `<file>`: `<missing>`. |
| (fixed) upload-failed | Attachment upload failed for `<file>`. `<server's error>` / Check the server connection and nexus-receive installation. |
| (fixed) paths-too-long | Attachment paths exceed the prompt limit. |
| (fixed) ios-no-attach | Attaching `<name>` is not available on iOS yet; nothing was sent. |
| (fixed) bad-filename | Cannot attach a file with this filename. |
| (fixed) staged-limit | Attachments support 128 MiB staged at once: send or remove some first. |
| (fixed) paste-limit | The paste exceeds the 32 MiB attachment limit. |
| (fixed) paste-name | pasted.txt |
| (fixed) paste-image-name | pasted-image.png |

The marker is the line each attached file adds ahead of the prompt text when sent; a large text paste is named
"Pasted". The AI receives it and it shows in the person's bubble. ios-no-attach shows on iOS builds only.

Build this: a file over 32 MiB, from the clipboard or a drop, is refused with `ui_text.clipboard_size`.

## 2.9 Transcript notices and answers

The window's lines inside an AI's transcript (bubble looks: part 04). The account-switch bubble's words are the
server's ("Switched to <email>", R038); the window recognises it by "Switched to ".

| key | words |
|---|---|
| `ui_text.show_details` | Details |
| `ui_text.hide_details` | Hide details |
| `ui_text.bus_label` | message from {sender} |
| `ui_text.credits_out` | Out of credits |
| `ui_text.credits_resets_at` | Resets at {weekday} {day} {month}, {hour12}:{minute} {ampm} |
| `transcript_style.compaction.running` | Compacting… |
| `transcript_style.compaction.done` | Compacted |
| (fixed) not-shown | `<n>` earlier entry not shown / earlier entries not shown |
| `transcript_style.compaction.merging` | Merging |
| `transcript_style.compaction.closed_all` | Closed all |

`show_details` and `hide_details` are a button under a driver's error notice that shows or hides its technical text. A
click toggles it; it has no key (10.10). `bus_label` heads another AI's bus message. The out-of-credits bubble
is `credits_out` in bold, the account under it, then `credits_resets_at` in local time with `clock.*` names (R102,
R103). Antigravity's own account sentences, "Individual quota reached. Please upgrade your subscription to increase
your limits." and "Your AI credits balance is too low to continue." (each alone, optionally with "Resets in ..."), are
not reply text: the session shows this shared red account bubble, as for any usage limit, and reply words before the
sentence stay as written (R264, v1.0.46, PR #1130). not-shown tops a transcript the server did not send whole.

The December 7 decision in `75fd56592` supersedes R265. The reply streams without a delivery notice,
even when the harness has yet to confirm the latest message. The window hides all three old delivery notices
on reopen (`transcript_style.hidden_notice_fragments`). This does not hide a failed send or the person's held text.

The merged session shows `merging` while the merge runs. The fresh session after `/close all` keeps a
`closed_all` bubble. Neither label is a prompt.

**Tool lines.** The one-line summary of a tool call, by tool name (keys `transcript_style.tool_previews.<tool>`, written
`…<tool>` below); a tool not listed shows its own summary.

| key | words |
|---|---|
| `…Read` | Read {filename} (also read_file) |
| `…Write` | Write {filename} (also write_file) |
| `…Edit` | Edit {filename} (also MultiEdit, NotebookEdit, edit_file) |
| `…delete_file` | Delete {filename} |
| `…create_directory` | Create {filename} |
| `…ToolSearch` | Find tool {selection} |
| `…TaskStop` | Stop task |
| `…TaskGet` | Get task |
| `…TaskList` | List tasks |
| `…TaskOutput` | Read task output |
| `…TaskUpdate` | Update task |
| `…TaskCreate` | Create task |
| `…Monitor` | Monitor {tail_file} |

**Driver messages.** When an AI's harness reports a known error, the server policy words it with these and the window
shows a notice with the Details button. They use `{AI}`, where `ui_text` uses `{ai}`.

| key | words |
|---|---|
| `driver_messages.conversation_not_resumed` | {AI}'s {harness} couldn't find the earlier conversation, so it carries on in a fresh one. |
| `driver_messages.model_unavailable` | {AI}'s {harness} doesn't offer that model, so it keeps the one it had. /model lists the choices. |
| `driver_messages.effort_unavailable` | {AI}'s {harness} doesn't offer that effort level, so it keeps the one it had. /effort lists the choices. |
| `driver_messages.setting_refused` | {harness} didn't recognise that setting, so {AI} keeps the one it had. |
| `driver_messages.image_not_seen` | {AI} couldn't see a pasted image as a picture and got its file path instead. Details says why. |
| `driver_messages.toolbox_failed` | {AI}'s tools are unavailable. {cause} |

Paid extra usage is silent even if an older driver reports it (December 12 decision in `src/server/driver_messages.cpp`).

**Reply images.** An image path in an AI's reply is drawn as the picture. Until it loads, or when it cannot be shown, a
bracketed line stands in. `{image}` is the path, or `image_named` with alt text; `{count}` is 8 (fixed); `{reason}` is
a fixed reason below or `image_undecodable`.

| key | words |
|---|---|
| `ui_text.image_clip_text` | [Image: {image}] |
| `ui_text.image_copy` | Copy Image |
| `ui_text.image_copy_failed` | Could not copy the image {image}: the system refused the clipboard. |
| `ui_text.image_more` | [More images not shown: one reply shows at most {count}.] |
| `ui_text.image_named` | {alt} ({path}) |
| `ui_text.image_no_session` | [Image not shown: {image}: this tab has no session yet.] |
| `ui_text.image_waiting` | [Image {image}: asking the server for it.] |
| `ui_text.image_not_shown` | [Image not shown: {image}: {reason}.] |
| `ui_text.image_undecodable` | it did not decode ({status}) |
| (fixed) not-image | what came is no image: `<why>` |
| (fixed) refused | the server refused it and gave no reason |
| (fixed) unreached | the server could not be reached for it (`<3>` tries)(: `<why>`) |
| (fixed) no-server | this window has no server to ask for images |
| (fixed) link-url | ` (<url>)` after a link's text in the plain form |

An image path in a message not from an AI stays words, as `image_named`. Not determined: whether the transcript draws
link-url or only the plain (voice) form uses it.

**Usage card.** The December 8 usage lock supersedes the grid and the extra figures in R244.
The window omits the `**Usage**` marker. Claude shows the weekly figure first and a model line only when
reported, for example `Fable 25% used`. Other harnesses show one figure, the highest known percentage among
active windows. Percentages are capped at 100. Without the required figure (weekly for Claude) the window
shows nothing. Lookup failures go to the server log. No title, retry, cost, context, token or API-rate line appears.

| key | words |
|---|---|
| `conversation.star:_usage_lines` other harnesses | Usage `<percent>`% used |
| `conversation.star:_usage_lines` Claude | Weekly `<percent>`% used |
| `conversation.star:_usage_lines` Claude model | `<model>` `<percent>`% used |

**`/agents` (R093, R223, R245, R246).** `/agents` answers in one bubble holding one table and no heading line (layout: 4),
giving the full per-model/effort breakdown while the knight rider bar stays capped at two thirds of its row (`2/3`,
`66.666667%`, matching AI reply text) with a little grey `+N` `CaptionBubble` overflow pill to the right when clipped
(R245, R246). The table's words are Starlark literals in the server policy:

| key | words |
|---|---|
| `conversation.star:_AGENTS_WORDS.model` | Model (the first column's heading) |
| `conversation.star:_AGENTS_WORDS.agents` | Agents (the count column's heading) |
| `conversation.star:_AGENTS_WORDS.total` | Total (the last row's label, bold) |
| `conversation.star:_AGENTS_WORDS.unknown` | — (a model or effort the harness does not report) |
| `conversation.star:_AGENTS_WORDS.none` | No agents at work (the whole answer when none is at work) |

A row's model is its short name: a Claude model id is its family words capitalised then its version numbers joined by
"." ("claude-opus-5-5" is "Opus 5.5"; a date part and a "[1m]" suffix are left out); another harness's model name is
shown as it is. The effort columns are headed by the effort names as the harness gives them ("low", "medium", "high"
and so on), in the order none, minimal, low, medium, high, xhigh, max, then any other name alphabetically, then "—"
last; with no effort known for any agent there are no effort columns.

## 2.10 Server lines

The server writes nothing of its own into a conversation; it logs (R095). Server events, confirmations of the person's
own act and every sign-in line are one server log line, never a transcript entry, notice or bubble: a session closed or
archived, a compaction done, a goal not set or refused or sent to an old build, an old text reminder retired,
"Stopped.", background work ended with a driver, an AI taken out of ais.json, friend notes, a sign-in refused, a login
renewal deferred. Kept, because silence would hurt: what the person sent that was not sent (2.7), a switch the person
asked for that did not happen (2.7), a login that will end or cannot be renewed, and the account-switch, compaction and
out-of-credits bubbles (2.9). No line says only that something was a command or was not sent (R096).

Build this: any server lines v1.0.35 still writes into the transcript (such as friend notes) go to the server log only (R095).

## 2.11 Find bar

Command-F opens a find bar over the transcript (part 07): the count beside the field, its form while older history is
still loading, and two step buttons.

| key | words |
|---|---|
| `ui_text.find_count` | {current} of {total} |
| `ui_text.find_count_loading` | {current} of {total}, history still loading |
| `ui_text.find_none` | No matches |
| `ui_text.find_previous` | ↑ |
| `ui_text.find_next` | ↓ |

## 2.12 Secrets and vault

`/secrets` opens the vault card for the AI's account: a list of stored names, a page to read one, a page to set one.
The card shows no line while a request runs and closes immediately on a save with no follow-up confirmation dialog,
returning focus to the chat prompt, or stays open with the error on save failure so the user can retry (R123, R240).
When an AI calls `nexus_secrets(action="set", name=...)`, or asks for a secret / sign-in code, the masked ask card
opens in the calling AI's tab bound to `vault/<ai>/<account>` with horizontally centered masked text; pasting
populates the field without auto-closing and Enter saves, returning only `stored` or `cancelled`/`refused` (R240, R241).
On save, a value whose name is `API_KEY` or ends in `_API_KEY` loses leading and trailing ASCII whitespace (clipboard
padding); every other name keeps its bytes exactly, so a passphrase may begin or end with a space (R266, v1.0.48, PR
#1132).

| key | words |
|---|---|
| `ui_text.vault_title` | Secrets |
| `ui_text.secret_reveal` | Hold to reveal |
| `ui_text.secrets_usage` | Use /secrets, /secrets NAME or /secrets set NAME. |
| `ui_text.secrets_needs_account` | Select a connected AI account to open its vault. |
| `ui_text.vault_enter_value` | Enter the value, then press Return to save. |
| `ui_text.vault_save_failed` | Could not save. Press Return to retry. |
| `ui_text.vault_unavailable` | The vault is unavailable. Close and try again. |
| `ui_text.vault_failed` | The vault request failed. |
| `ui_text.vault_empty` | No stored secrets. Use /secrets set NAME to add one. |
| (fixed) vault-title | `<account>`: `<what>` |
| (fixed) hidden-value | •••••••• |
| (fixed) ask-line | `<why>`, else `<what>`, else `<account>`: `<what>`; prefixed `<asker>`: when an AI asks |

The heading's `<what>` is `vault_title` on the list page, else the secret's name. The value shows as hidden-value until
revealed. `secrets_usage` and `secrets_needs_account` are problem lines for `/secrets` with wrong words or off an AI
with an account.

The reveal has no key (10.10).

## 2.13 Server and connection

While the window connects, each tab shows `connecting_label` as a whole-window line. When the link is lost, AI and
dashboard tabs show the Disconnected card (R118; timing in part 07). A server that refused this window shows
window-too-old or server-too-old in the card's place. A connected link draws no status line; the status panel names a
link that is connecting, failed or silent. no-ais and no-ai-list are the whole-window line when the server gives no AI
tab. Not determined: the link-layer problem text (ssh, mosh, host keys) that fills `<problem>`.

| key | words |
|---|---|
| `ui_text.connecting_label` | Connecting to nexus |
| `ui_text.disconnected_label` | Disconnected |
| (fixed) connecting-to | Connecting to `<host>` |
| (fixed) failed | `<host>`: `<problem>` |
| (fixed) no-contact | No contact with `<host>` for `<n>` s |
| (fixed) window-too-old | This window is too old for nexus-server (it reads state format `<n>`, and the server sends `<m>` or later): update nexus. |
| (fixed) server-too-old | nexus-server is too old for this window (it sends state format `<n>`, and the window reads `<m>` or later): update nexus-server, then run `nexus-server stop` so the next window starts the new one. |
| (fixed) no-ais | `<host>` has no AIs configured: add one to ~/.nexus/server/nexus-config/ais.json there (docs/accounts.md), then run `nexus-server config reload`. |
| (fixed) no-ai-list | `<host>` sends no list of AIs (a nexus-server before it), and holds no session to show an AI by: update nexus-server there. |

**Server dialog (iPhone, iPad, Android).** The phone and tablet apps start with no server. The Server dialog asks for
one as user@host; its problem line names what is wrong. `change_server` is the button under the status line once one is
kept.

| key | words |
|---|---|
| `ui_text.server_title` | Server |
| `ui_text.server_description` | Your login and the server's name, as user@host. |
| `ui_text.server_placeholder` | you@your-mac.your-tailnet.ts.net |
| `ui_text.change_server` | Change server |
| (fixed) kept | Kept. nexus connects to `<address>` the next time it opens. |
| (fixed) shape | type the server as user@host / host or user@host |
| (fixed) server-too-long | the server is longer than `<max>` bytes |
| (fixed) one-word | the server is one word, `<shape>`, with no spaces or control characters |
| (fixed) no-user | there is no user before the @ |
| (fixed) user-chars | the user takes letters, digits, ., _ and - only |
| (fixed) need-user | name the user too, as user@host: this device has no ssh config to supply one |
| (fixed) no-host | there is no host after the @ |
| (fixed) ipv6 | a bracketed host is an IPv6 address, as [::1] |
| (fixed) host-start | the host cannot start with - or . |
| (fixed) host-chars | the host takes letters, digits, ., - and : only |

## 2.14 Service tabs

Extension tabs (`tab_types` plugins). Vanilla declares none, so these do not show in vanilla.

| key | words |
|---|---|
| `ui_text.service_required` | Connect to a server and configure a service for this tab type. |
| `ui_text.renderer_unavailable` | The native renderer for this tab is unavailable. Check its registration. |
| `window.star:unregistered` | This tab type is no longer registered. |
| (fixed) service-disconnected | The server is disconnected. The buffer is kept. |
| (fixed) service-size | The service takes nonempty text of up to 32 KiB. The buffer is kept. |
| (fixed) service-missing | No conversation with `<service>` is available on the server. The buffer is kept. |

## 2.15 Dashboard

The dashboard tab shows the server's sprint page. Until it loads, or when it cannot, one whole-window line stands in:
`dashboard_unavailable` by default, waiting-lookup while the server has not said where the page is, `dashboard_failed`
once a load failed. Load errors go to the log only (R100). The window renames two of the page's words and sets its
wordmark; the page's version is the build version.

| key | words |
|---|---|
| `tab_labels.sprint` | Dashboard |
| `ui_text.dashboard_unavailable` | this build has no dashboard |
| `ui_text.dashboard_failed` | Dashboard unavailable |
| (fixed) waiting-lookup | waiting for nexus-server to say where this dashboard is |
| (fixed) friends-heading | AIs (for the page's "Friends") |
| (fixed) friend-column | AI (for the page's "friend") |
| (fixed) wordmark | nexus |

## 2.16 Terminals

A terminal tab runs a shell on the server (on Windows, locally in WSL2). Its label is the program's title, else
title. A problem shows centred in place of the terminal. On iPhone a key row under it holds keys a phone keyboard
lacks. The WSL lines are Windows only and end with no full stop.

| key | words |
|---|---|
| (fixed) title | Terminal |
| (fixed) at-limit | The server runs as many terminals as it can (`<16>`). Close this tab and one of the others, then open a terminal again. |
| (fixed) not-started | The server did not start this terminal; its log says why. Close this tab and open another. |
| (fixed) old-server | This server runs no terminals: it is older than they are. Update nexus-server, then open one again. |
| (fixed) restarted | This terminal ended when nexus-server restarted. |
| (fixed) measure | Could not measure the terminal to start its shell. Close the tab and open it again. |
| (fixed) key-caps | esc, tab, ctrl |
| (fixed) close | close |
| (fixed) again | then open a new terminal tab |
| (fixed) wsl-missing | WSL2 is not installed: Windows gave no system directory to find wsl.exe in / `<program>` was not found. Install it with `wsl --install` in PowerShell and restart Windows, `<again>` |
| (fixed) wsl-timeout | WSL2 did not answer: `` `<command>` `` did not finish within `<60>` seconds. Run `wsl --status` in PowerShell to see why, `<again>` |
| (fixed) wsl-no-distro | WSL2 has no Linux distribution it can start: `` `<command>` `` was ended by signal / exited with status `<code>` ( and printed nothing / : `<said>`). Install one with `wsl --install -d Ubuntu` in PowerShell (or run `wsl --status` to see what is wrong), `<again>` |

## 2.17 Phone and voice

On an iPhone a list of tabs replaces the strip. Its bottom holds an "Open <AI>" button and a microphone button for
talking to an AI by voice; a voice line above them says what was heard or what went wrong. `<AI>` is the AI's name with
its first letter upper-cased. New terminal shows only while the window can open terminals; with no tabs, phone-no-ais. code is
what speech says for a fenced code block read aloud. The purpose lines are iOS permission prompts. no-file shows only
for the `--voice-file` test launch.

| key | words |
|---|---|
| `window.star:menu_rows.new_terminal` | New terminal |
| `window.star:menu_rows.hide_mode` | Hide mode |
| (fixed) phone-no-ais | No AIs yet: the server sends them once it is reached. |
| (fixed) open-ai | Open `<AI>` |
| (fixed) mic | Allow… (asking), Done (listening), Talk over (speaking), Talk (idle) |
| (fixed) not-allowed | The microphone or speech recognition is not allowed for nexus. Allow both in Settings > Privacy & Security, then tap the microphone again. |
| (fixed) to-ai | To `<AI>` |
| (fixed) ambiguous | `<A, B or C>`? Nothing was sent: say the name again, or edit the draft and send it. |
| (fixed) heard-nothing | Heard nothing; nothing was sent. |
| (fixed) no-ai-yet | No AI to send it to yet: the server sends them once it is reached. It is in the draft. |
| (fixed) stopped | Speech recognition stopped without saying why. |
| (fixed) in-draft | ` What was heard is in the draft.` |
| (fixed) no-speech | This build of nexus has no speech recognition, so it cannot listen. Type the prompt instead. |
| (fixed) code | (code) |
| (fixed) language | Speech recognition does not support the language `<lang>`. Set the device's language to one it supports (Settings > General > Language & Region). |
| (fixed) on-device | On-device speech recognition is not available for `<lang>` on this device, and nexus never sends what you say to a server. Turn on Siri once (Settings > Siri) so the device downloads its speech model, or pick a language with on-device support. |
| (fixed) not-now | Speech recognition is not available right now. Try again in a moment. |
| (fixed) stopped-error | Speech recognition stopped: `<description>` (`<domain>` `<code>`). Tap the microphone to try again. |
| (fixed) restricted | Speech recognition is restricted on this device (Screen Time or a profile). Lift the restriction in Settings > Screen Time, then tap the microphone again. |
| (fixed) speech-denied | Speech recognition is not allowed for nexus. Allow it in Settings > Privacy & Security > Speech Recognition, then tap the microphone again. |
| (fixed) mic-denied | The microphone is not allowed for nexus. Allow it in Settings > Privacy & Security > Microphone, then tap the microphone again. |
| (fixed) mic-start | The microphone could not start: `<description>`. Close any app recording audio, then tap the microphone again. |
| (fixed) mic-start-2 | The microphone could not start: `<description>`. Tap the microphone to try again. |
| (fixed) no-mic | No microphone is available. Connect one (or allow it in Settings), then tap the microphone again. |
| (fixed) no-file | No readable audio file at `<path>`. |
| (fixed) mic-purpose | nexus listens while you hold a conversation by voice, and sends what you say to the AI you name. |
| (fixed) speech-purpose | nexus turns what you say into a prompt on this device: your speech never leaves it. |
| (fixed) network-purpose | nexus reaches your nexus-server over ssh and mosh when the server is on your local network. |
| (fixed) faceid-purpose | nexus shows nothing until you unlock it with Face ID or your passcode. |

## 2.18 Notifications

When an AI asks a question, finishes a long turn or needs the person, the system shows a notification (when, and its
sound: parts 10 and 09); its action opens the session. `{ai}` is the AI's name with its first letter upper-cased. When
the server gave text for the mark, that text replaces the body. Linux: app name app-name, one action. Windows: a balloon
on a tray icon with tray-tip; an empty title falls back to balloon-title. macOS and iOS: native notifications, an empty title falls back to title-fallback (iOS uses `UNUserNotificationCenter`).
Android posts no system notifications.

| key | words |
|---|---|
| `ui_text.notification_question_title` | {ai} has a question |
| `ui_text.notification_finished_title` | {ai} finished |
| `ui_text.notification_failed_title` | {ai} needs you |
| `ui_text.notification_question_body` | {ai} asked you something. |
| `ui_text.notification_finished_body` | {ai} finished a long turn. |
| `ui_text.notification_failed_body` | {ai} ran into a problem. |
| (fixed) app-name | nexus |
| (fixed) action | Show |
| (fixed) tray-tip | nexus: an AI needs you |
| (fixed) balloon-title | nexus |
| (fixed) title-fallback | nexus |

## 2.19 Launch errors and window names

hotkey-failed is the one launch failure told to the person: on Windows a message box titled box-title with log-footer;
on Linux a desktop notification titled notice-title; on macOS and iOS standard error only. restart-failed is the problem
line when `/restart` fails. portal-description is the Linux shortcut dialog's name for the overlay hotkey.

| key | words |
|---|---|
| (fixed) hotkey-failed | nexus: the overlay hotkey (key code `<n>`) did not register (status `<s>`: `<why>`), so only launching nexus shows the overlay; another app may hold the key: edit overlay_hotkey in the client profile |
| (fixed) hotkey-why | another app or the system holds it / no global hotkeys |
| (fixed) log-footer | (blank line) nexus writes its errors to `<log path>`. |
| (fixed) box-title | nexus |
| (fixed) notice-title | nexus |
| (fixed) restart-failed | Restart failed: `<why>`. This window keeps running. |
| (fixed) window-title | nexus |
| (fixed) portal-description | Show or hide nexus |

## 2.20 Window commands and problem lines

Slash commands the window answers itself never go to the AI. When one is typed wrong, or cannot run here, one short
problem line says what is wrong and the draft stays (R096). `/help <x>` opens help and `/stop <x>` stops, with no line.
`_command_problem[other]`'s `<usage>` is the command's first help row as "<form>: <text>". `logout_hint` shows
for Command-Enter on a draft of exactly "/logout".

| key | words |
|---|---|
| `ui_text.restart_unsupported` | /restart is not supported here yet: quit nexus and start it again. The server and the AIs keep running either way. |
| `ui_text.quit_unsupported` | This window cannot quit itself. |
| `ui_text.help_failed` | /help: {reason} |
| `ui_text.help_missing` | the client policy gives no help sheet |
| (fixed) quiet-needs-ai | Select a connected AI conversation to change its sound. |
| `window.star:_REMOVED_COMMANDS` | /select, /switch and /login: Use /account <email>. (R153) |
| `window.star:_COMMAND_PROBLEMS[/quiet]` | /quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on. |
| `window.star:_COMMAND_PROBLEMS[/loud]` | /loud takes nothing after it: it turns sounds back on. |
| `window.star:_COMMAND_PROBLEMS[/quit]` | /quit takes nothing after it: type /quit alone to quit this window. |
| `window.star:_COMMAND_PROBLEMS[/load]` | /load takes nothing after it: it opens this AI's archived sessions, as Command-L does. |
| `window.star:_COMMAND_PROBLEMS[/terminal]` | /terminal takes nothing after it: it opens a terminal tab, as Command-T does. |
| `window.star:_COMMAND_PROBLEMS[/close]` | /close takes nothing after it but all: /close all closes every session of this AI. |
| `window.star:_COMMAND_PROBLEMS[/merge]` | /merge takes nothing after it: it merges every session of this AI into one. |
| `window.star` Enter or Command-Enter on /merge with arguments | Use /merge on its own: it merges every session of this AI into one. |
| `window.star:_COMMAND_PROBLEMS[/logout]` | /logout takes nothing after it: it logs out of this conversation's account. (v1.0.35 still reads "it signs out of this conversation's account."; Build this: "logs out", 2.4) |
| `window.star:_COMMAND_PROBLEMS[/secrets]` | the words of `ui_text.secrets_usage` |
| `window.star:_command_problem[picker]` | Close the open picker first, then press Enter on `<name>`. (for /account with words while a picker is open) |
| `window.star:_command_problem[other]` | `<name>` takes nothing after it.( `<usage>`) |
| `window.star:restart_words` | /restart takes nothing after it. It restarts this window only, never the server or any AI's session. |
| `window.star:logout_hint` | Press Enter to log out of the selected account. |

`restart_unsupported` and `quit_unsupported` show where the platform has no restart or quit; `help_failed`'s
`{reason}` is the policy's, else `help_missing`; quiet-needs-ai shows for `/quiet` or `/loud` off a connected AI tab.

## 2.21 Help sheet

`/help` opens the help sheet, a card over the whole window listing slash commands and keys in groups (R125, R126;
layout and key names in part 07); no key opens it (R228). Escape closes it. The shipped config has no `help` key: every `help.*` value is the
Starlark default. The title is `version_format` with the running version ("nexus v1.0.35"), else `help.title` (R127).
The intro is `help.intro` when set, else `intro`, whose keys part with `hold_on_enter` true (shipped) is
`intro_hold`: on macOS "return queues, ⌘ return sends.", on Linux and Windows "Enter queues, Alt+Enter sends.".
`more_title` heads a last group for rows no group takes (empty in vanilla). The help lists use, not configuration
(R197).

| key | words |
|---|---|
| `help.title` | nexus help |
| `help.intro` | (empty) |
| `help.close_text` | Close (drawn beside the dismiss key pill `[esc] Close` in the sheet's header; on touch without a keyboard, tapping this pill acts as Escape, 7.14) |
| `help.version_format` | nexus v{version} |
| `help.more_title` | More |
| `help.sections[*].title` | (empty) |
| `help.groups` titles | Essentials, AI, Sound, Prompt, Tabs, Conversation, Model and account |
| `window.star:intro` | Type to talk to this tab's AI: `<keys>` |
| `window.star:intro_hold` | `<submit>` queues, `<send>` sends. |
| `window.star:intro_send` | `<send>` sends. |

**Command rows.** Each row is the form as typed (drawn as a key) and its text. A fork rewords or adds rows with
`command_help` (`{"<form>": "<text>"}`). Essentials includes `/help`; AI includes `/update`. Tabs includes `/new` and `/terminal`.
Conversation lists the Load key row, /load, /clear, /compact, /merge, /goal, /name and /stop.
Model and account lists /account first, then /model, /effort, /logout, /usage, /agents and /info.
The sheet omits bare /goal, /restart, /close, /close all and /quit. There is no /secrets row.

| key | words |
|---|---|
| `command_help["/clear"]` | Clear conversation |
| `command_help["/compact"]` | Compact conversation |
| `command_help["/merge"]` | Merge sessions |
| `command_help["/goal <text>"]` | Set goal |
| `command_help["/goal"]` | Show goal |
| `command_help["/goal clear"]` | Clear goal |
| `command_help["/name <words>"]` | Name session |
| `command_help["/stop"]` | Stop AI |
| `command_help["/load"]` | Load session |
| `command_help["/new <name>"]` | New session |
| `command_help["/terminal"]` | New terminal |
| `command_help["/model <model> <effort>"]` | Switch model |
| `command_help["/effort <level>"]` | Set effort |
| `command_help["/account <email>"]` | Switch account |
| `command_help["/logout"]` | Log out |
| `command_help["/update"]` | Update all harnesses |
| `command_help["/usage"]` | Show usage |
| `command_help["/agents"]` | Show agents |
| `command_help["/info"]` | Show info |
| `command_help["/help"]` | Show help |
| `command_help["/quiet"]` | Mute sounds |
| `command_help["/loud"]` | Unmute sounds |
| `command_help["/restart"]` | Restart window |
| `command_help["/close"]` | Close session |
| `command_help["/close all"]` | Close all sessions |
| `command_help["/quit"]` | Quit window |


**Key rows.** One row per idea, its keys taken from the live bindings; a row with no keys bound is left off (which
rows: parts 07 and 10). The texts are Starlark literals.

| key | words |
|---|---|
| `window.star:keyrow.send_now/force_send/hold` | hold_on_enter true: Send queue; Force full send; Add prompt to queue. false: Send prompt; Add prompt to queue |
| `window.star:keyrow.essentials` | overlay: Show or hide nexus; escape: Close menu or hide nexus; /help: Show help (listed in Essentials; no hotkey opens help, R228) |
| `window.star:keyrow.ai` | model, effort: Choose `<kind>`; prompt_history: Prompt history (empty prompt); account_switch: Switch account (empty prompt); picker: Move, pick or close menu; complete: Complete model or effort; limit_account: At limit: other account; limit_model: At limit: other model; account_shortcut: Account: `<command>`; account_picker_shortcut: Account menu: `<command>` |
| `window.star:keyrow.tabs` | tab_select: Go to tab 1 to `<n>` (else Go to tab by number); tab_step: Previous or next tab; session_new: New session with this AI; session_archive: Archive session; session_step: Session menu: previous or next; terminal_open: Open terminal; tab_close: Close terminal; terminal_reopen: Reopen terminal; tab_move: Move tab left or right; dashboard_reload: Reload dashboard; tab_type: Open / Close / Run `<title>` |
| `window.star:keyrow.conversation` | session_load: Load session (listed first in Conversation) |
| `window.star:keyrow.reading` | scroll_page: Scroll page; scroll_top: Go to oldest; scroll_bottom: Go to newest; hide_mode: Hide or show AI chatter; quote_click: Quote in prompt (key text "double-click"); select_message: Select message; quote_selected: Quote or drop selection; copy_message: Copy message |
| `window.star:keyrow.find` | find_open: Find in conversation; find_next: Next match; find_previous: Previous match; find_bar_step: In find: next or previous; find_bar_close: Close find |
| `window.star:keyrow.editing` | newline: New line; clear_draft: Clear prompt, queue and attachments; select_edge: Select to start or end; word_move: Move by word; word_delete: Delete word; line_move: Move up or down; clipboard: Copy, cut or paste; remove_attachment: Remove attachment |
| `window.star:keyrow.window` | zoom_in: Larger text; zoom_out: Smaller text; hide_app: Hide nexus (keeps running) (macOS and iPad only) |

Go to oldest and Go to newest are on Command-Option-Up/Down (R167); Command-Up/Down open the session menu (R130).

## 2.22 Clock and tab names

The clock names fill the tab strip's clock (format and placement: part 03) and the credits reset line. Tab labels: an
AI's name with its first letter upper-cased (R142); the dashboard's `tab_labels.sprint`; a terminal's program title,
else (fixed) title (2.16).

| key | words |
|---|---|
| `clock.weekdays` | Sun, Mon, Tue, Wed, Thu, Fri, Sat |
| `clock.months` | Jan, Feb, Mar, Apr, May, Jun, Jul, Aug, Sep, Oct, Nov, Dec |
| `clock.am` | AM |
| `clock.pm` | PM |
