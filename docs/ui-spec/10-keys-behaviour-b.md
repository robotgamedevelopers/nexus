# 10b Commands, actions, limits, notifications and launch

What each slash command and window action does, the window's fixed limits, when nexus posts a system notification, and
how the overlay starts, shows and hides. Keys are 10a; words 02; the cards a command opens 07; sounds 09.

## 10.15 Slash commands

Slash commands are things to do once nexus is configured, not configuration (R214): each acts on or asks about the
current session. `/model`, `/effort` and `/account`, typed or through their pickers, change only the session they are
entered in, the one its tab shows: the AI's other sessions, every other AI and tab, the AI's default account, and every
other session's driver keep theirs; only that session's driver is configured, and only it is told to go on after an
account switch (R224). A session made later from nothing takes the AI's defaults; Command-N copies the account, model
and effort of the session it is made from. `/name`, `/goal`, `/usage`, `/agents`, `/clear`, `/compact`, `/info` act on
or ask about the current session; `/load` opens Load for its AI. None changes nexus's configuration, which is
done by talking with the person's AI (R213; part 01). This is a rule for vanilla nexus (R215): a fork or a person's customization may change it, and may add settings screens or configuring commands; nothing here is a rule a customization keeps.

The person types a command as plain text (5.7) and presses Enter or Command-Enter. A nexus command never goes to the
AI and runs in every state: out of credits, signed out, mid-turn (R154). When any slash command (`/model`, `/usage`,
`/info`, `/agents`, etc.) executes while streaming `growing` AI text is already visible on screen, the visible `growing`
text MUST be sealed/committed first so the command's output/notice always renders **below** text already shown (R243).
A **window command** acts at once in the window; a **server command** goes up as the person's text and the server
answers it in the transcript (R155). A `/` line that
is not in `prompt_commands` (or `/help`) goes to the AI as a prompt, following `hold_on_enter` and every row of 5.7
with no notice (`#1023`). Words after a window command that make no sense give
one short line under the transcript, and the draft stays.

| Command | By | Does |
|---|---|---|
| `/help` | window | the help sheet (7.14); words after it ignored; the draft clears |
| `/info`, `/usage` | server | the info card, the usage card (4.5); for Antigravity, `/usage` reports real Cloud Code / G1 quota (where available) plus live `SessionMeter` context and token counts instead of `"Antigravity does not report usage"` (R244) |
| `/update` | server | updates all harnesses on the server (listed in help's AI group, `#1061`, `#1062`) |
| `/agents` | server | one bubble holding one table, no heading line: the agents at work in the session now (matching the knight rider bar's total active count — shown up to `2/3` row width matching AI text + `+N` grey `CaptionBubble` overflow pill when clipped, R245, R246), a row per model, most agents first then by name; an Agents column, centred; a column per effort level present, low to high, each cell that model's agents at that level, blank for none; a bold Total row whose count sits on a working-blue chip. What a harness does not report shows "—"; nothing is looked up over the network (on Muse `subagent_spawn`, default `general-purpose` and `spark` sub-agents run `muse-spark-1.3` at `medium` effort and `wonder` runs `muse-wonder-1.0` at `high` effort; Antigravity resolves child `Model`/`TypeName` against effective session/catalog `default_efforts` and `<brain>/<cid>/.system_generated/logs/transcript.jsonl` via `O_NOFOLLOW`, preserved across turns by `AntigravityAgents.park()`; child `(label, model, effort)` metadata caps at `kMaxChildLabels = 1024` with excess children shown on `—` while active lamp layout clamps at `kMaxChildAgents = 4096` and default per-session `max_subagents` is `1024` with Muse `-c agents.execution_capacity = min(limit + 1, 64)`, R256, R260, R262, R263). None at work: one line. Words: 02 (R093, R223, R245, R246, R260, R262, R263) |
| `/account` | window | alone: the account card (7.11); `/account <email or name>` switches, signing in first if needed (R153) |
| `/logout` | window | exactly `/logout` with Enter asks the `logout` modal (7.10); with another key, a line |
| `/model`, `/effort` | server | alone with Enter: the picker (10.3); with Command-Enter the server lists them; `/model <model> [<effort>]`, `/effort <effort>` set them, printing nothing (R155) |
| `/name` | server | Build this: alone, one bubble with the session's current name, changing nothing; `/name <text>` sets it silently; `/name clear` clears it silently (R144, R143) |
| `/goal` | server | `/goal <text>` sets the goal and sends its text as a prompt, with the send cue; alone shows it; `/goal clear` clears it |
| `/compact` | server | the next turn starts from nexus's own handoff; asks the model nothing |
| `/clear` | server | clears the session's context; signed out, Enter (Build this: also `Command-Enter`, omitted at `window.star:1286`) clears the window's copy of the transcript and the draft, and dismisses the sign-in card |
| `/quiet`, `/loud` | window | mute, unmute nexus's sounds (`/quiet on`, `/quiet off` too; 9.7) |
| `/secrets` | window | the vault: `/secrets`, `/secrets NAME`, `/secrets set NAME` (7.8) |
| `/stop` | window | a stop, as Command-Escape; words after it ignored |
| `/load` | window | opens Load exactly as Command-L does, by the same path (R219; 7.17); the draft clears when it opens; words after it: one line, the draft stays |
| `/close` | window | asks first: the draft becomes `close_session.confirm` and `close_session.ask` shows; Enter on it asks the server to close the session, which decides (R157) |
| `/close all` | window | stops busy sessions immediately and never waits, closing them by the same path as `/close` (v1 #1293 `74e09c8b`, R268) |
| `/merge` | window | stops busy source sessions immediately and never waits; durably records its `dropped` and `stopped` lists in the store across server restarts (v1 #1293 `74e09c8b`, R268) |
| `/restart` | window | restarts this window only; the server and sessions go on |
| `/quit` | window | quits this window (10.20) |

`/select`, `/switch` and `/login` answer "Use /account <email>." (R153); nothing is sent and the draft stays. The
purchase words (`/upgrade`, `/extra-usage`, `/buy`, `/billing`, `/subscribe`, `/purchase`, `/top-up`, `/topup`) are
answered that nexus never buys usage, and never reach the AI (fixed). `/account` and `/secrets` work typed but the help
sheet leaves them out. A `/secrets` NAME is 1 to 128 letters, digits and underscores, not starting with a digit; else
`ui_text.secrets_usage`. Not determined: whether `/close` becomes an archive, since archiving is the only close for
Command-W (R149).

| key | value |
|---|---|
| (fixed) command table | the commands above and who answers each |
| `prompt_commands` | the commands the window treats as nexus's own (default: all of the table) |
| `close_session.confirm` | words: 02 |

## 10.16 How a typed line is tested

On Enter or Command-Enter the client policy's `prompt_key` tests, in order, and stops at the first match (fixed):
`/help`; exactly `/restart` (with words: a line); `/quiet`, `/loud`; `/stop`; exactly `/load`; exactly `/quit`; exactly
`close_session.confirm` with Enter; exactly `/close` (with words: a line); `/clear` signed out; exactly `/logout`; a
removed command; any other window command with words that did not match (one line saying what is wrong; for
`/account` it asks to close the open picker first); then the prompting and sending of 5.7. Ahead of the policy the
window itself takes `/secrets`, never sends `/logout` as a message, keeps `/restart` its own, and refuses a plan over
the prompt limit with `ui_text.prompt_failure` (5.3).

## 10.17 Window actions

- **select_tab** selects the tab at an index; a number with no tab does nothing. The sprint tab is prepared as it was
  left, then taken home (R169). **move_tab** moves the selected tab one place if the group there accepts it.
- **zoom** changes every tab's text scale by one step, clamped between `ui_style.zoom_min` and `zoom_max` (3.10).
- **stop** sends a stop for the session the AI tab shows, whatever the window shows and whether the link is up (it
  waits in order); the server decides what stops (R158). No cue; the draft and held bubble stay. Off an AI tab the key
  does nothing and a typed `/stop` shows `ui_text.stop_needs_ai`.
- **close_tab** does nothing on the sprint tab or a tab whose group is not closable; in vanilla only terminals close
  (archiving an AI's session is 10.3). The tab before it in its group shows, else the one after, else the tab selected
  before; the shell ends. A close plays `sounds.session_close` once on the press (R180).
- **new_session**, **archive**, **Load**: 10.3.
- **nexus_session_open** is retired (R267, superseding R242; v1.0.52, PR #1136): only the person creates a session, with **new_session** (Command-N).
- **nexus_secrets(action="set", name=...)** (R241): opens the masked AskCard dialog in the calling AI's tab bound to `vault/<ai>/<account>` (R240 UX), returning only `stored` or `cancelled`/`refused`.
- **open_terminal** adds a terminal at the end of the terminals and shows it; a generic POSIX `openIn` failure takes its
  tab away having said why (Windows WSL2 probe/measure failures keep the tab showing `problems_[id]`; `RemoteTerminals`
  sync open failure logs to `stderr` silently and async server refusal keeps the tab showing `t.refused`).
- **hide_mode** toggles hide mode for every AI tab (4.6). No key opens the help sheet; `/help` does (R228). **reload_dashboard**
  reloads the sprint tab's page, on that tab only.
- **scroll_transcript**, **output_selection**, **copy_message**: 10.4.
- **Double-click quote** (double tap on touch): the whole block is quoted into the prompt, an AI block as its
  Markdown, a code block as its lines, a table as the cell, at the draft's end with the caret after it and the prompt
  focused; nothing is sent or stays selected, and the transcript does not move (R064, R065). A quote past the prompt's
  room is cut with the cut line; its form is 5.4's.
- **Copy**: the prompt's selection (5.7), the AI selection and the whole message (10.4), each with the copy cue once.
  The transcript's two give Markdown.

## 10.18 Limits

All fixed. Owned elsewhere: the prompt's byte limit and paste threshold (05), the find bar's count limit (7.21), the
lock's idle minutes (7.6). An attachment loads in the background while the person types on (R069).

| (fixed) | value |
|---|---|
| attachment size; waiting at once; read at once | 32 MiB; 128 MiB; 4 files |
| images drawn per message | 8, then `ui_text.image_more` |
| pictures the person sent kept for drawing | 32 |
| terminals reopened at launch | 32 |
| scrollback: local; remote | the toolkit's (11.14); 0 |
| rows in a native tab's text area | 12 |
| WSL2 probe | 60 s |
| iOS voice: longest listen; finishing grace after stop | 55 s; 4 s (`kFinishSeconds`, after `StopListening`; silence ends via recognizer) |
| Watch voice: min hold; transcribe timeout | 300 ms; 15 s (`nexus::watch::VoiceTurn`, 7.24) |
| board reload hold; lock tick | 5 s; 5 s |
| `--tab N` wait for the server's AIs | 20 s (`1`-based on desktop; `0`-based on iOS in v1.0.35, Build this: `1`-based everywhere) |
| a notification's question or error | 200 bytes |

## 10.19 Notifications

The server marks a session as needing the person when, while no window views it, its turn ends with a question, a long
turn finishes (`attention.long_turn_seconds`), or its AI hits an error. A window views a session while the overlay
shows with the keyboard and the session's tab is selected; viewing clears the mark everywhere. When a mark arrives the
window posts a system notification:

- at most one per AI per `ui_style.notification_interval_seconds`; none with `ui_flags.notifications` off or for an AI
  in `notification_quiet_ais`;
- title and body `ui_text.notification_*_title` and `_body` for question, finished or failed, `{ai}` the AI's name with
  a lowercase ASCII first letter capitalised (fixed); the server's excerpt replaces the body;
- a click shows nexus on that session's AI tab. Build this: on a session the tab does not show, the click shows that
  session in the tab (R141). A mark cleared anywhere withdraws it;
- while nexus is active with `notification_when_active` off: no banner or sound, the list only; otherwise a banner,
  with the system sound when `notification_sound` is on.

No tab carries a dot or attention mark (R012). macOS uses the notification centre (permission at the first post; one
per session); Linux `org.freedesktop.Notifications`, replacing the session's earlier one, app name "nexus", a "Show"
default action, low urgency with no banner, the server's own expiry (fixed); Windows a notification-area balloon,
shown as a toast; iOS uses native `UNUserNotificationCenter` (`NexusNotificationDelegate`: permission on first post,
honors `notification_when_active` and `notification_sound`, tap opens the session, withdraws cleared marks, and checks
`touchAttending` active + unlocked); Android posts no system notifications.

| key | value |
|---|---|
| `ui_flags.notifications`, `notification_sound`, `notification_when_active` | true, true, true |
| `ui_style.notification_interval_seconds` | 60 |
| `notification_quiet_ais` | [] |
| `attention.long_turn_seconds` | 120 |

## 10.20 Launch, the hotkey, hiding and quitting

**Launch** makes the overlay hidden and screen-sized, registers the hotkey, and shows nothing and takes no focus
(R003); the link connects meanwhile. A registered hotkey plays `sounds.startup`. A `/restart` that replaces a shown
overlay shows the new one once the old has ended.

**The hotkey** (`overlay_hotkey`, 10.8) is a physical key code (`Backquote`, `KeyK`, `Digit1`) and modifiers, falling
back to the shipped one with a logged reason. Once a second (fixed) the window asks the policy again and registers a
changed hotkey, putting the old one back if the new fails. It hides an overlay that is visible and has the keyboard,
and shows it in every other case (R004); the show and hide zoom and fade on macOS (8.5, R006; Windows and Linux show and hide instantaneously, `main.cpp:348`). macOS holds Command-` system-wide
(taking the system's next-window key); Windows Alt-`. Linux Wayland has no global key: the window listens for
`nexus --toggle`, run by the desktop's shortcut, each a press; on a desktop that is not GNOME or KDE the GlobalShortcuts
portal also binds `ALT+grave`, described "Show or hide nexus" (fixed). iOS and Android have no hotkey.

**A failed hotkey** at launch prints one line on standard error naming the key code and the reason and pointing at
`overlay_hotkey` (02); Windows also shows a message box, Linux a notification (on the 1 s hot-reload timer,
v1.0.35 logs to `stderr` only, `main.cpp:1254-1263`). No startup cue; the overlay shows at
launch, since nothing else could.

**Hiding** (Escape with nothing open, the hotkey, Command-Q, Alt-F4, 10.14) plays the close cue when the overlay was
shown, closes the vault, cancels an account picker and gives the keyboard back (10.14). nexus keeps running.

**Quitting**: `/quit` only; no key quits. **`--windowed`** is an ordinary opaque window: no hotkey, nothing hides, so
Escape, Command-Q and the hide on blur do nothing (R173); its close is the system's.

| key | value |
|---|---|
| `ui_flags.protect_overlay_focus` | true: the overlay guards its focus while it shows and has it |
| `ui_flags.foreground_priority` | true: on macOS a show or hide runs as user-interactive work |
| `ui_flags.dashboard_background_updates` | true: the board's page updates while not shown |
| `ui_flags.performance_recording` | true: frame timings are recorded |
