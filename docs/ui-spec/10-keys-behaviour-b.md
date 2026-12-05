# 10b Commands, actions, limits, notifications and launch

This part says what each slash command and each window action does, the window's fixed limits, when nexus posts a
system notification, and how the overlay starts, shows, hides and quits. Its first half, `10-keys-behaviour-a.md`, has
the keys of every surface, focus and dismissal.

Line numbers: v1.0.19 (tag 8ed00239, the build installed on the owner's machine on 2026-12-04). `window.star` is
`policy/rules/client/window.star`, `conversation.star` is `policy/rules/server/conversation.star`, `client.star` is
`policy/rules/client.star`, `config.json` is `policy/rules/config.json`; C++ paths are under `src/`. AGENTS.md is quoted
from origin/main; its line numbers are origin/main's. A "Merged, not yet live" note follows an item that origin/main has
changed since v1.0.19.

Vanilla means the shipped defaults. A fork or a person's layer may change any of it.

Owned elsewhere and named here by key only: every sentence a command answers with (`ui_text.*`, window.star's
`_COMMAND_PROBLEMS`, `_REMOVED_COMMANDS` and the notice literals in `prompt_key`, `close_session.ask`): 02. The
LOCKED prompting and sending table and every prompt key: 05. The cards a command opens (the vault, the /logout
dialog, the account dialog, the /select card, the pickers, the help sheet): 07a, 07b. Sounds: 09. The overlay's zoom,
fade and `kKeyCheckSeconds`: 08. The /usage and /info cards: 04.

This part draws no shapes.

## Terms

- **Slash command**: a line typed in the prompt that starts with `/` and names one of nexus's commands. It runs when
  the person presses Enter or Command-Enter.
- **Window command**: a slash command the window itself carries out (window.star's `prompt_key` and the C++
  `promptKey`). **Server command**: one the window sends up as the person's text, which `nexus-server` answers
  (`conversation.star` `_command`) and never hands to the AI.
- **Notice**: one short line the window shows under the transcript, or a bubble the server writes into it (04).
- **Draft**: the text in the prompt.
- **Action**: what a binding runs (`WindowCommand`, `window_app.h:21`).
- **Session**: one conversation with an AI; **live** while it is not closed.

## 1. Slash commands

### 1.1 What the person sees

The person types a command into the prompt, as plain text with no menu or colour, and presses Enter or Command-Enter.
A nexus command never goes to the AI. It runs in every state: out of credits, signed out, or while the AI works. A
window command acts at once; a server command shows the server's answer in the transcript. A line starting with `/`
that is not a nexus command goes to the AI as any prompt does, with no notice. Words after a window command that make
no sense give one short line under the transcript, and the draft stays so it can be fixed. Tab completes model,
effort and account names (10a, 2.2).

Owner (window.star:152-154, 2026-11-30): "you should think about all the slash commands and which ones MUST wowrk even
when out of credits."; of the ones that need the model, "I'd prefer if you just queue these up or discard them. I don't
need chatty responses."

### 1.2 The command table

`_COMMANDS` (`window.star:167-194`) names every nexus command, who answers it, and whether it needs the model. None
needs the model, so every one is in `_NEXUS_COMMANDS` (`window.star:196`): the list the window treats as nexus's own,
so the sign-in card's Enter and the account reminder leave it to the prompt (`window.star:943`).

| Command | Answered by | What it does in v1.0.19 | Keys | source |
|---|---|---|---|---|
| `/help` | window | opens the help sheet (07a); words after it are ignored; the draft clears | Enter, Command-Enter | `window.star:1092-1093`; `view.cpp:5786-5794` |
| `/info` | server | a card of the AI, model, account, repository and directories (04) | Enter sends it up | `conversation.star:104-130` |
| `/usage` | server | the usage card (04) | Enter | `conversation.star:55-86` |
| `/account` | window | opens the account dialog (07a), with or without words after it; the draft clears | Enter, Command-Enter | `window.star:1032-1035`; `view.cpp:7942-7971` |
| `/select` | window | `/select` alone opens the /select card (07a); `/select <email or name>` switches to that account, signing in first if it is signed out | Enter, Command-Enter | `window.star:1028-1031`; `view.cpp:7945-7967` |
| `/logout` | window | exactly `/logout` with Enter opens the /logout dialog (07a); with another key, a notice | Enter | `window.star:1113-1116`; `view.cpp:5803-5813` |
| `/model` | server | `/model` alone with Enter opens the model picker (10a, 2.2); with Command-Enter the server lists the models; `/model <model>` or `/model <model> <effort>` sets them | Enter, Command-Enter | `window.star:966-967`; `conversation.star:131-164` |
| `/effort` | server | as `/model`, for the effort level | Enter, Command-Enter | the same |
| `/goal` | server | `/goal <text>` sets the goal and its text goes to the AI as a prompt, with the send cue; `/goal` alone shows it; `/goal clear` clears it | Enter | `conversation.star:87-93`; `view.cpp:5918-5926` |
| `/compact` | server | marks the next turn to start from nexus's own handoff; asks the model nothing | Enter | `conversation.star:94-97` |
| `/clear` | server | clears the session's context; signed out, Enter clears the window's own copy of the transcript instead | Enter | `conversation.star:94-97`; `window.star:1111-1112` |
| `/quiet` | window | mutes nexus's sounds (`/quiet`, `/quiet on`) | Enter, Command-Enter | `window.star:1098-1099` |
| `/loud` | window | turns sounds back on (also `/quiet off`) | Enter, Command-Enter | `window.star:1098-1099` |
| `/secrets` | window | `/secrets` opens the vault's list, `/secrets NAME` one secret, `/secrets set NAME` the page to set it (07a) | Enter, Command-Enter | `view.cpp:5743-5758` |
| `/stop` | window | sends a stop, as Command-Escape (2.3); words after it are ignored | Enter, Command-Enter | `window.star:1100-1101` |
| `/close` | window | asks first: the draft becomes `close_session.confirm` and the notice `close_session.ask` shows; Enter on that draft asks the server to close the session | Enter, Command-Enter; then Enter | `window.star:1105-1110` |
| `/restart` | window | restarts this window only (1.5) | Enter, Command-Enter | `window.star:1094-1097`; `view.cpp:5821-5832` |
| `/quit` | window | quits this window (4.5) | Enter, Command-Enter | `window.star:1102-1103` |

| key | value | source | configurable |
|---|---|---|---|
| `window.star:_COMMANDS` | `{"/help": ("window", False), "/info": ("server", False), "/usage": ("server", False), "/account": ("window", False), "/select": ("window", False), "/logout": ("window", False), "/model": ("server", False), "/effort": ("server", False), "/goal": ("server", False), "/compact": ("server", False), "/clear": ("server", False), "/quiet": ("window", False), "/loud": ("window", False), "/secrets": ("window", False), "/stop": ("window", False), "/close": ("window", False), "/restart": ("window", False), "/quit": ("window", False)}` | `window.star:167-194` | not yet configurable (window.star:167); `prompt_commands` replaces the list the window treats as nexus's |
| `prompt_commands` | not in config.json; defaults to `_NEXUS_COMMANDS` (every name above) | `window.star:943`, `:948` | configurable: `prompt_commands` |
| `window.star:_UNLISTED_COMMANDS` | `["/account", "/secrets"]`: they work typed, the help sheet leaves them out | `window.star:94` | not yet configurable (window.star:94) |
| `close_session.confirm` | (value in 02-words-a.md) | `config.json:22` | configurable: `close_session.confirm` |
| `const:policy/rules/server/conversation.star:42:_PURCHASE_COMMANDS` | `["/upgrade", "/extra-usage", "/buy", "/billing", "/subscribe", "/purchase", "/top-up", "/topup"]`: answered with a notice that nexus never buys usage; never sent to the AI | `conversation.star:42` | not yet configurable (conversation.star:42) |

The server side's list of the commands it answers (`conversation.star:50`) is kept in step with the table by hand; in v1.0.19 they
agree. `_CLOSE_SESSION` (`window.star:216-219`) repeats `close_session` from config.json, and they agree.

Removed commands: `/switch` and `/login` answer with one line naming `/select` instead (`_REMOVED_COMMANDS`,
`window.star:99`; words in 02); nothing is sent and the draft stays.

Merged, not yet live:
- #973 (04d96d4d): `/account <email or name>` switches account and `/account` alone opens the card of every linked
  account; `/select` joins the removed commands, answering "Use /account <email>."; `/account` is listed on the help
  sheet first in "Model and account". Disagreement 1.
- #942 (2802a456): `/name` (1.4).
- #996 (21ec30c5): `/logout` asks with the policy's `logout` modal (07a) instead of the account dialog.

### 1.3 The order prompt_key tests a typed line

On Enter or Command-Enter in the prompt, window.star's `prompt_key` (`window.star:1088-1168`) answers with operations
for the window to carry out. It tests in this order and stops at the first match:

1. `/help ...` (Enter or Command-Enter): `help`.
2. Exactly `/restart`: `restart`. `/restart <anything>`: a notice.
3. `/quiet`, `/quiet on`, `/quiet off`, `/loud`: `quiet` or `loud`.
4. `/stop ...`: `stop`.
5. Exactly `/quit`: `quit`.
6. Exactly `close_session.confirm`, Enter only: `close_session`.
7. Exactly `/close`: the draft becomes `close_session.confirm` and `close_session.ask` shows. `/close <anything>`: a
   notice.
8. `/clear`, Enter, signed out: `clear_local`.
9. Exactly `/logout`: with Enter `sign_out`; with any other key, a notice.
10. A removed command: its notice.
11. Any other window command (`/account`, `/select`, `/secrets` and the rest, with words that did not match above): one
    line saying what is wrong (`_command_problem`, `window.star:141-149`). For `/account` and `/select` that line asks
    the person to close the open picker first, since their own keys are bound whenever no picker is.
12. Everything else is the prompting and sending of 05: the LOCKED table for a draft not starting with `/` (with
    `hold_on_enter`), else Enter sends and Command-Enter queues. A server command and any unknown `/` line go this way.

Before the policy is asked, the C++ (`promptKey`, `view.cpp:5737-5935`) takes these itself:
- `/secrets`, `/secrets NAME`, `/secrets set NAME`: the vault. NAME is 1 to 128 letters, digits and underscores, not
  starting with a digit; anything else shows `ui_text.secrets_usage` (`view.cpp:5743-5758`).
- `/logout` never goes as a message, whatever the policy answers; an old policy that sends it shows
  `ui_text.enable_sign_out` (`view.cpp:5814-5819`).
- `/restart` is the window's even when an older policy answers it as a message (`view.cpp:5821-5832`).
- A plan whose text is over the prompt limit (`kPromptBytes`, 05) is refused with `ui_text.prompt_failure`
  (`view.cpp:5771-5775`).

### 1.4 /name

v1.0.19 has no `/name`. It is in neither `_COMMANDS` (`window.star:167-194`) nor the server's list
(`conversation.star:50`). So a draft `/name <text>` or `/name` alone goes to the AI as an ordinary prompt: Enter sends
it at once (a `/` line skips the hold, `window.star:1144`), with no cue and no change to any name. Sessions have no
names of their own in v1.0.19; the session menu shows each session's first prompt (07b).

The owner's newest ruling (Glenn, 2026-12-05, as given in the wave-2 brief): bare `/name` changes nothing and answers
with the session's current name in one bubble, as `/usage` answers; `/name <text>` sets the name silently; `/name
clear` clears it silently.

Merged, not yet live (#942, 2802a456): `/name` is a server command. `/name <words>` sets the session's name and
`/name` alone clears it, both silently (no bubble, no notice); `/name clear` would set the name "clear". The help sheet
lists `/name <words>` ("Name session") under Conversation.

Not built: the bare `/name` answer bubble and `/name clear` are in no merged change and no open pull request at the
time of writing (searched open PRs and origin/main 0aa69434). Disagreement 2.

### 1.5 /restart, /quit, /close and /clear in full

- `/restart` clears the draft and restarts this window; the server and every session go on. A shown overlay shows again
  once the new window is ready (4.1). On a build that cannot restart, `ui_text.restart_unsupported`
  (`view.cpp:5830`).
- `/quit` clears the draft and ends this window's loop, as Command-Q's quit would (`main.cpp:1820-1821`); nothing is sent
  to the server. Without a quit hook, `ui_text.quit_unsupported` (`view.cpp:5864-5869`).
- `/close` then Enter on `/close confirm`: the window asks the server to close the session the tab shows
  (`view.cpp:5853-5862`, `frame_host.cpp:1936-1945`). The server decides: it refuses a session the AI works in, and
  says why. On a tab that is not an AI's, `ui_text.close_needs_ai`.
- `/clear` signed out (Enter): the window's own copy of the transcript and the draft clear, and the sign-in card is
  dismissed (`view.cpp:5795-5802`).

Owner (AGENTS.md:209, of `/close`): "A person closes a session with `/close` and its confirm".

## 2. Window actions

Each binding runs one action (`View::shortcut`, `view.cpp:7823-8048`). The keys are in 10a.

### 2.1 select_tab, move_tab

`select_tab` selects the tab at an index (`view.cpp:7913-7917`, `select` at `:1971-1984`). Selecting the sprint tab from
another tab prepares its page as it was left and shows it once ready; selecting it when it is already selected takes
the page home. A number with no tab does nothing. `move_tab` moves the selected tab one place left or right, if the
tab group there accepts it (`view.cpp:7919-7925`, `model.cpp:315-321`).

### 2.2 zoom

`zoom` changes the text scale of every tab by one step, through `client.star`'s `decide("text_zoom")`, which clamps the
step count between the smallest and largest scale (`view.cpp:7985-7989`, `client.star:4-7`). Step, least and most are
`ui_style.zoom_step`, `ui_style.zoom_min`, `ui_style.zoom_max` (03).

### 2.3 stop

`stop` sends a stop for the session the AI tab shows, whatever the window shows, the link up or down (it waits in order
with the other actions); the server decides what it stops (`view.cpp:8039-8041`, `frame_host.cpp:1891-1902`). It plays
no cue, and the draft and held bubble stay. On a tab that is not an AI's, the key does nothing; the typed `/stop` shows
`ui_text.stop_needs_ai` (`view.cpp:5833-5841`).

Owner (AGENTS.md:200): "Command-Escape always sends a stop to the server, whatever the window shows".

### 2.4 close_tab and the terminal's close

`close_tab` (`view.cpp:8001-8028`) does nothing on the sprint tab, and nothing on a tab whose group is not closable. In
vanilla only terminals are closable (`_BUILTINS`, `window.star:687-691`). On a terminal: the tab before it in its group
is selected, else the one after it in its group, else the model's choice; the tab goes and its shell ends.

Owner (AGENTS.md:120): "Command-W closes the tab showing if it is a terminal, and the previous tab in its group shows,
then the next if at the left edge, then the previously selected open tab once the group is empty."

Merged, not yet live:
- #944, #1003: on an AI tab, `archive_session` (Command-W): from an open session menu the lit session, else the shown
  one. With fewer than two live sessions it does what `close_tab` does (nothing in vanilla). A new session the server
  has not made yet closes at once. A clean session with no draft, held bubble or queue is archived at once
  (`ui_flags.archive_clean_session_without_asking`, shipped `true`). Otherwise the `archive_session` modal asks (07a);
  its yes archives with the close cue.
- #996: a closable tab's close plays `sounds.session_close` once on the press.

### 2.5 new_session

`new_session` (Command-N, AI tab only) asks the server for a new session with the AI in front, copying the shown
session's account, model and effort; the tab shows it as soon as the server's state holds it, and the prompt keeps the
caret (`view.cpp:8043-8047`, `frame_host.cpp:1919-1934`). If the server refuses (its session limit), the reason shows
as the window's line. In v1.0.19 it plays no cue (10a Disagreement 10).

Merged, not yet live (#996): `sounds.session_new` on the press; a second press while the first waits does nothing; the
new session gets `ui_text.session_new_prompt` sent as its opening prompt (in progress: #1011 keeps that prompt off the
screen).

### 2.6 open_terminal

`open_terminal` adds a terminal tab at the end of the terminals and shows it; a shell that cannot start takes its tab
away again, having said why (`view.cpp:7816-7822`).

### 2.7 hide_mode, help, reload_dashboard

`hide_mode` toggles hide mode for every AI tab (`view.cpp:7972-7973`; what it hides: 04). `help` opens the help sheet
from any tab; it never closes it (`view.cpp:7975-7978`). `reload_dashboard` reloads the sprint tab's page, only on that
tab (`view.cpp:7979-7984`).

### 2.8 scroll_transcript, output_selection, copy_message

`scroll_transcript` moves the transcript to its top, its bottom, or a page (`view.cpp:7867-7881`).
`output_selection` moves the AI selection to the previous or next AI message, drops it (the prompt takes the focus), or
quotes it into the prompt at the caret (`view.cpp:7826-7840`, `:7807-7813`). `copy_message` copies the selected AI
message, or else the newest AI reply, as its Markdown source (`view.cpp:7851-7866`); a reply still arriving is copied
as far as it has come.

### 2.9 Double-click quotes

A double-click (a double tap on a touch screen) on a block of an AI tab's transcript quotes the whole paragraph into
the prompt (`frame_host.cpp:2670-2680`, `quoteIntoPrompt` at `view.cpp:9140-9167`): an AI block as its Markdown
source, a code block as its lines, a table as the cell. It goes at the end of the draft, the caret after it, the prompt
takes the focus; nothing is sent, nothing stays selected and the transcript does not move. A quote past the prompt's
room is cut, with the cut line (05). The quote's form in the draft is 05's.

Owner (AGENTS.md, AI tabs, 2026-11-29): "Double click on text in the output window is supposed to add it to the prompt
window as a quote, and then move my input cursor below it".

### 2.10 Copy

Three copies, each with the copy cue once on the press (09): the prompt's selection (`ui_keys.copy`, 05), the
transcript's AI selection (C with the copy modifier, 10a 2.3), and the whole message (`copy_message_keys`). The two
transcript copies give Markdown source (`selectedReplyParts`, `view.cpp:9086`).

## 3. Limits

The window's fixed sizes and counts. None is configurable in v1.0.19.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/frame_host.h:259:kMaxAttachmentBytes` | `32 * 1024 * 1024` (32 MiB per attachment) | `frame_host.h:259` | not yet configurable (C++ at frame_host.h:259) |
| `const:src/frame_host.h:260:kMaxAttachmentsHeld` | `4 * kMaxAttachmentBytes` (128 MiB waiting at once) | `frame_host.h:260` | not yet configurable (C++ at frame_host.h:260) |
| `const:src/frame_host.h:262:kAttachmentReaders` | `4` files read at once | `frame_host.h:262` | not yet configurable (C++ at frame_host.h:262) |
| `const:src/reply_images.h:56:kMaxPerMessage` | `8` images drawn per message; past it, one line (`ui_text.image_more`) | `reply_images.h:56` | not yet configurable (C++ at reply_images.h:56) |
| `const:src/view.h:557:kMaxSentPictures` | `32` pictures the person sent kept for drawing | `view.h:557` | not yet configurable (C++ at view.h:557) |
| `const:src/tab_order.h:187:kMaxSavedTerminals` | `32` terminals reopened at launch | `tab_order.h:187` | not yet configurable (C++ at tab_order.h:187) |
| `const:src/terminals.cpp:211:scrollback` | `kPrTerminalScrollbackDefault` (Prax's own) | `terminals.cpp:211` | not yet configurable (C++ at terminals.cpp:211) |
| `const:src/remote_terminals.cpp:197:scrollback` | `0` (a remote terminal keeps no scrollback here) | `remote_terminals.cpp:197` | not yet configurable (C++ at remote_terminals.cpp:197) |
| `const:src/native_tabs.cpp:13:rows` | `12` rows in a native tab's text area | `native_tabs.cpp:13` | not yet configurable (C++ at native_tabs.cpp:13) |
| `const:src/terminal_launch.h:53:kWsl2ProbeTimeoutSeconds` | `60` | `terminal_launch.h:53` | not yet configurable (C++ at terminal_launch.h:53) |
| `const:src/voice/voice_turn.h:64:kMaxListenSeconds` | `55` (iOS voice: longest listen) | `voice/voice_turn.h:64` | not yet configurable (C++ at voice/voice_turn.h:64) |
| `const:src/voice/voice_turn.h:65:kFinishSeconds` | `4` (iOS voice: silence that ends a listen) | `voice/voice_turn.h:65` | not yet configurable (C++ at voice/voice_turn.h:65) |
| `const:src/board.cpp:48:kReloadHoldSeconds` | `5` | `board.cpp:48` | not yet configurable (C++ at board.cpp:48) |
| `const:src/main.cpp:290:kLockTickSeconds` | `5` | `main.cpp:290` | not yet configurable (C++ at main.cpp:290) |
| `const:src/main.cpp:297:kTabWaitSeconds` | `20` (a `--tab N` past the launch's tabs waits this long for the server's AIs) | `main.cpp:297` | not yet configurable (C++ at main.cpp:297) |
| `const:src/sync/attention.h:45:kAttentionTextBytes` | `200` (the most of a question or error a notification shows) | `sync/attention.h:45` | not yet configurable (C++ at sync/attention.h:45) |

Owned elsewhere: the prompt's byte limit and paste threshold (05), the find bar's match limit (07b), the phone list's
spoken tail (07b), the lock's idle minutes (07a).

Owner (AGENTS.md, "it should load in background, and i should be able to type past it", 2026-11-29): an attachment
loads in the background and the person types on.

## 4. Notifications

### 4.1 When one is posted

The server marks a session as needing the person when, while no window views it, its turn ends with a question to the
person, a long turn finishes, or its AI hits an error (`sync/attention.h:1-12`). A window views a session while the
overlay is shown and has the keyboard and the session's tab is selected (`main.cpp:2112`; `frame_host.cpp:2036-2040`);
viewing clears the mark on every window. When a mark arrives, the window posts a system notification
(`FrameHost::stepAttention`, `frame_host.cpp:2035-2083`):
- at most one per AI per `ui_style.notification_interval_seconds`;
- none when `ui_flags.notifications` is false, or for an AI named in `notification_quiet_ais`;
- the title and body are `ui_text.notification_*_title` and `_body` for the reason (question, finished, failed; words in
  02), with `{ai}` the AI's name, its first letter capitalised when it is a lowercase ASCII letter
  (`frame_host.cpp:2072-2078`). The server's excerpt (the question, or the error's sentence) replaces the body;
- a click on it shows nexus on that session's AI tab (`main.cpp:1121-1127`); a mark cleared anywhere withdraws it.

How it shows (`noticeLook`, `notice_look.h:18-21`): while nexus is the active app and `notification_when_active` is
false, no banner and no sound (it waits in the list); otherwise a banner, with the system sound when
`notification_sound` is on.

| key | value | source | configurable |
|---|---|---|---|
| `ui_flags.notifications` | `true` | `config.json:622` | configurable: `ui_flags.notifications` |
| `ui_flags.notification_sound` | `true` | `config.json:624` | configurable: `ui_flags.notification_sound` |
| `ui_flags.notification_when_active` | `true` | `config.json:625` | configurable: `ui_flags.notification_when_active` |
| `ui_style.notification_interval_seconds` | `60` | `config.json:455` | configurable: `ui_style.notification_interval_seconds` |
| `notification_quiet_ais` | `[]` | `config.json:80` | configurable: `notification_quiet_ais` |
| `attention.long_turn_seconds` | `120` (a turn this long or longer is "finished"; read by the server) | `config.json:47` | configurable: `attention.long_turn_seconds` |

`notification_quiet_ais` is also window.star's fallback (`window.star:927`) and agrees.

Owner (AGENTS.md:142): notifications post on macOS, Windows and Linux; "No AI's tab carries a dot or any other
attention mark" (AGENTS.md:141, 2026-11-29: "I don't like the dot near an AIs name when they have something to say or
need attention.").

### 4.2 Per platform

| Platform | How | source |
|---|---|---|
| macOS | the system's notification centre; asks permission at the first post; one notification per session (identifier `nexus-session-<id>`); while nexus is active: banner, list and sound, or the list only when `notification_when_active` is false; the system's default sound | `platform_mac.mm:485-580` |
| Linux | `org.freedesktop.Notifications` over the session bus; replaces the session's earlier notice; a "Show" default action | `desktop_notify.cpp:401-422` |
| Windows | a balloon on a notification-area icon, shown by Windows 10 and 11 as a toast | `platform_win.cpp:215-390` |
| iOS, Android | none | |

| key | value | source | configurable |
|---|---|---|---|
| `const:src/desktop_notify.cpp:404:app_name` | `"nexus"` | `desktop_notify.cpp:404` | not yet configurable (C++ at desktop_notify.cpp:404) |
| `const:src/desktop_notify.cpp:410:actions` | `{"default", "Show"}` (none for session 0) | `desktop_notify.cpp:410` | not yet configurable (C++ at desktop_notify.cpp:410) |
| `const:src/desktop_notify.cpp:415:urgency` | `0` (low) when there is no banner | `desktop_notify.cpp:415` | not yet configurable (C++ at desktop_notify.cpp:415) |
| `const:src/desktop_notify.cpp:417:expire_timeout` | `-1` (the notification server's own) | `desktop_notify.cpp:417` | not yet configurable (C++ at desktop_notify.cpp:417) |

The Linux sound name and the Windows icon's tip are 09's and 02's.

Merged, not yet live (#968, 39209da3): with several sessions of one AI, a click on a notification about a session its
tab does not show shows that session in the tab; in v1.0.19 such a click finds no tab.

## 5. Launch and the overlay

### 5.1 Nothing shows at launch

Launch makes the overlay window hidden, sized to the screen, registers the hotkey, and shows nothing and takes no
focus (`main.cpp:995-1058`). The link to `nexus-server` connects meanwhile. A registered hotkey plays the startup cue
(`sounds.startup`, 09). A `/restart` that replaces a shown overlay shows the new one once the old has ended
(`main.cpp:1047-1055`).

Owner (AGENTS.md:92): "At launch and relaunch nothing shows: no window, no single frame, and no change of focus. ... The
one exception is a hotkey that fails to register, because then nothing else could show nexus."

### 5.2 The hotkey

The policy's `overlay` event answers `overlay_hotkey` (`window.star:792-793`; the value is 10a's, 2.9).
`overlayBinding` (`window_app.cpp:1127-1146`) reads it as a physical key code (a UI Events `code`, such as `KeyK`,
`Digit1`, `Backquote`) and modifiers, and falls back to `style::kOverlayHotkey` (03) with a logged reason when it cannot.
Once a second the window asks the policy again and registers a changed hotkey; if the new one cannot be registered, the
old one is put back (`main.cpp:1019`, `:1168-1176`).

The hotkey hides an overlay that is visible and has the keyboard, and shows it in every other case
(`OverlayRules::hotkey`, `overlay.cpp:13-15`). In v1.0.19 the show and hide are immediate on every platform (08).

Per platform:
- macOS: Command-backtick, held system-wide; it takes macOS's "move focus to next window" key while nexus runs.
- Windows: Alt-backtick, system-wide.
- Linux (Wayland): no client can hold a global key. Registration reports "not supported"; the window then listens for
  `nexus --toggle`, which the desktop's own shortcut runs, each request a press (`main.cpp:1021-1033`, `:1113-1119`).
  Beside it, on a desktop that is not GNOME or KDE, the GlobalShortcuts portal binds `kTrigger`.
- iOS, Android: no hotkey and no overlay.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/hotkey_portal.cpp:27:kTrigger` | `"ALT+grave"` | `hotkey_portal.cpp:27` | not yet configurable (C++ at hotkey_portal.cpp:27) |
| `const:src/hotkey_portal.cpp:25:kDescription` | `"Show or hide nexus"` | `hotkey_portal.cpp:25` | not yet configurable (C++ at hotkey_portal.cpp:25) |
| `const:src/hotkey_portal.cpp:292:portal-skipped` | `"GNOME"`, `"KDE"` (desktops where the portal is not asked) | `hotkey_portal.cpp:292` | not yet configurable (C++ at hotkey_portal.cpp:292) |
| `const:src/main.cpp:282:kPolicyCheckTag-period` | `1` second | `main.cpp:1019` | not yet configurable (C++ at main.cpp:1019) |

Owner (AGENTS.md:93): "The hotkey is Command-backtick, the key left of 1, chosen by key position."

Merged, not yet live (#996): on macOS the hotkey's show and hide zoom and fade (`ui_style.overlay_show_seconds`,
`overlay_hide_seconds`, `overlay_scale_from`; 08).

### 5.3 When the hotkey fails

If the hotkey does not register (`main.cpp:1034-1057`): one line on standard error names the key code and the reason
("another app or the system holds it" or "no global hotkeys") and points at `overlay_hotkey` (words in 02). On Windows a
message box says the same (`platform_win.cpp:126`), on Linux a notification (`platform_linux.cpp:51`), on macOS nothing
more (`platform_mac.mm:256`). No startup cue plays, and the overlay shows at launch, since nothing else could.

### 5.4 Hiding

A hide (Escape with nothing open, the hotkey, Command-Q, Alt+F4, a blur: 10a 2.9 and 3.5) plays the close cue when the
overlay was shown, closes the vault, cancels any account picker, and gives the keyboard back to the app the person was
in, unless it was a hand-off (`main.cpp:322-345`). Nexus keeps running and its server link stays up.

### 5.5 Quitting

`/quit` ends this window (1.5). There is no quit key: Command-Q and Alt+F4 hide (10a 2.9). A window that is not the
overlay (`--windowed`) leaves its close to the system.

### 5.6 --windowed

`--windowed` gives an ordinary opaque window (`main.cpp:189`, `:1879-1883`): no hotkey, nothing to hide, so Escape,
Command-Q and the hide on blur do nothing there.

Owner (AGENTS.md:88): "`--windowed` gives an ordinary opaque window instead, in which Escape does nothing."

### 5.7 Overlay and other flags

| key | value | source | configurable |
|---|---|---|---|
| `ui_flags.protect_overlay_focus` | `true`: the overlay guards its keyboard focus while it shows and has it (`main.cpp:966`) | `config.json:613` | configurable: `ui_flags.protect_overlay_focus` |
| `ui_flags.foreground_priority` | `true`: on macOS a show or hide runs as user-interactive work, and the window is tracked for priority (`main.cpp:322`, `:695`, `:911`) | `config.json:619` | configurable: `ui_flags.foreground_priority` |
| `ui_flags.dashboard_background_updates` | `true`: the board's page keeps updating while not shown (`view.cpp:8949`) | `config.json:614` | configurable: `ui_flags.dashboard_background_updates` |
| `ui_flags.performance_recording` | `true`: frame timings are recorded (`main.cpp:1259`, `main_ios.cpp:517`, `main_android.cpp:697`) | `config.json:621` | configurable: `ui_flags.performance_recording` |

Owned elsewhere: `ui_flags.overlay_blur`, `overlay_accessory`, `opaque_history_backdrop`, `notch_aware`,
`mobile_full_width_replies` (03); `mobile_top_dialogs` (07a); `mac_mode`, `mobile_tap_ends_editing` (10a).

Merged, not yet live (#996): `ui_flags` gains `session_menu_wrap_sessions` (`false`), `session_menu_follows_tab_step`
(`true`), `session_menu_repeats` (`true`) (07b), `archive_clean_session_without_asking` (`true`) (2.4),
`prompt_history` and `prompt_history_repeat` (`true`, 05). Config-only and Starlark-only changes after v1.0.19 may be
live by the client's hot reload; we cannot tell which. These flags need the C++ of #996 to act.

## Disagreements

1. `/account` vs `/select`: the newest ruling (Glenn, 2026-12-04, window.star on main: "change \"/switch\" to
   \"/account\" which is a much better name") makes `/account <email>` the account command; v1.0.19 keeps `/select`
   (`window.star:174`, `:1028-1031`) and `/account` opens a dialog (`window.star:1032-1035`). Merged (#973).
2. `/name`: the ruling (Glenn, 2026-12-05) has bare `/name` answer with the current name in one bubble, `/name <text>`
   set it silently and `/name clear` clear it silently. v1.0.19 has no `/name` and sends any `/name` line to the AI as a
   prompt (`window.star:167-194`, `:1165-1166`). Main (#942, `conversation.star:94-97` there) clears the name on bare
   `/name` and would name a session "clear". No open pull request builds the ruling.
3. Command-L, Load: the owner's design gives Command-L "Load" (load an archived session back); v1.0.19 binds nothing to
   it (`window.star:655-665`). In progress (#986, open).
4. Command-W on an AI tab: the ruling (AGENTS.md:359-360, 2026-12-04) archives the session shown; v1.0.19 does nothing
   (`view.cpp:8001-8012`, `window.star:689`). Merged (#944, #1003).

## Merged, not yet live

Inline. Pointers: 1.2 (`/account`, `/name`, the `logout` modal); 1.4 (`/name`, #942); 2.4 (archive on Command-W,
#944, #1003; close cue, #996); 2.5 (Command-N cue and opening prompt, #996; #1011 in progress); 4.2 (notification click
per session, #968); 5.2 (zoom and fade, #996); 5.7 (new `ui_flags`, #996); Command-L (#986, in progress; 10a 2.1).

## Not yet configurable

- The command table and who answers each: `window.star:167-194`; the server's list: `conversation.star:50`.
- The purchase commands: `conversation.star:42`.
- The unlisted commands: `window.star:94`. The removed commands: `window.star:99`.
- The order `prompt_key` tests in: `window.star:1088-1168`.
- `/secrets`, `/logout`, `/restart` taken by C++ first: `view.cpp:5743-5832`.
- `/secrets` NAME rules: `view.cpp:5747-5753`.
- Which tab a closed terminal leaves selected: `view.cpp:8015-8020`.
- What `new_session` copies: `frame_host.cpp:1919-1934`.
- Every limit in section 3 (each row's file and line).
- The notification's capitalised name: `frame_host.cpp:2072-2073`; who counts as viewing: `main.cpp:2112`.
- The Linux notification's app name, action, urgency and expiry: `desktop_notify.cpp:404-417`.
- The Linux portal trigger, description and skipped desktops: `hotkey_portal.cpp:25`, `:27`, `:292`.
- The hotkey's re-check period: `main.cpp:1019`.
- The hotkey-failure reporting per platform: `main.cpp:1034-1043`, `platform_win.cpp:126`, `platform_linux.cpp:51`.
- What a hide closes and cancels: `main.cpp:322-345`.
- `--windowed`: `main.cpp:1879-1883`.

## Undetermined

1. How the server's commands behave out of credits or mid-turn beyond "answered, never handed to the AI"
   (`Hub::applyMessage` in `src/sync/hub.cpp`): looked at `conversation.star:44-50` and window.star's comments.
2. Whether macOS shows a notification's banner when the system's Focus mode is on: system behaviour; looked at
   `platform_mac.mm:485-580`.
3. Which key code the Windows build registers when `overlay_hotkey.code` names a key the layout lacks: Prax's
   `prAppHotkeyRegister`; looked at `window_app.cpp:1127-1146`.
