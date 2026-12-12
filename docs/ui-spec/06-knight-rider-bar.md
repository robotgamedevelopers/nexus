# 06 The knight rider bar

This part is the state cursor of an AI tab and the knight rider bar it becomes while the AI works: every state, the
sweep, the lamps' glow, the transitions, the nudge, and how a press is answered on screen at once without poking the
AI each time (R081). It also owns the colours of the session lights in the session menu. The prompt's orange caret is
drawn as a one-lamp bar, but its look and keys are part 05's; the nudge's sound is part 09's; the session menu's rows
and keys are part 07's. The selection flash on tabs and selectors (`ui_style.highlight_*`,
`transcript_style.highlight_*`) is not part of the bar.

Words are the glossary's. Two more: **activity** is how lit the bar's colour is, 1 while working, falling to 0 as it
settles to grey; a **poke** is a message to the server that can reach the AI. Lengths are points times k; OKLCH colours
are lightness, chroma and hue in degrees.

## 6.1 What it feels like

Under the last thing an AI said there is one small rounded cell, the size and shape of the prompt's caret. It tells the
person, at a glance, what that AI is doing, and nothing else.

When the AI has stopped and is waiting on nothing, the cell is a still block in the prompt box's grey. The person must
be able to trust it: grey means stopped and waiting on nothing, never anything else (R032, R239).

Whenever the AI is running or waiting on pending operations — an open turn, a starting or recovering driver, busy
harness or active child agents/programs, queued turns/continuations/wakeable bus mail, a scheduled self-wake or retry
wake, an unreleased `nexus_own` declaration, a running/uncollected `nexus_ssh` job, or an active `/goal` loop — the
cell stays pulsing blue (Busy/Working) and never falls back to grey prematurely, including across server restarts or
live engine swaps (R239).

When the AI works, the cell opens into a row of small blue lamps, one for each agent at work: the AI itself during its
turn, plus each child agent it runs. A light sweeps across the row and back, as the scanner on the front of KITT, the
car in the 1980s show Knight Rider. The light slows into each end and turns without stopping (R085). Each lamp is an
incandescent bulb (R084): the lamp under the light burns almost white in its middle, with a blue rim and a soft blue
bloom; the lamps it has just passed cool over about a third of a second, white first, then blue, into a dark blue
housing. On a display with extended brightness the head burns brighter than white. With one agent the single lamp
does not sweep; it breathes, bright and dim, every one and a half seconds.

When an agent starts or ends, its lamp appears or goes whole at the right end of the row. Nothing else moves (R082).

When the AI is broken, the cell is a still red block (R033). When the window has lost its server, the cell is a hollow
grey outline: nexus does not know right now (R034). When the AI's account is out of credits there is no cell at all;
the red "Out of credits" bubble is the status (R103).

The person presses Enter on an empty prompt to nudge. On the press itself the window answers: a chime, and every lamp
flashes bright at once, fades to dark, rests dark a moment, and the sweep starts again from the left. On a stopped AI
the grey cell itself flashes, fades, goes dark and comes back. The flash only pokes the AI when there is something for
the AI to read: prompts the person sent that the AI has not taken. Pressed ten times with nothing waiting, the AI hears
nothing; the person sees and hears ten nudges.

When the person sends a prompt to a stopped AI, the cell starts working on the press, before the server has answered,
so the window never looks dead after a send.

## 6.2 Where the bar stands

The bar stands in the AI's conversation column, on its own row under the last text, its first cell on the AI's left
edge, where the reply text and the caret start (R078). It never shows on a terminal or dashboard tab. Each session has
its own bar: its sweep, position and lamp count belong to that session, whether a tab shows it or not, and switching
sessions shows that session's bar exactly where it is in its own sweep, with nothing restarted (R216, R224; 0.2.17;
clock in 6.4). Every cell is the caret's size and shape (05's keys): about 17.3 by 28 points with 3.36 point corners shipped; none is square.

Vertical place is 5.2's: the working row, the grey cell and the Lost outline stand the caret's room above (28.6 points
shipped) under the last text, or under the panel's top (`margin.top = above - (followsText ? entry_gap × k : panelPadding)`,
`margin.bottom = conversation_panel ? 0 : below`). When the last transcript entry is the person's own bubble (with
`!afterTranscript`, 04), or a sending or held bubble shows while `!afterTranscript`, the row leaves the flow and sits
pinned to the column's foot, its bottom the caret's room below (24.6), and the person's bubbles stand beside it in
front while the strip fits within `100 - ui_style.person_bubble_max_percent` (`50%` on desktop), moving to the line
above once the strip widens past `50%` (up to `ui_style.scanner_share_percent`, shipped `66.666667`, `2/3` matching AI
text) so nothing ever overlaps (R076, R246).
Whenever anything stands after the transcript (`afterTranscript`: a growing AI reply, "Compacting…", a problem line,
sign-in feedback, a cut line, or the out-of-credits bubble), the bar stays in its own flow row below them (`ownLine`)
so nothing draws over or under the bar (`#1055`).

The red cell is a separate block `ui_style.cursor_gap` under the last text, not on the state row, so red sits about 14
points higher than grey; nothing animates between them. It is never pinned: with a person's bubble last it stays in the
column's flow, `cursor_gap` under that bubble, not beside it at the foot.

```
  The AI's last line of reply text ends here.
                                                   <- 28.6 pt (caret's room above)
  [#]                                              grey: stopped, waiting for the person

  [o][O][@][.]                  [ person's bubble ]   pinned row
                                                   <- 24.6 pt (caret's room below) to the prompt line
```

The lamps' glow reaches past the cells and takes no room: it is drawn as box shadows (11.9). The row is clipped left
and right only, never up or down. When the row is pinned, its left edge stands out by the glow's room,
`ceil(max(scanner_glow_radius, cursor_glow_radius) × k × glow room factor)` (14 points shipped), so the first lamp's
glow is never cut.

| key | value |
|---|---|
| `ui_style.cursor_gap` | 14 (0 to 4096) |
| `ui_style.scanner_share_percent` | 66.666667 (`2/3`, matching AI reply width; 5.2, R246) |
| (fixed) glow room factor | 1.5 |

## 6.3 The states

The window draws the state the server reports for the session the tab shows, with three exceptions made on the
window's side: a lost link, a prompt just pressed (and a session just asked for), and out of credits.

| State | When | Drawn |
|---|---|---|
| Busy | a turn is open, starting, recovering, or stopping; a driver starting; prompts, continuations, or deliverable wakeable bus messages waiting to be taken | the working row (pulsing blue) |
| Working | the AI's harness waits on tools or child agents (`childAgents > 0`), or any pending session operation (self-wake / `wakeRetry`, unreleased `nexus_own`, running/uncollected `nexus_ssh` job, or active `/goal` loop, R239) | the working row (pulsing blue), identical to Busy |
| Idle | stopped and waiting on nothing (all five pending-operation classes false, R032, R239) | one solid cell in the prompt's grey |
| Down | broken: driver crashed or keeps failing to start, no login, the last turn ended in an error, a limit waiting on the person's choice, no driver configured, the AI's place gone | one solid red cell |
| Lost | not connected, or nothing heard from the server for the Lost silence, or no state holds the session | one hollow cell |
| Credits check | out of credits, and a turn has started to check before any live `Text`, `Tool`, or `ChildAgents` progress | nothing |
| None | out of credits and idle; no server; not an AI tab | nothing |

### Working: one blue lamp per active agent

A row of lamps, one per agent at work, with a light sweeping across and back (6.4). The count is the server's active
agents: the child agents, plus one while the AI's own turn is open, and at least 1. Busy and Working draw the same row;
nothing on the bar tells them apart.

Lamp colour: lit, `transcript_style.scanner_ink`; unset in vanilla, so `tab_style.selected_fill`, the light blue of the
selected tab (R030). An unlit lamp while working is the same blue at `ui_style.scanner_dim_gain` of its linear light:
a dark blue housing, not grey.

```
  Five agents, the head on lamp 3 moving right, afterglow behind it:

  [.] [o] [O] [@] [.]          . dark housing   o cooling   O bright   @ head, white core
```

### Idle: one prompt-grey cell (`CursorState::Idle` → `CursorLook::Grey`)

One solid cell, steady, in `prompt_style.fill`, with the cursor glow in that grey (`ui_style.cursor_glow_radius`,
`cursor_glow_strength`). It is the working row settled: activity 0 makes every lamp the prompt's fill, and the row has
folded to one cell. It does not breathe.

**Grey vs. Pulsing Blue pending-wait rule (R239).** `Idle` (`CursorLook::Grey`) means the AI has stopped and is waiting
on nothing. Unless the session is broken (`Red`), out of credits at rest (`None`), or link-lost (`Outline`),
the session MUST remain `Busy` / `Working` (`CursorLook::Pulse`) — never falling back to `Grey`, including across
server restarts and live engine swaps — whenever ANY of the following holds:

1. **Active turn / driver / children:** a turn is open (`openTurn != 0`), the driver is starting or has a runnable
   recovery owed, or the harness reports busy or active background child agents / background programs
   (`childAgents > 0`).
2. **Queued inputs:** prompts, saved continuations, or deliverable wakeable bus messages are queued for the session.
3. **Self-wakes and retry wakes:** a scheduled self-wake (`nexus_bus_send` to self with `in`/`at`, `every == 0`) or
   active retry wake (`wakeRetry`) targets this session (`wakeSession(ai, w.session) == id`), eagerly loaded from
   durable notes at server startup before any new tool call.
4. **Ownership ledger (`nexus_own`):** an unreleased `nexus_own` declaration (`Ownership` in the AI's ledger) targets
   this session (`wakeSession(ai, own.session) == id`), updating immediately on `declare` and `release` and persisting
   across restarts.
5. **SSH jobs and `/goal`:** a background `nexus_ssh` job started by this session is still running or uncollected, or
   an active `/goal` continuation loop (`info.goal` non-empty) is pending for this session.
6. **Waiting on a reply** (Glenn, 2026-12-12: "When you are waiting for her reply, you should not have a grey pip, but
   a blue one."): the AI sent another AI of this nexus a message (`nexus_bus_send`, not a timed one, not to its own
   tabs) from this session (`SessionCursorEngine::note_bus_send`, `AwaitRecord`), and the wait has not ended. It ends
   on the first of: a message from that AI; that AI stopped or off duty (`note_ai_unavailable`); that AI down (every
   session `Down`) or done (idle after it was at work since the message: `set_session_state`); an hour
   (`kAwaitReplyMs`, `expire_awaits` on the caller's clock); or the AI's own `/stop` (`note_ai_stopped`), which drops
   every wait. Kept in memory only: a restart or an engine swap holds none. `app/sync/models/AppSyncCursor.tla`
   `AwaitHeldIffOwed`, with a reversed witness per end (`WAppSyncCursorAwaitKeepsOn*`) and `WAppSyncCursorAwaitGrey`.

**Out of credits wins over passive waits (R261, v1.0.44).** Items 3 to 6, and a `/goal` loop or file job with no turn
running, are passive waits. They never hold the cursor blue on a session that is out of credits: once a usage limit
or an out-of-credits lookup is reported, a session with only passive waits shows `Idle` with the "Out of credits"
bubble and no cursor (`None`, R257). Only a real turn or a running child agent hides the bubble and pulses blue.
Passive waits also never block an `/account` switch's credit lookup, never open a credit-check or attention turn, and
never make `nexus_bus_status who` call an out-of-credits AI working. Covered in v2 code: `app/sync/session_cursor.cpp`
(passive waits vs `credits_out`), `app/drivers/sessions.cpp` (held wakes never report Busy), `game/views/ui_dsl.star`;
`app/sync/models/AppSyncCursor.tla` `PassiveWaitYieldsToOutOfCredits` (its witness `WAppSyncCursorPassiveOutStaysBlue`
plants the blue bug).

```
  [#]      solid, still, the prompt box's grey
```

### Down: steady red

One solid cell in the Down colour (`ui_style.cursor_down_*`, about `#ea3d38`), steady, with a glow in the same red at
`cursor_glow_strength` reaching `cursor_glow_radius`. It stands `cursor_gap` under the last text and does not pulse
(R033). Build this: a session shows Down from the step it breaks, through its automatic recovery, until the recovery's
turn opens; then the working row shows.

```
  [R]      solid red, still, soft red glow
```

### Lost: a hollow outline

A cell outline in the grey cell's place: the Lost stroke times k, inside the cell's edge, in
`prompt_style.fill`, corners `caret_radius × k` less half the stroke, never filled, no glow, steady (R034). Entering
Lost resets the row: one cell, no spread, nothing carried over. The Disconnected card shows over the tab 1000 ms later
(part 07).

```
  [ ]      a thin grey ring, hollow, no glow
```

### Out of credits: no cursor at rest; blue while trying (R257, R261, R263)

While the session's account is out of credits at rest (`Idle`, note: verified Antigravity overage credits with `beyond = true`
and spendable credit balance above minimum threshold clear `"Out"` immediately per R253), no cursor is drawn (`CursorState::None`) and the "Out of credits" bubble at the foot of the
transcript is the status (R103; part 04). As soon as the person sends a prompt (`view->outgoing` -> Frame 1 `Busy`, ahead of any server round trip) or a turn tries to run (`Activity::Busy` or `Activity::Working`, while booting the harness, loading trajectory, running tools, or streaming), `sync::withCredits` preserves `Busy`/`Working` (`CursorLook::Pulse`, pulsing the blue working strip immediately) and `sync::showsOutOfCredits` + `Hub::refresh` hide the "Out of credits" bubble (`TryingIsBlue`, R257; `CursorState::CreditsCheck` and v1.0.35's breathing-red helper are retired in v1.0.43). All ethical account holds (`Supervisor::creditsHeld`, `HoldOutlivesRestart`, and stated `waitUntil_`) and `Hub::rawCredits` friend presence remain intact while trying: if the turn reaches the usage limit again without answering, the "Out of credits" bubble returns immediately at rest (`CursorState::None`); if the turn answers or emits live progress (`Text`, `Tool`, or `ChildAgents`, R247), or a usage lookup reads `CreditVerdict::Available`, out-of-credits clears and `Credits::available` / `Supervisor::creditsAvailable` / `Drivers::accountCreditsAvailable` / `Hub::clearAccountCredits` clear bubbles, `creditsHold_`, and `<dir>/credits` (`CreditsBook`) across every sibling session sharing that account (R257). Passive session waits (`Hub::setWaiting` for one-shot self-wakes, unreleased `nexus_own` ownership, and file/`nexus_ssh` jobs, plus `Supervisor::activity` held wakes `heldWake_`/`limitWake_`) are tracked separately from active supervisor/child work so passive waits show blue `Working` only while `!credits.out`, yielding immediately to `Idle` (`CursorState::None`) and the "Out of credits" bubble when out without blocking `/account` switch credit lookups or marking peers working; `Hub::setActivity` normalizes `Idle` agent counts to `0`, and `Drivers::startSession` (`/clear`), `Drivers::adopt`, and `Supervisor::adopt` carry `<dir>/credits` (`CreditsBook`) across hot-swap adopts and cold restarts (R261, R263). Down stays red while out of credits when the break is something besides the credits. Lost stays Lost.

### A prompt just sent: working from the press

When the person sends a prompt and the server still reports the AI idle, the window shows Busy from the press until the
server's state holds the prompt (R022). It only ever moves the server's Idle to Busy; nothing pressed ever shows grey
ahead of the server. A stop shows as the server says.

### A new session (Command-N)

From Command-N's press until the window hears the server's answer to the create, the tab's cursor shows working,
whatever the session shown before is doing (R094); once the server makes the session, its own state shows and the
sweep is not restarted, while a refused create ends the pressed look. Command-N's page has its own bar from the press
(`tab.id -> sessionId | kSessionScanner` in `view.scanners`), and the new session takes that bar on when the server
makes it (R216). Build this: mark the pending new session's row light in the session menu as working too (not yet
shown in v1.0.35's `sessionList`).

| key | value |
|---|---|
| `ui_style.cursor_down_lightness` | 0.62 |
| `ui_style.cursor_down_chroma` | 0.21 |
| `ui_style.cursor_down_hue` | 27 |
| `ui_style.cursor_glow_radius` | 6 (0 to 64) |
| `ui_style.cursor_glow_strength` | 0.5 (0 to 1) |
| `transcript_style.scanner_ink` | unset: `tab_style.selected_fill` (`#RRGGBB`) |
| (fixed) state looks, pressed look | as above: each state's look, none at rest out of credits, Pulse while trying (`Busy`/`Working`); Idle/None to Busy on prompt press |
| (fixed) Lost silence | 6000 ms |
| (fixed) Lost stroke | 1.5 |

## 6.4 The sweep

### Lamp count: at most two thirds of the row (2/3, matching AI text), with grey overflow pill (R245, R246)

The bar is capped at `2/3` of its row width (`66.666667%`, `ui_style.scanner_share_percent = 66.666667` /
`max_width_fraction = 2/3`, matching AI reply width `reply_width` / `bubble_max_percent`; never full-width wrap, R245,
R246, superseding R092's unbounded full-row span). The row's room is the prompt's width less `left edge inset` and
`ui_style.bubble_padding_x × k` when `conversation_panel` is on (`0` when panel is off):

```
room        = window width × prompt_style.width / 100 - (conversation_panel ? left edge inset + bubble_padding_x × k : 0)
bar_budget  = max(0, room) × (ui_style.scanner_share_percent / 100)   // <= 2/3 row width (66.666667%, R246)
pitch       = (cell width + transcript_style.scanner_gap) × k
fits_plain  = floor((bar_budget + transcript_style.scanner_gap × k + 0.01) / pitch)
// When count > fits_plain, reserve badge_room (gap + CaptionBubble("+N") width) inside bar_budget:
fits_badged = floor((max(0, bar_budget - badge_room) + transcript_style.scanner_gap × k + 0.01) / pitch)
bounded_cnt = clamp(count, 1, kMaxActiveAgents)                   // kMaxChildAgents=4096 -> kMaxActiveAgents=4097
lamps       = bounded_cnt <= clamp(fits_plain, 1, kMaxActiveAgents) ? bounded_cnt : clamp(fits_badged, 1, kMaxActiveAgents)
overflow    = max(0, bounded_cnt - lamps)
```

Because `n` lamps need `n - 1` gaps (`scannerFit`, `src/scanner_glow.h`), one gap is added back before dividing by `pitch`,
with no `+ 1` pitch extra. However narrow the room, the bar shows at least one lamp. Whenever active agent cells exceed
what fits inside that `2/3` cap (`count > lamps`), lamps are clipped so the lamps **plus** badge stay within `2/3` and
the clipped `+N` count (`+<count - lamps>`) renders in a little grey `CaptionBubble` pill (`Meta` role in status/muted
tone) immediately to the right of the lamps (R245, R246, updating R093; `/agents` continues to report the per-model and
per-effort table in one bubble, R223, 4.5.4, part 10). The gap between lamps is `transcript_style.scanner_gap`,
4.2 points (0.15 of the body size). Active child agents are clamped at `kMaxChildAgents = 4096` (`kMaxActiveAgents = 4097` including the parent session) before layout and overflow calculation so uint32 arithmetic never wraps or inflates `+N`. On Antigravity (`AntigravityAgents`), running lamp count binds each completed `invoke_subagent` to its returned `conversationId` and `Role` label (never `Prompt`), decrements individual killed workers on `manage_subagents(Action="kill", ConversationIds=[...])`, reconciles active vs idle workers on `manage_subagents(Action="list")`, re-activates messaged workers on `send_message(Recipient=...)`, and clears all on `manage_subagents(Action="kill_all")` or turn end so short-lived workers never accumulate (R251). On Muse (`muse_account.py`), when project tools are served, `.agents/agents/{general-purpose,spark,wonder}.md` are staged in the private `--trust-workspace` room to pin default `subagent_spawn` (`general-purpose` and `spark`) to `muse-spark-1.3` at `medium` effort (`wonder` to `muse-wonder-1.0` at `high` effort) without changing the parent session's model or effort (R256). Before spawning `muse serve` on a resumed Muse session, `muse_account.settle_session_subagents(home, session_id)` traverses the session directory with `O_NOFOLLOW`, takes a non-blocking `flock(LOCK_EX | LOCK_NB)` writer lease on `.session.lock`, and appends + `fsync`s `subagent.control.status_updated` (`"closed"`) for any unfinished child not yet `resultReady` or `closed` so crashed `recoveryPending` rows never leak `agents.execution_capacity = 64` root slots (`re-f1cfac82`, R259). The default per-session `max_subagents` ceiling is `kDefaultMaxSubagents = 1024` (`ais.json` top-level and per-AI overrides in `[1, 1024]`), with Muse's `-c agents.execution_capacity` clamped to `min(limit + 1, 64)` (`MUSE_MOST_CAPACITY = 64` = 63 concurrent sub-agents + 1 root slot) and `scannerFit` verified at `100` and `1025` active lamps (`1024` sub-agents + `1` root turn, `63` clipped lamps + `+N` badge; R260). Child `(label, model, effort)` metadata caps at `kMaxChildLabels = 1024` (`MAX_CHILD_LABELS = 1024`) while `Hub::setChildren` preserves true `childCounts_[id]` so overflow children above `1024` report as `—` without turning into parent rows (R262), and `AntigravityAgents.park()` resets live turn trackers on a parked host while keeping idle workers' `(Role, model, effort)` across turns (R263).

### The head: curve and motion

The head's place over one cycle of `transcript_style.scanner_seconds` (1.5 s) is the curve
`transcript_style.scanner_curve`, 0 the first lamp and 1 the last, scaled to the lamps the cycle crosses. The shipped
curve is `[[0, 0], [0.5, 1], [1, 0]]`: left to right in 0.75 s, right to left in 0.75 s.

Between keyframes the head moves as `transcript_style.scanner_motion` says:

- `"ease"` (shipped): a half cosine, `(1 - cos(π t)) / 2`. The head is fastest in the middle and slows
  to a stop at each end, then turns at zero speed with no hold. A pause at the ends is a curve with repeated values, for
  example `[[0, 0], [0.1, 0], [0.5, 1], [0.6, 1], [1, 0]]`.
- `"linear"`: constant speed, reversing at once (not the default, R085).

Any other motion name is refused. A curve has 2 to 64 `[time, value]` pairs, times rising from exactly 0 to exactly 1,
values 0 to 1.

### The light on each lamp

Each lamp takes a Gaussian of the head: `exp(-0.5 × (distance / scanner_spread)²)`, distance in lamps.
With `ui_style.scanner_spread` 0.55 the head's lamp is at 1, its neighbours at about 0.19 and the next at about 0.001:
a narrow light.

### Afterglow

Every lamp the head lit keeps that light and lets it die away to 1/e in `ui_style.scanner_decay_seconds`, 0.35 s
shipped. A lamp's light is the largest of the head's light on it now and, for each moment of the past, the head's light
then times `e^(-age / decay)`. The past is walked in steps of the afterglow step; within a step the head moves along a
straight segment and each lamp takes the light of the segment's nearest point, so a fast head leaves no gaps. The walk
stops where the glow falls below half an 8-bit level, `decay × ln 510` seconds back (about 2.18 s), or at the
sweep's start. So the head drags a tail of cooling lamps, and the tail flips side when the head turns.

### One lamp: the pulse in place

A row of one lamp does not sweep. Its light is `lerp(scanner_pulse_floor, 1, curve(phase))` over the same cycle and
curve: shipped, it breathes from 0.12 to full and back every 1.5 s, easing at both ends. The caret is the same pulse
half a cycle out of phase (R077): while the AI works it runs on the pip's clock, so when the pip is bright the caret
is dim; while idle before any work on that session its clock runs from process `t = 0` (`view.time`), and after work from the AI's last start of work (part 05).

### Pips come and go whole

When the count of agents changes while the AI works, the change waits `transcript_style.scanner_count_hold` (0.25 s): a
count that changes and comes back inside the hold changes nothing on screen, so no lamp flickers in for a few frames
(R086). Starting to work shows the count at once. A change that holds adds or removes lamps at the right end; the other
lamps keep their places, size, spacing and light, the head keeps its place and timing, and nothing tweens (R082). The
cycle under way finishes over the lamps it began with; past a removed last lamp the head goes on unseen. The next cycle
crosses the lamps there are.

### The clock, per session, across tabs

The sweep is a function of the time since that session's AI began working, kept per session, never of when its tab or
the session was last shown (R083, R216). Every live session is followed each round for when its AI starts and stops and
for its count, whether it shows in a tab behind, in no tab, or in the shown tab. A session shown again draws its row
settled, with the light where it would be had it never been left, at its own count. A session archived has its bar
dropped. A tab that shows no session (no server, the primary conversation, Command-N's page before its session is
made) has a bar of its own. A nudge restarts the clock of the session it lands on (6.7); the prompt caret's pulse
follows the shown session's bar.

| key | value |
|---|---|
| `transcript_style.scanner_curve` | `[[0, 0], [0.5, 1], [1, 0]]` (2 to 64 points) |
| `transcript_style.scanner_motion` | `"ease"` (`"ease"` or `"linear"`) |
| `transcript_style.scanner_seconds` | 1.5 (0.4 to 10) |
| `transcript_style.scanner_gap` | 4.2 (0 to 128) |
| `transcript_style.scanner_pulse_floor` | 0.12 (0 to 1) |
| `transcript_style.scanner_count_hold` | 0.25 (0 to 3) |
| `ui_style.scanner_spread` | 0.55 (at least 0.01) |
| `ui_style.scanner_decay_seconds` | 0.35 (0 to 3; 0 leaves no tail) |
| (fixed) ease shape, lamp light shape | half cosine; Gaussian `exp(-0.5 × (distance / spread)²)` |
| (fixed) afterglow step, reach | 1/120 s; `decay × ln 510` |

## 6.5 The lamp: glow and bloom

Each lamp is drawn as an incandescent bulb (R084). For a lamp at light `l` (0 to 1):

1. **Brightness.** In linear light the lamp is the ink times `gain = lerp(scanner_dim_gain, peak, l²)`. The square
   makes a lamp the head leaves fall fast and then linger dim, as a bulb cools. An unlit lamp while working is
   the ink at `scanner_dim_gain` (0.09): the dark housing.
2. **White core.** The lamp's fill is the ink moved toward white by `scanner_core × l³` (0.7 at the head), then times
   the gain. The cube makes the white go first as the lamp cools.
3. **Rim.** Where the core is whiter than the body, an inset shadow in the body colour (the ink at the gain, no white)
   is drawn inside the lamp's edge: blur and spread the rim's shares of the cell's width. So a hot lamp reads as a
   white filament in blue glass.
4. **Glow.** Two outer box shadows in the body colour: a tight halo and a wide bloom, each blur a share of `reach`
   at an alpha share of `strength`. While working,
   `strength = scanner_glow_strength × l²` and `reach = scanner_glow_radius × k`; an unlit lamp has none. As the row
   settles to grey, both move linearly with activity to `cursor_glow_strength` and `cursor_glow_radius`. The strength
   is quantised to 1/64.
5. **Stacking.** A brighter lamp's glow lies over its dimmer neighbour: each lamp's stacking level is its 8-bit light
   divided by 32.
6. **HDR peak.** `peak = clamp(display headroom, 1, transcript_style.scanner_peak)`, quantised to 1/64. On a
   display with extended range the head reaches up to 3 times SDR white; on an SDR display the peak is 1. Headroom above
   1 is reported on macOS, iOS, and Windows in HDR mode; Linux and Android report 1 (11.11).

The light and the activity are quantised to 8 bits, so the renderer's style records stay bounded. All colour mixing is
in linear light, encoded back to sRGB. A box shadow's blur is drawn as a Gaussian following the cell's rounded corners
(11.9); it takes no room and moves no edge. The grey and red cells and the caret glow the same way in their own colour;
the Lost outline has none.

| key | value |
|---|---|
| `transcript_style.scanner_peak` | 3 (1 to 8) |
| `ui_style.scanner_dim_gain` | 0.09 |
| `ui_style.scanner_core` | 0.7 (0 to 1) |
| `ui_style.scanner_glow_radius` | 9 (0 to 64) |
| `ui_style.scanner_glow_strength` | 0.75 (0 to 1) |
| (fixed) brightness, core exponents | 2 (`l²`), 3 (`l³`) |
| (fixed) rim blur, spread | 0.55, 0.06 of the cell's width |
| (fixed) halo blur, alpha | `0.45 × reach`, `0.7 × strength` |
| (fixed) bloom blur, alpha | `1.1 × reach`, `0.55 × strength` |
| (fixed) glow strength step, peak step, stacking divisor | 1/64, 1/64, 32 |

## 6.6 Transitions

There are no tweens between looks except these, all on the state row. Each case below is the target, including when a
transition is cut short by another.

1. **Stopped to working.** The clock starts, the count shows at once, the colour is lit at once (activity 1), and the
   row spreads out of the one cell: every lamp starts on the first lamp's place and the spacing grows toward its full
   pitch with time constant `transcript_style.scanner_ease` (1/30 s), snapping within the spread snap. The row
   unfolds in about a tenth of a second while the head starts from the left.
2. **Working to stopped, mid-sweep.** The sweep freezes where it was, its clock stopped at the moment the server said
   stopped. The row stays spread for `transcript_style.scanner_pause` (0.1 s), then folds into the first cell with the
   same time constant. Meanwhile the colour fades linearly to the prompt's grey over `transcript_style.scanner_fade`
   (0.17 s), and the glow moves from the scanner's to the cursor's. Once folded, the count is one: the grey cell.
3. **Stopped to working while still folding or fading.** The clock restarts from the left and the afterglow is
   cleared; the colour is lit at once. If the new count is larger than the old, the spread restarts from
   `(old - 1) / (new - 1)` and eases out; otherwise it snaps to full spread.
4. **Count change while working.** It waits `scanner_count_hold`; lamps are added or removed at the right end; spread,
   clock and afterglow are kept, and the change shows from the next cycle. A change that reverses within the hold shows
   nothing.
5. **A nudge mid-sweep.** Every lamp jumps to `scanner_nudge_peak`, fades, stays dark, then the sweep restarts from the
   left with no afterglow. Count and spread are unchanged.
6. **A second nudge during a nudge.** The sequence starts afresh from the new press; the latest press wins. One sound
   per press; key repeats are dropped.
7. **Work stops during a nudge.** The flash keeps fading on its own curve while the colour fades to grey over
   `scanner_fade` and the row folds. The frozen sweep shows its start (head on the first lamp), because the restart lies
   after the stop.
8. **Work starts during a cosmetic nudge** (a send to an idle AI just after a nudge). The rest of the flash and dark
   shows lit. The sweep starts at the nudge's restart, not at the press: its origin is the later of the start and the
   press plus fade plus dark.
9. **Into Lost.** At once: one hollow cell; count, spread and afterglow are reset. Out of Lost into working, the row
   unfolds from one cell and the clock starts from the left; out of Lost into idle, the grey cell.
10. **Into Red or into no cursor (out of credits).** At once. Red is the separate block `cursor_gap` under the text;
    while it shows, the row's record is not touched. Back to working when the row was working before: the sweep
    resumes on its old clock, already spread, with no unfold. Back to working from stopped: the normal start (1).
11. **A prompt pressed over the server's idle.** The press is the stopped-to-working start (1). When the server's state
    holds the prompt and reports Busy, nothing changes; when it reports idle (the turn already ended), working to
    stopped (2).
12. **Tab switch mid-anything.** Each AI's clock is its own, and tabs not shown are followed every frame. Build this:
    a tab shown again draws settled: spread while working, one cell when not, with no unfold or fold, its light where
    it would be had it never been left (in v1.0.35, `follow()` leaves `other.spread` unsettled if switched away
    mid-transition with `working` unchanged). The caret takes the shown tab's clock at once, so its phase may jump.
13. **Reduce Motion (or idle animation off) turned on mid-animation.** From the next frame the head stands still
    mid-row, the afterglow is cleared, the spread snaps to its goal, and the colour is 0 when not working. A nudge under
    way is cut (no flash or dark; the clock restarts at the press). The caret is held lit. Turned back off, the sweep
    resumes from its clock.
14. **Overlay hidden.** No frames are drawn. Time runs on, so on show the row and caret are where their clocks put
    them. A transition that ended while hidden is not replayed.

| key | value |
|---|---|
| `transcript_style.scanner_ease` | 1/30 (0.005 to 2) |
| `transcript_style.scanner_pause` | 0.1 (0 to 3) |
| `transcript_style.scanner_fade` | 0.17 (0.005 to 3) |
| (fixed) spread snap | 0.008 |

## 6.7 The nudge

### What triggers it

The presses that nudge, their plan and which of them poke the AI are 5.7's table (see 5.7; the LOCKED table, R043,
R044). Off macOS, Command is Alt (R162). On the press the window plays `sounds.nudge` (part 09) and records the
moment of the nudge for the tab's row. A tab with no row yet has nothing to flash.

### What it looks like while working

From the press (R087, R089):

1. **Flash.** Every lamp lights to `transcript_style.scanner_nudge_peak` (1: the head's full light, white core, full
   bloom, HDR peak) at once.
2. **Fade.** The light falls as `peak × (1 - t / scanner_nudge_seconds)²`: fast at first, settling
   gently, to dark at 0.3 s (R088).
3. **Dark.** Every lamp stays at its dark housing for `scanner_nudge_dark_seconds`, 0.055 s (R090). No sweep lamp is
   lit from the press to the restart.
4. **Restart.** The sweep starts again from the left lamp, moving right, exactly as if the AI had begun working then,
   with no afterglow from before. So the vanilla sweep restarts 0.355 s after the press.

A second nudge during the sequence starts it afresh. Holding Enter nudges once: key repeats are dropped (R091). The
caret's out-of-phase pulse follows the restarted clock (part 05).

```
  t = 0           [@] [@] [@] [@] [@]     every lamp at full light
  t = 0.15 s      [o] [o] [o] [o] [o]     a quarter of the light left
  t = 0.30-0.355  [.] [.] [.] [.] [.]     dark housing
  t = 0.355 s     [@] [.] [.] [.] [.]     the sweep from the left, moving right
```

### On a stopped AI

A cosmetic nudge on a stopped AI shows the nudge on the grey cell: it lights in the scanner's colour at
`scanner_nudge_peak`, fades over `scanner_nudge_seconds`, stays dark for `scanner_nudge_dark_seconds`, and returns to
the grey cell, with the nudge sound on the press (R051, R055).

```
  t = 0           [@]      the one cell flashes blue-white
  t = 0.15 s      [o]      fading
  t = 0.30-0.355  [.]      dark housing
  t = 0.355 s     [#]      the grey cell again
```

A full send to a stopped AI flashes the working row: its send shows the AI at work from the press, so the row is lit
while the flash runs (6.6 case 8). On a red cell, the Lost outline, or no cursor, a nudge draws nothing; the sound
still plays.

| key | value |
|---|---|
| `transcript_style.scanner_nudge_peak` | 1 (0 to 1) |
| `transcript_style.scanner_nudge_seconds` | 0.3 (0.05 to 2) |
| `transcript_style.scanner_nudge_dark_seconds` | 0.055 (0 to 2) |
| (fixed) nudge fade shape | `peak × (1 - t / seconds)²` |

## 6.8 Feedback without poking

Every press is answered on screen and in the speaker on the press itself; the AI is disturbed only when the press
carries something it needs to read (R081, R022). The window repeats its answer as often as the person presses; the
server sees a message only when there is work in it, and decides again itself.

1. **The cosmetic nudge sends nothing.** It plays the sound and the flash, clears a whitespace-only draft, and sends no
   action. Pressed every second, it is a sound and a flash every second, nothing else.
2. **The real nudge pokes once.** With prompts sent and unread, the empty Enter adds one take. The server hands the AI
   the sent and unread prompts as one message only while a turn is open and something is unread, and otherwise does
   nothing. Every shipped harness writes it into the running turn, read at the AI's next tool boundary; nothing stops
   and no child agent ends (R050). A second Enter before the window hears the server's queue emptied sends a second
   take, which finds nothing and reaches no AI.
3. **The pressed look is a look.** It sends nothing more.

**The AI is poked** by a send (a typed prompt, a held bubble released), a take (the real nudge, a full send while
working), a stop, and a slash command the server runs. **Only the bar and the speaker move** for the cosmetic nudge,
holding text into the held bubble, the pressed look, and key repeats. There is no time-based debounce: the coalescing
is the dropped repeat, the server's decision on each take, and the count hold.

## 6.9 Reduced motion

The bar animates only while idle animation is allowed: `transcript_style.idle_animations` on, the system's Reduce
Motion off, and the battery rule (`transcript_style.battery_animation_idle_seconds`; part 08 owns these keys). When it
is not:

- The head stands still at the curve's still phase: with the shipped curve and ease, the middle of the
  row, `(lamps - 1) × curve(0.25)`. No afterglow.
- A single lamp is held fully lit; so is the caret.
- No spread animation (the row snaps open and shut), no pause, no colour fade (activity goes to 0 at once).
- No nudge flash or dark: the nudge only restarts the clock, which a still head does not show. The sound still plays.
- The grey, red and outline cells are still anyway.

| key | value |
|---|---|
| (fixed) still phase | 0.25 of the cycle |

## 6.10 Many agents, narrow windows, platforms

- **Many agents.** The bar stays capped at `<= 2/3` (`66.666667%`, matching AI reply width) of its row width and never
  wraps; whenever cells exceed what fits inside that `2/3` cap (including badge room), the little grey `+<N>`
  `CaptionBubble` overflow pill shows to the right of the lamps within the `2/3` cap (R245, R246). `/agents` gives the
  per-model/effort breakdown. The `2/3` cap also bounds layout work for large fleets.
- **Narrow windows.** The room follows `prompt_style.width`; on a tablet the prompt is the window less
  `ui_style.tablet_edge` a side (part 05). However narrow, at least one lamp shows.
- **Zoom.** Every length scales with k; the lamp count follows the zoomed pitch.
- **Platforms.** The same code draws the bar everywhere; only the HDR peak differs, by what the display reports (6.5).

## 6.11 Session lights

In the session menu under an AI's tab (part 07 owns the menu), each row starts with a round light for that session's
state: a circle of the light size across, the light gap before the label, radius half its size. The row of the session
the tab shows takes the tab's own cursor, so a prompt just sent (even from out of credits), or a session just asked for, shows working at once, and
while idle out of credits it shows no light, as the cursor shows none; other rows take the
server's state.

Each session-menu light is steady, never breathing (`kBreathLevels - 1`, `src/view.cpp:7630-7631`).

Build this: align session-menu lights with the state cursor (R035, R257): light blue (`cursor_busy_bright_*`) while its AI
works or tries (`Busy` or `Working`, including from out of credits), `prompt_style.fill` grey when stopped (`Idle`/`None`), a hollow outline in
`prompt_style.fill` when `Lost`, red (`cursor_down_*`) when `Down`, and nothing while idle out of credits (`CursorState::CreditsCheck` retired in v1.0.43).

| State | Target light (Build this, R035, R257) | Live v1.0.35 (`src/view.cpp:754-783, 7630-7631`) |
|---|---|---|
| Busy | `ui_style.cursor_busy_bright_*` (light blue, `#8ddcff`) | same |
| Working | `ui_style.cursor_busy_bright_*` (light blue) | `ui_style.cursor_working_*` (orange) |
| Idle, None | `prompt_style.fill` (prompt grey) | `tab_style.ink` (`#999999`) |
| Out of credits, idle | none: no light | `tab_style.ink` (`#999999`, not hidden) |
| Down | `ui_style.cursor_down_*` (red, `#ea3d38`) | same |
| Out of credits, trying (`Busy`/`Working`) | `ui_style.cursor_busy_bright_*` (light blue; v1.0.43 retired `CreditsCheck`) | bright red (`cursor_down_*`) |
| Lost | hollow ring in `prompt_style.fill` | solid grey dot in `ui_style.cursor_lost_*` |

The light is drawn at the top of the cursor's breath (`kBreathLevels - 1`).

| key | value |
|---|---|
| `ui_style.cursor_busy_bright_lightness` | 0.86 |
| `ui_style.cursor_busy_bright_chroma` | 0.1 |
| `ui_style.cursor_busy_bright_hue` | 235 |
| (fixed) light size, light gap | `round(0.5 em)` of the tab label's role, each |
| (fixed) breath levels | 32 |

### Keys unused or session-menu-only in vanilla

`ui_style.cursor_busy_dim_*` (0.66, 0.1, 235) and `cursor_idle_*` (0.5, 0.15, 262, dark blue) are read and validated
but draw nothing in vanilla. In v1.0.35, `cursor_working_*` (0.76, 0.16, 62, orange) and `cursor_lost_*` (0.42, 0, 0,
solid grey) are drawn only for session-menu lights (`sessionDropMenu`), and become unused once the Build this target
above aligns session lights with the state cursor. On the bar, Busy and Working are `scanner_ink`.

## 6.12 Keys

The bar is display only: no focus, no pointer, no key, nothing clickable. What changes it: the empty Enter, Command-Enter
and Command-Shift-Enter (6.7; part 05), a send (working from the press), Command-Escape (a stop; grey when the server
says stopped; part 10), Command-N (6.3; part 10) and the session menu's keys (another session's state; part 07).
`/agents` answers with the number of active agents in one bubble and leaves the bar unchanged (part 10). Off macOS,
Command is Alt.
