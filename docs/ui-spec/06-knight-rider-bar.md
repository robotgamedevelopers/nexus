# 06 The knight rider bar

Line numbers: v1.0.19 (tag, commit 8ed00239). Files are cited as `src/file:line` and `window.star:line`
(`policy/rules/client/window.star`); `config.json` is `policy/rules/config.json`.

This part describes the state cursor of an AI's tab and the scanner it turns into while the AI works: every state, the
sweep, the lamps' glow, the nudge, and how a press gets an answer on screen at once without poking the AI each time. It
also owns the colours of the session lights in the session menu. It owns the values `transcript_style.scanner_*`,
`ui_style.scanner_*`, `ui_style.cursor_*` (colours, glow, gap) and the constants of `src/scanner_glow.h`, `src/cursor.h`
and the lamp and glow code in `src/view.cpp`. The prompt's orange caret is drawn as a one-lamp scanner, but its look
and keys belong to the prompt part (05); the sound of the nudge belongs to the sound part (09); the session menu's rows,
keys and layout belong to the cards and menus part (07). `ui_style.highlight_*` and `transcript_style.highlight_*` are
the selection flash on tabs and selectors (`src/view.cpp:1279-1299`), not part of the bar.

## What it feels like

Under the last thing an AI said there is one small rounded cell, the size of the prompt's caret. It tells the person,
at a glance, what that AI is doing, and nothing else.

When the AI is stopped and waiting for the person, the cell is a still, dark grey block: the same grey as the prompt
box. The owner must be able to trust it: grey means stopped and waiting, never anything else.

When the AI works, the cell becomes a row of small blue lamps, one for each agent at work (the AI itself during its
turn, plus each sub-agent it runs). A light sweeps across the row and back, as the scanner on the front of KITT, the
car in the 1980s show Knight Rider. The light slows into each end and turns without stopping. Each lamp is drawn as an
incandescent bulb: the lamp under the light burns almost white in its middle, with a blue rim and a soft blue bloom
around it; the lamps it has just passed cool down over a third of a second, white first, then blue, into a dark blue
housing. On a display with extended brightness (HDR) the head burns brighter than white. With one agent the single
lamp does not sweep; it breathes, bright and dim, every one and a half seconds.

When an agent starts or ends, its lamp appears or goes at the right end of the row, whole. Nothing else moves.

When the AI is broken, the cell is a still red block. When the window has lost its server, the cell is a hollow grey
outline: "nexus does not know right now". When the AI's account is out of credits, there is no cell at all; the red
"Out of credits" bubble is the status.

The person presses Enter on an empty prompt to nudge. Whatever else that press does, the window answers on the press
itself: a two-note chime, and every lamp of the row flashes bright at once, fades to dark, rests dark for a moment, and
the sweep starts again from the left. The flash is a cosmetic answer. It only pokes the AI (sends anything to the
server) when there is something for the AI to read: prompts the person already sent that the AI has not taken. Press
it ten times with nothing waiting and the AI hears nothing; the person sees and hears ten nudges.

When the person sends a prompt to a stopped AI, the cell starts working on the press, before the server has answered,
so the window never looks dead after a send.

## Terms

- **State cursor**: the one mark under the last text of an AI's tab that shows the session's state.
- **Scanner**, **strip** or **knight rider bar**: the state cursor while it is a row of lamps (working, and the single
  cell it folds into when the AI stops).
- **Lamp**, **cell** or **pip**: one rounded block of the strip. The owner calls them pips.
- **Head**: the place along the strip where the moving light is centred, measured in lamps (0 is the first lamp).
- **Afterglow**: the light a lamp keeps after the head has passed it, dying away over time.
- **Activity**: how "lit" the strip's colour is, 1 while working, falling to 0 as it settles to the grey cell.
- **Nudge**: the flash, dark and restart of the sweep (plus the nudge sound) that answers an empty Enter and the full
  sends. A **real nudge** also interrupts the AI; a **cosmetic nudge** interrupts nothing.
- **Poke**: a message the window sends to the server that reaches the AI (a send, a take of the queue, an interrupt).
- **Sent and unread**: prompts the person sent while the AI worked, which the server holds and the AI has not taken
  (the tab's `queue`).
- **Held bubble**: text the person pressed Enter on, kept in the window, not sent (orange dashed; part 05).
- **k**: the text scale, the person's zoom (`ui_style.zoom_*`, part 03). Every length in points below is multiplied by k.
- **OKLCH**: a colour as lightness (0 to 1), chroma and hue in degrees. The window converts it to sRGB
  (`cursorFill`, `src/view.cpp:752-785`).

## Owner's rulings that govern the bar

Newest wins. These are quoted from AGENTS.md (v1.0.19) unless another file is named.

- 2026-11-29: "if the session is broken, just make the cursor red. the end." (AGENTS.md:133)
- 2026-11-30: "It's vitally important that I can trust the grey prompt literally means 'This AI is stopped and waiting
  for input'" (AGENTS.md:196)
- 2026-11-30, the Lost outline: "a 1.5 pt stroke, no fill" (`src/cursor.h:35`)
- 2026-11-30: "Sometimes when new pips are added, or removed, the knight rider bar seems to judder a little bit. Please
  just add/remove pips as a whole, don't do anything else." (AGENTS.md:197)
- 2026-11-30: "it should be tracked as a function of time so I can return and it is not reset to left." (AGENTS.md:197)
- 2026-11-30: "Can you add some glow around the cursor, and the knight rider bar", and "Give it the 80s knight rider
  vibe" (AGENTS.md:198)
- 2026-11-30, of a linear sweep: "the constant time looks terrible. Please go back to ease-in" (`window.star:49-50`,
  `src/scanner_glow.h:33-36`)
- 2026-11-30, the caret: "make the prompt orange equivalent to a one pip knight rider bar (but have it out of phase,
  thanks!)" (`src/scanner_glow.h:232-234`; part 05 owns the caret)
- 2026-11-30, out of credits, which these words change for that state only: "I don't need to see a red cursor when out
  of credits. No cursor is fine. Out of credits bubble is the only status display i need to see what's happening." and
  "red prompt is just a convenient way to signal ai is broken somehow" (AGENTS.md:137)
- 2026-12-01: "In Stella I am still seeing phantom flashes of cells in the knight rider bar for a few frames", "I really
  want this to be fixed. It looks terrible." (`src/scanner_glow.h:141-145`)
- 2026-12-01, the nudge: "can you make the whole knight rider display flash bright then quickly fade on the nudge too?"
  and "reset it to left of sweep." (`src/scanner_glow.h:173-174`)
- 2026-12-01, switching account: "if it does, go to a blue prompt (knight rider)" (AGENTS.md:138)
- 2026-12-02, LOCKED: "the design is now locked. no more changes to prompting and queing, knight rider, sounds,
  interrupt, nudge, and full send OK?" (AGENTS.md:141)
- 2026-12-02: "extend the nudge so it flashes, then goes dark, before restarting the knight rider sweep left to right
  (after the sound finishes basically)." (AGENTS.md:192) and, on its timing, "reduce the delay after nudge before it
  goes to scanning again on knight rider to 25% of current time" (`docs/policy.md:1163`)
- 2026-12-02: "If there is NOTHING to interrupt the AI for. play the fucking sound and thing and make it cosmetic. but
  doen't interrupt the AI" (AGENTS.md:192)
- 2026-12-02: "it should correspond to a press, not a hold of enter" (AGENTS.md:192)
- 2026-12-02: "everything driven by the user from input, must have immediate change (visuals, sounds...)" (AGENTS.md:185,
  :196)
- 2026-12-04, session menu: "each row a light for what its AI is doing (blue at work, grey stopped, red down)"
  (AGENTS.md:338, the rule's words; the owner's quote there is about the click that opens the menu)
- 2026-12-04 (merged after v1.0.19): "Please always go to activity of the AI in the knight rider pip while you are
  loading that AI in the new session. always flashing like active. otherwise, seems like not working, doing anything."
  (origin/main AGENTS.md; see "Merged, not yet live")

## Where the bar stands

The bar stands in the AI's conversation column, on its own line under the last text, on the AI's left edge: its first
cell starts where the AI's reply text and the prompt's caret start (`ui_style.prompt_border_width` plus
`prompt_style.padding_x` from the panel's side; `leftEdgeInset`, `src/view.cpp:276-278`). It never shows on a terminal
or dashboard tab.

Every cell is the prompt caret's size and shape: `prompt_style.caret_height` tall, `caret_height * caret_aspect` wide,
corners `prompt_style.caret_radius` (`segmentSize`, `src/window_app.h:72-75`; `src/view.cpp:492-496`). With the
shipped prompt values a cell is about 17.3 by 28 points with 3.36 point corners. No cell has a square corner.

Vertical place (shipped values, k = 1):

- The working strip, the grey cell and the Lost outline stand in a row whose top is the caret's inset below the last
  text: `max(0, (prompt_style.height - caret_height) / 2 + caret_offset_y)`, about 28.6 points
  (`caretInset`, `src/view.cpp:280-283`; `src/view.cpp:5511-5516`). With no text above it, the same inset is measured
  from the panel's top.
- The red cell is a separate block that stands `ui_style.cursor_gap` (14 points) under the last text
  (`src/view.cpp:497-503`). So red sits about 14 points higher than grey. Nothing animates between them.
- When the last entry is the person's own bubble, or a sending, queued or held bubble shows, the strip row is lifted
  out of the flow and pinned to the foot of the column, its bottom the caret's inset under the prompt line, beside the
  bubbles on the right; the bubbles stack in front of it (`src/view.cpp:5518-5545`). Part 04 owns the bubbles' side.
  Newest ruling, Glenn, 2026-12-05 (live): "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that." So the person's bubbles that share the bar's row stay beside it until the bar passes 50% of the row (a configurable share), then move to the line above the bar. v1.0.19 does not do this: the bubbles always stand beside the bar, whatever its length. In progress.

```
  The AI's last line of reply text ends here.
                                                   <- about 28.6 pt (caret inset)
  [#]                                              Grey: stopped, waiting for the person
```

The lamps' glow reaches past the cells and takes no room: it is drawn as box shadows. The row is clipped left and
right only, never up or down; when the row is pinned, its left edge stands out by the glow's room,
`ceil(max(scanner_glow_radius, cursor_glow_radius) * k * 1.5)` (14 points shipped), so the first lamp's glow is
never cut (`src/view.cpp:5525`, `:5532-5541`).

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.cursor_gap` | `14` | config.json | configurable: `ui_style.cursor_gap` (0 to 4096) |
| `const:src/view.cpp:5525:glow room` | `std::ceil(std::max(look.ui.scanner_glow_radius, look.ui.cursor_glow_radius) * k() * 1.5f)` | src/view.cpp:5525 | not yet configurable (C++ at src/view.cpp:5525) |

The cell size keys (`prompt_style.caret_height`, `caret_aspect`, `caret_radius`, `caret_offset_y`, `height`,
`padding_x`) are the prompt part's; `ui_style.entry_gap` and `bubble_padding_*` are the transcript part's.

## The states

The window draws the state the server reports for the session the tab shows, with three exceptions made on the
window's side: a lost link, a prompt just pressed, and out of credits. The mapping is `sync::cursorFrom` and
`sync::withCredits` (`src/sync/client.cpp:39-66`) and `FrameHost::cursorShown` (`src/frame_host.cpp:1044-1054`); each
state's look is `cursorLook` (`src/cursor.cpp:5-17`).

| State (`CursorState`) | When | Look | Drawn |
|---|---|---|---|
| Busy | a turn is open, starting or stopping; a driver starting; a prompt waiting to be taken; a recovery owed (v1.0.19) | Pulse | the working strip |
| Working | the AI's harness waits on one or more child agents (`Supervisor::activity`, `src/server/supervisor.cpp:552`) | Pulse | the working strip, identical to Busy |
| Idle | stopped, waiting for the person | Grey | one solid cell in the prompt's grey |
| Down | broken: driver crashed or keeps failing to start, no login, the last turn ended in an error, a model limit waiting on the person's choice, no driver configured, the AI's place gone | Red | one solid red cell |
| Lost | the window is not connected, or has not heard the server for `kQuietMs` (6000 ms), or no state holds the session | Outline | one hollow cell |
| CreditsCheck | out of credits, and a turn runs (the check) | None | nothing |
| None | out of credits and idle; no server; not an AI tab | None | nothing |

### Working: one light-blue lamp per active agent

What the person sees: a row of lamps, one per agent at work, with a light sweeping across and back (next sections).
The count is the server's `activeAgents`: the child agents plus one while the AI's own turn is open
(`Supervisor::activeAgents`, `src/server/supervisor.h:508`), and at least 1 (`src/view.cpp:5473`). Busy and Working
draw the same strip; nothing on the bar tells them apart.

Lamp colour: lit, `transcript_style.scanner_ink`; unset in vanilla, so `tab_style.selected_fill`, the light blue of the
selected tab (`src/view.cpp:811`). An unlit lamp while working is the same blue at `ui_style.scanner_dim_gain` of its
linear light: a dark blue housing, not grey.

```
  Five agents, the head on lamp 3 moving right, afterglow behind it:

  [.] [o] [O] [@] [.]          . dark housing   o cooling   O bright   @ head, white core
```

### Waiting for the person: one prompt-grey cell

One solid cell, steady, in `prompt_style.fill` (the prompt box's grey), with the cursor glow in that grey
(`ui_style.cursor_glow_radius`, `cursor_glow_strength`). It is the working strip settled: activity 0 makes every lamp
the prompt's fill (`scannerLamp`, `src/view.cpp:816`), and the strip has folded to one cell. It does not breathe.
`ui_style.cursor_idle_*` is not used for it (see "Keys that draw nothing").

```
  [#]      solid, still, the prompt box's grey
```

### Down: steady red

One solid cell in the Down colour (`ui_style.cursor_down_*`, about `#ea3d38`), steady, with a glow in the same red at
`cursor_glow_strength` reaching `cursor_glow_radius` (`src/view.cpp:5633-5638`). It stands `cursor_gap` under the
last text. It does not pulse. It goes when the server reports the session working again (a turn answered with no
error, AGENTS.md:133).

```
  [R]      solid red, still, soft red glow
```

### Lost: a hollow outline

A cell outline in the grey cell's place: a stroke `kLostOutlinePoints` (1.5 points) times k wide, inside the cell's
edge, in `prompt_style.fill`, corners `caret_radius * k` less half the stroke, never filled, no glow, steady
(`paintLostOutline`, `src/view.cpp:927-943`; `src/view.cpp:5583-5604`). Entering Lost resets the strip: one cell, no
spread, nothing carried over (`src/view.cpp:5458-5466`). When the link is lost for a second, the Disconnected card also
shows over the tab (part 07 or 10).

```
  [ ]      a thin grey ring, hollow, no glow
```

### Out of credits: no cursor

While the session's account is out of credits, no cursor is drawn, whether the AI is idle or a turn runs to check the
credits (`withCredits`, `src/sync/client.cpp:39-47`; `cursorLook` CreditsCheck, `src/cursor.cpp:12-13`). The "Out of
credits" bubble at the foot of the transcript is the status (parts 04 and 02). Down stays red while out of credits when
the break is something besides the credits (`Supervisor::shownActivity`, `src/server/supervisor.cpp:580-593`). Lost
stays Lost. When credits come back, or the person switches to an account with credits, the bar returns to the server's
state: the working strip or the grey cell ("go to a blue prompt (knight rider)", 2026-12-01).

`cursorFill` has a breathing red for CreditsCheck (from the Down lightness less 0.20 and chroma less 0.06, up to the
Down colour; `src/view.cpp:767-773`), but the bar never draws it, and the session menu draws it only at full breath.

### A prompt just sent: working from the press

When the person sends a prompt and the server still reports the AI idle, the window shows Busy from the press until the
server's state holds the prompt (`cursorShown`, `src/frame_host.cpp:1044-1054`; AGENTS.md:196). It only ever moves the
server's Idle to Busy; nothing pressed ever shows grey ahead of the server (`PressedIsNeverGrey` in
`models/PressedLook.tla`). A stop shows as the server says.

### Loading a new session (Command-N)

In v1.0.19 Command-N sends the create and the tab keeps showing the session it showed, and that session's cursor, until
a state holds the new one (`view->newSession`, `src/frame_host.cpp:1919-1935`); then the new session's own state shows
(Busy while its driver starts). Merged after v1.0.19 (#996): from the press until the server answers the create, the
cursor and the session menu's light for it show working. See "Merged, not yet live" and Disagreements.

### A broken session

In v1.0.19 the server shows a session that broke (driver failed, turn ended in an error) as Busy while it owes an
automatic recovery (backoffs of 5, 30 and 120 seconds), and red only after three recoveries in ten minutes
(`Supervisor::activity`, `src/server/supervisor.cpp:555-557`). Merged after v1.0.19 (#987): red in the step it breaks,
and through the recovery. See "Merged, not yet live" and Disagreements.

### State colour values

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.cursor_down_lightness` | `0.62` | config.json | configurable: `ui_style.cursor_down_lightness` |
| `ui_style.cursor_down_chroma` | `0.21` | config.json | configurable: `ui_style.cursor_down_chroma` |
| `ui_style.cursor_down_hue` | `27` | config.json | configurable: `ui_style.cursor_down_hue` |
| `ui_style.cursor_glow_radius` | `6` | config.json | configurable: `ui_style.cursor_glow_radius` (0 to 64) |
| `ui_style.cursor_glow_strength` | `0.5` | config.json | configurable: `ui_style.cursor_glow_strength` (0 to 1) |
| `transcript_style.scanner_ink` | unset (falls back to `tab_style.selected_fill`) | src/window_app.h:230 | configurable: `transcript_style.scanner_ink` (`#RRGGBB`) |
| `const:src/cursor.h:36:kLostOutlinePoints` | `1.5f` | src/cursor.h:36 | not yet configurable (C++ at src/cursor.h:36) |
| `const:src/view.cpp:770:CreditsCheck dim lightness` | `s.cursor_down_lightness - 0.20f` | src/view.cpp:770 | not yet configurable (drawn nowhere at full range) |
| `const:src/view.cpp:771:CreditsCheck dim chroma` | `std::max(0.f, s.cursor_down_chroma - 0.06f)` | src/view.cpp:771 | not yet configurable (drawn nowhere at full range) |
| `const:src/sync/client.h:29:kQuietMs` | `6000` | src/sync/client.h:29 | not yet configurable (C++ at src/sync/client.h:29) |

## The sweep

### Lamp count, the limit, and "+N"

The strip shows one lamp per active agent, up to a limit set by the room: at most half the lamps that would fit across
the prompt's width, plus one (`src/view.cpp:5559-5563`):

```
room  = window width * prompt_style.width / 100 - left edge inset - ui_style.bubble_padding_x * k
pitch = (cell width + transcript_style.scanner_gap) * k + 1
lamps = min(count, max(1, floor(room / pitch)) / 2 + 1)        (integer division)
```

With the shipped values a lamp's pitch is about 22.5 points. At the default 1000-point window that is 21 lamps; at
400 points, 8; at the 100-point minimum width, 1. When more agents work than lamps show, a caption `+N` (N the agents
not shown) follows the last lamp, in the Meta text role and status tone (part 03), top-aligned with the lamps
(`src/view.cpp:5632`). The caption shows only while working.

Newest ruling (Glenn, 2026-12-05 (live)): "there is no need to limit the knight rider bar like this" / "Unless you are
truly at the right of the screen, then you do :)". The bar is to use the full width of the room, and `+N` shows only
when the lamps reach the right edge. v1.0.19 still halves the room (`/ 2 + 1`, `src/view.cpp:5563`): see
Disagreements. The fix is in progress.

Newest ruling on the caption, Glenn, 2026-12-05 (live): "You can keep the number bubble at the end, but don't do +5, we can't count that many, just put the total # in there". The end caption is to show the total number of active agents, not `+N`. v1.0.19
shows `+N` (`src/view.cpp:5632`): see Disagreements. The fix is in progress.

Gap between lamps: `transcript_style.scanner_gap`, 4.2 points before zoom (0.15 of the body size).

### The head: curve and motion

The head's place over one cycle of `transcript_style.scanner_seconds` (1.5 s) is the curve
`transcript_style.scanner_curve`, 0 the first lamp and 1 the last, scaled to the lamps the cycle crosses
(`ScannerSweep::head`, `src/scanner_glow.h:102-106`). The shipped curve, supplied by `window.star`, is
`[[0, 0], [0.5, 1], [1, 0]]`: left to right in 0.75 s, right to left in 0.75 s, once per cycle.

Between keyframes the head moves as `transcript_style.scanner_motion` says (`motionStep`, `src/scanner_glow.h:50-52`):

- `"ease"` (shipped): a half cosine, `(1 - cos(pi t)) / 2`. The head is fastest in the middle and slows to a stop at
  each end, then turns. There is no hold at either end: the curve has no repeated value, so the turn is instantaneous
  at zero speed. This is the "no pause" sweep; a pause at the ends is a curve with repeated values, for example
  `[[0, 0], [0.1, 0], [0.5, 1], [0.6, 1], [1, 0]]` (`docs/policy.md:1317-1318`).
- `"linear"`: constant speed, reversing at once at an end. Refused by the owner as the default (2026-11-30).

Any other motion name is refused by the window's validator (`src/window_app.cpp:383-384`). A curve must have 2 to 64
`[time, value]` pairs, times rising from exactly 0 to exactly 1, values 0 to 1 (`readCurve`, `src/window_app.cpp:293-309`).

### The light on each lamp

Each lamp takes a Gaussian of the head: `exp(-0.5 * (distance / scanner_spread)^2)`, distance in lamps
(`src/scanner_glow.h:112-115`). With `ui_style.scanner_spread` 0.55 the head's own lamp is at 1, its neighbours at
about 0.19 and the next at about 0.001: a narrow light.

### Afterglow (decay)

Every lamp the head lit keeps that light and lets it die away, to 1/e in `ui_style.scanner_decay_seconds` (0.35 s
shipped). A lamp's light is the largest of the head's light on it now and, for each moment of the past, the head's
light then times `e^(-age / decay)` (`ScannerSweep::lights`, `src/scanner_glow.h:109-135`). The past is walked in 1/120 s
steps; within a step the head moves along a straight segment, and each lamp takes the light of the segment's nearest
point, so a fast head leaves no gaps. The walk stops where the glow falls below half an 8-bit level,
`decay * ln(510)` seconds back (about 2.18 s), or at the sweep's start. So the head drags a tail of cooling lamps
behind it, and the tail flips side when the head turns.

### One lamp: the pulse in place

A strip of one lamp does not sweep. Its light is `lerp(scanner_pulse_floor, 1, curve(phase))` over the same cycle and
curve (`PipPulse::light`, `src/scanner_glow.h:228-231`; `src/view.cpp:5611-5613`): with the shipped values it breathes
from 0.12 to full and back every 1.5 s, easing at both ends. The prompt's orange caret is the same pulse half a cycle
later, on the same clock, so when the blue pip is bright the caret is dim (`PipPulse::opposite`,
`src/scanner_glow.h:235`; part 05).

### Pips come and go whole

When the count of agents changes while the AI works, the change waits `transcript_style.scanner_count_hold` (0.25 s):
a count that changes and comes back inside the hold changes nothing on screen, so no lamp flickers in for a few frames
(`ScannerCount`, `src/scanner_glow.h:146-170`). Starting to work shows the count at once, with no hold. A change that
holds adds or removes lamps at the strip's right end; the other lamps keep their places, size, spacing and light, the
head keeps its place and timing, and nothing tweens. The cycle under way finishes over the lamps it began with; past a
removed last lamp the head goes on unseen. The next cycle crosses the lamps there are (`spanFromNextCycle`,
`ScannerSweep::span`, `src/scanner_glow.h:66-99`; `src/view.cpp:5564-5568`).

### The clock, per AI, across tabs

The sweep is a function of the time since that AI began working, kept per AI (`View::scanners`, `src/view.h:783-797`),
never of when its tab was last shown. Tabs not showing are followed every frame for when their AI starts and stops
(`src/view.cpp:5427-5454`). A tab shown again draws its strip settled (spread out while working, one cell when not)
with the light where it would be had it never been left. A new nudge restarts the clock (below).

### Sweep values

| key | value | source | configurable |
|---|---|---|---|
| `window.star:_transcript_style["scanner_curve"]` | `[[0, 0], [0.5, 1], [1, 0]]` | window.star:47 | configurable: `transcript_style.scanner_curve` (2 to 64 points) |
| `window.star:_transcript_style["scanner_motion"]` | `"ease"` | window.star:51 | configurable: `transcript_style.scanner_motion` (`"ease"` or `"linear"`) |
| `transcript_style.scanner_seconds` | `1.5f` | src/window_app.h:236 | configurable: `transcript_style.scanner_seconds` (0.4 to 10) |
| `transcript_style.scanner_gap` | `0.15f * style::kU` (4.2) | src/window_app.h:235 | configurable: `transcript_style.scanner_gap` (0 to 128) |
| `transcript_style.scanner_pulse_floor` | `0.12f` | src/window_app.h:236 | configurable: `transcript_style.scanner_pulse_floor` (0 to 1) |
| `transcript_style.scanner_count_hold` | `0.25` | config.json | configurable: `transcript_style.scanner_count_hold` (0 to 3) |
| `ui_style.scanner_spread` | `0.55` | config.json | configurable: `ui_style.scanner_spread` (at least 0.01) |
| `ui_style.scanner_decay_seconds` | `0.35` | config.json | configurable: `ui_style.scanner_decay_seconds` (0 to 3; 0 leaves no tail) |
| `const:src/scanner_glow.h:119:afterglow step` | `1.0 / 120` | src/scanner_glow.h:119 | not yet configurable (C++ at src/scanner_glow.h:119) |
| `const:src/scanner_glow.h:121:afterglow horizon` | `decay * std::log(2.0 * 255)` | src/scanner_glow.h:121 | not yet configurable (C++ at src/scanner_glow.h:121) |
| `const:src/scanner_glow.h:51:ease` | `(1 - std::cos(3.141592653589793 * t)) / 2` | src/scanner_glow.h:51 | not yet configurable (the choice of motion is; its shape is C++) |
| `const:src/view.cpp:5563:lamps max` | `... / 2 + 1`, pitch `(cellWidth + settings.scannerGap) * k() + 1` | src/view.cpp:5561-5563 | not yet configurable (C++ at src/view.cpp:5561) |
| `const:src/view.cpp:5632:overflow caption` | `"+" + std::to_string(count - lamps)` | src/view.cpp:5632 | not yet configurable (C++ at src/view.cpp:5632) |

The C++ struct defaults in `src/scanner_glow.h` (`ScannerSweep::seconds` 1.5, `spread` 0.55, `decay` 0.7,
`PipPulse::floor` 0.12) are never used by the window: `src/view.cpp:5569-5570` and `:5965-5967` build both from the
settings. See Disagreements for `decay`.

## The lamp: incandescent glow and bloom

Each lamp is drawn as an incandescent bulb (`scannerLamp`, `src/view.cpp:809-823`; `lampGlow`, `:853-863`;
`glowShadows`, `:1305-1311`). For a lamp at light `l` (0 to 1):

1. **Brightness.** In linear light the lamp is the ink times `gain = lerp(scanner_dim_gain, peak, l^2)`. The square
   makes a lamp the head leaves fall fast and then linger dim, as a bulb cools. An unlit lamp while working is the ink
   at `scanner_dim_gain` (0.09): the dark housing.
2. **White core.** The lamp's fill (its core) is the ink moved toward white by `scanner_core * l^3` (0.7 at the head),
   then times the gain. The cube makes the white go first as the lamp cools.
3. **Rim.** Where the core is whiter than the body, an inset shadow in the body colour (the ink at the gain, no white)
   is drawn inside the lamp's edge: blur 0.55 of the cell's width, spread 0.06 of it. So a hot lamp reads as a white
   filament in a blue glass.
4. **Glow.** Two outer box shadows in the body colour: a tight halo, blur `0.45 * reach` at `0.7 * strength` alpha,
   and a wide bloom, blur `1.1 * reach` at `0.55 * strength` alpha. While working, `strength = scanner_glow_strength *
   l^2` and `reach = scanner_glow_radius * k`; an unlit lamp has none. As the strip settles to grey, both move linearly
   with activity to `cursor_glow_strength` and `cursor_glow_radius`. The strength is quantised to 1/64.
5. **Stacking.** A brighter lamp's glow lies over its dimmer neighbour: each lamp's stacking level is its 8-bit light
   divided by 32 (`level >> 5`, `src/view.cpp:5630`).
6. **HDR peak.** `peak = clamp(display headroom, 1, transcript_style.scanner_peak)`, quantised to 1/64
   (`src/view.cpp:5546`, `:5617`). On a display with extended range the head reaches 3 times SDR white; on an SDR
   display the peak is 1.

The light level is quantised to 8 bits and the activity to 8 bits, so the renderer's style records stay bounded.
All colour mixing is in linear light, encoded back to sRGB (`src/view.cpp:815-820`).

The glow is box shadows: it takes no room and moves no edge. The state cursor's grey and red cells and the caret glow
the same way in their own colour; the Lost outline has none (AGENTS.md:198).

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.scanner_peak` | `3` | src/window_app.h:236 | configurable: `transcript_style.scanner_peak` (1 to 8) |
| `ui_style.scanner_dim_gain` | `0.09` | config.json | configurable: `ui_style.scanner_dim_gain` |
| `ui_style.scanner_core` | `0.7` | config.json | configurable: `ui_style.scanner_core` (0 to 1) |
| `ui_style.scanner_glow_radius` | `9` | config.json | configurable: `ui_style.scanner_glow_radius` (0 to 64) |
| `ui_style.scanner_glow_strength` | `0.75` | config.json | configurable: `ui_style.scanner_glow_strength` (0 to 1) |
| `const:src/view.cpp:859:rim` | `.blur = cell * 0.55f, .spread = cell * 0.06f`, inset | src/view.cpp:859 | not yet configurable (C++ at src/view.cpp:859) |
| `const:src/view.cpp:1308:halo` | `.blur = reach * 0.45f`, alpha `alpha * 0.7` | src/view.cpp:1308 | not yet configurable (C++ at src/view.cpp:1308) |
| `const:src/view.cpp:1309:bloom` | `.blur = reach * 1.1f`, alpha `alpha * 0.55` | src/view.cpp:1309 | not yet configurable (C++ at src/view.cpp:1309) |
| `const:src/view.cpp:1306:glow quantum` | `std::round(... * 64) / 64` | src/view.cpp:1306 | not yet configurable (C++ at src/view.cpp:1306) |
| `const:src/view.cpp:813:brightness curve` | `light * light` | src/view.cpp:813 | not yet configurable (C++ at src/view.cpp:813) |
| `const:src/view.cpp:814:core curve` | `light * light * light` | src/view.cpp:814 | not yet configurable (C++ at src/view.cpp:814) |
| `const:src/view.cpp:5630:stack level` | `level >> 5` | src/view.cpp:5630 | not yet configurable (C++ at src/view.cpp:5630) |

## Transitions

There are no tweens between looks except these, all on the working strip's own row.

- **Stopped to working** (Grey or a fresh tab to Pulse). The clock starts (`started`), the count shows at once, the
  colour is lit at once (activity 1), and the strip spreads out of the one cell: every lamp starts on the first lamp's
  place and the spacing grows toward its full pitch with time constant `transcript_style.scanner_ease` (1/30 s),
  snapping when within 0.008 (`src/view.cpp:5489-5504`). So the row unfolds in about a tenth of a second while the head
  starts from the left.
- **Working to stopped.** The sweep freezes where it was (its clock stops at the moment the server said stopped). The
  row stays spread for `transcript_style.scanner_pause` (0.1 s), then folds back into the first cell with the same time
  constant. Meanwhile the colour fades linearly from lit to the prompt's grey over `transcript_style.scanner_fade`
  (0.17 s), and the glow moves from the scanner's to the cursor's (`src/view.cpp:5499-5506`, `:5575`). Once folded the
  count is one: the grey cell.
- **Count change while working.** Whole lamps at the end, after the count hold; no tween.
- **Into Lost.** At once: one hollow cell, nothing carried over. **Out of Lost** starts afresh, as from stopped.
- **Into or out of Red, None.** At once. Red is a separate block 14 points under the text; the strip is not drawn
  under it.
- **Tab change.** No transition: a tab shown again draws its strip settled, at its own clock.

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.scanner_ease` | `1.f / 30` | src/window_app.h:234 | configurable: `transcript_style.scanner_ease` (0.005 to 2) |
| `transcript_style.scanner_pause` | `0.1f` | src/window_app.h:234 | configurable: `transcript_style.scanner_pause` (0 to 3) |
| `transcript_style.scanner_fade` | `0.17f` | src/window_app.h:234 | configurable: `transcript_style.scanner_fade` (0.005 to 3) |
| `const:src/view.cpp:5504:spread snap` | `0.008f` | src/view.cpp:5504 | not yet configurable (C++ at src/view.cpp:5504) |

## The nudge

### What triggers it

The client policy (`window.star` `prompt_key`, `window.star:1138-1160`) plans a `nudge` for these presses in an AI
tab's prompt (the LOCKED table, AGENTS.md:150-164; part 05 owns the keys):

| Press | Prompt | Held bubble | AI (server's state) | Plan | Pokes the AI |
|---|---|---|---|---|---|
| Enter | empty | none | working, sent and unread | nudge, take_queue | yes: one `TakeQueue` action |
| Enter | empty | none | working, nothing unread | nudge | no |
| Enter | empty | none | idle, down, anything not working | nudge | no |
| Command-Enter | empty | none | any | nudge | no |
| Command-Enter | any | yes | working | nudge, interrupt, release | yes: the send, then a `TakeQueue` |
| Command-Enter | any | yes | not working | nudge, release | yes: the send only |
| Command-Shift-Enter | any | any | working | nudge, interrupt, release | yes: the send, then a `TakeQueue` |
| Command-Shift-Enter | any | any | not working | nudge, release | yes: the send only |

"Working" here is Busy, Working or CreditsCheck as the server reports it (`src/view.cpp:5766-5769`). Off macOS,
Command is Alt (part 10). On the press the window plays `sounds.nudge` and calls `nudgeScanner`, which records the
moment of the nudge for the tab's strip (`src/view.cpp:5776-5784`; `src/view.h:799-804`). A tab with no strip yet has
nothing to flash.

### What it looks like

From the press, on the working strip (`ScannerNudge`, `src/scanner_glow.h:181-207`; `nudgedLights`, `:211-216`;
`src/view.cpp:5551-5555`, `:5615`):

1. **Flash.** Every lamp lights to `transcript_style.scanner_nudge_peak` (1: the head's full light, white core, full
   bloom, HDR peak) at once.
2. **Fade.** The light falls as `peak * (1 - t / scanner_nudge_seconds)^2`: fast at first, settling gently, to dark at
   0.3 s.
3. **Dark.** Every lamp stays at its dark housing level for `scanner_nudge_dark_seconds` (0.055 s). No sweep lamp is
   lit from the press to the restart.
4. **Restart.** The sweep starts again from the left lamp, moving right, exactly as if the AI had begun working then,
   with no afterglow from before (the recorded spans are cleared). So the vanilla sweep restarts 0.355 s after the
   press, after the 220 ms nudge chime has ended.

A second nudge during the sequence starts it afresh. Holding Enter nudges once: key repeats are dropped
(`uiKey`, `src/view.cpp:1234-1240`). The caret's out-of-phase pulse follows the restarted clock
(`scannerClock`, `src/view.cpp:5972-5977`).

```
  t = 0           [@] [@] [@] [@] [@]     every lamp at full light
  t = 0.15 s      [o] [o] [o] [o] [o]     a quarter of the light left
  t = 0.30-0.355  [.] [.] [.] [.] [.]     dark housing
  t = 0.355 s     [@] [.] [.] [.] [.]     the sweep from the left, moving right
```

On a stopped AI (the grey cell) a cosmetic nudge records the moment, but the settled grey cell draws every light as
the prompt's grey (activity 0), so nothing on the bar changes: the person gets the chime only (see Disagreements). A
full send to a stopped AI does flash: its send shows the AI at work from the press (the pressed look), so the strip is
lit while the flash runs. On a red cell, the Lost outline, or no cursor, a nudge draws nothing.

### The values

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.scanner_nudge_peak` | `1` | config.json | configurable: `transcript_style.scanner_nudge_peak` (0 to 1) |
| `transcript_style.scanner_nudge_seconds` | `0.3` | config.json | configurable: `transcript_style.scanner_nudge_seconds` (0.05 to 2) |
| `transcript_style.scanner_nudge_dark_seconds` | `0.055` | config.json | configurable: `transcript_style.scanner_nudge_dark_seconds` (0 to 2) |
| `const:src/scanner_glow.h:191:fade curve` | `rest * rest`, `rest = 1 - since / seconds` | src/scanner_glow.h:189-191 | not yet configurable (C++ at src/scanner_glow.h:189) |

The shipped policy supplies 0.3 and 0.055 (config.json; the C++ fallback in `src/window_app.h:239` agrees). The
defaults written in `ScannerNudge` (1.2 and 0.22, `src/scanner_glow.h:183-184`) are never used: the window builds the
struct from the settings (`scannerNudge`, `src/view.cpp:5981-5985`). They are the values before the owner's
2026-12-02 "25% of current time" (Disagreements).

## Feedback without poking

The design intent, in plain words: every press gets its answer on screen and in the speaker on the press itself, and
the AI is disturbed only when the press carries something the AI needs to read. The window can repeat its answer as
often as the person presses; the server sees a message only when there is work in it, and decides again itself.

How the code holds to it:

1. **The answer is local and first.** The nudge's sound and flash, the send blip and the hold sound are played in the
   press handler, before any action goes to the server and never on the server's echo (`src/view.cpp:5776-5784`,
   `:5895-5897`, `:5918-5924`; AGENTS.md:185). The server's echo of a send is silent, and the prompt a take merges
   makes no second blip (`blipped_`, `takes_`, `src/frame_host.cpp:1909-1916`).
2. **The cosmetic nudge sends nothing.** A plan of `nudge` alone (empty Enter with nothing sent and unread, or with the
   AI not working; Command-Enter on an empty prompt with nothing held) plays the chime and the flash, clears a
   whitespace-only draft, and sends no action (`src/view.cpp:5776-5784`; `window.star:1138-1143`). Pressed every second,
   it is a chime and a flash every second and nothing else.
3. **The real nudge pokes once.** With prompts sent and unread, the empty Enter adds a `TakeQueue` action
   (`view->takeQueue`, `src/frame_host.cpp:1905-1917`). The server decides again: it hands the AI the queued prompts as
   one message only while a turn is open and something is queued, and otherwise does nothing
   (`Hub::takeQueueAction`, `src/sync/hub.cpp:368-380`). To every shipped harness the message is written into the
   running turn, which the AI reads at its next tool boundary; nothing is stopped and no sub-agent ends (AGENTS.md:192).
   A second Enter before the window hears that the queue emptied sends a second `TakeQueue`, which finds nothing and
   reaches no AI.
4. **The keys read the server, not the look.** Whether the AI "works" for the keys is the server's state
   (`View::serverCursor`, `src/view.cpp:5764-5766`), never the pressed look. A press that only made the bar look busy
   can never turn the next empty Enter into an interrupt.
5. **One press, one action.** Key repeats of Enter, Command-Enter and Command-Shift-Enter are dropped
   (`src/view.cpp:6638-6642`): holding the key nudges or sends once.
6. **The pressed look.** A sent prompt shows the AI at work on the press, over the server's idle only, until the
   server's state holds it (`cursorShown`, `src/frame_host.cpp:1044-1054`). This is a look; it sends nothing more.
7. **No phantom pips.** A count of agents that changes and comes back within `scanner_count_hold` moves nothing.
8. **Stops are never filtered.** Command-Escape always sends a stop, and a stop that finds nothing running is dropped
   by the server, so pressing it repeatedly is safe (AGENTS.md:190-191; part 10).

When the AI is poked (a message reaches the server that can reach the AI): a send or queue (a typed prompt, a held
bubble released), the take of the queue (the real nudge, the full sends while working), a stop, a slash command the
server runs. When only the bar and the speaker move: the cosmetic nudge, the hold of text into the bubble, the pressed
look, key repeats.

There is no time-based debounce on presses in v1.0.19; the coalescing is the dropped key repeat, the server's own
decision on each take, and the count hold on the agents shown.

## Reduced motion and idle animation

The bar animates only while `idleAnimation` allows (`src/view.cpp:1272-1277`): `transcript_style.idle_animations`,
the system's Reduce Motion off, and the battery rule (`transcript_style.battery_animation_idle_seconds`; part 08 owns
these keys). When it may not:

- The head stands still at the curve's quarter cycle: with the shipped curve and ease, the middle of the strip
  (`(lamps - 1) * curve(0.25)`, `src/view.cpp:5557`, `:5574`). No afterglow.
- A single lamp is held fully lit.
- No spread animation (the row snaps open and shut), no pause, no colour fade (activity goes to 0 at once).
- No nudge flash or dark: the nudge only restarts the clock, which a still head does not show
  (`scannerNudge(reduced)`, `src/view.cpp:5981-5985`). The chime still plays.
- The grey, red and outline cells are still anyway.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:5557:reduced phase` | `0.25` | src/view.cpp:5557 | not yet configurable (C++ at src/view.cpp:5557) |

## Many agents, narrow windows, platforms

- **Many agents.** In v1.0.19, at most half the lamps that fit, plus one (the full width is ruled and in progress; see "Lamp count"); the rest are counted in the `+N` caption. The strip never
  wraps. The limit also bounds layout work for large fleets.
- **Narrow windows.** The room follows `prompt_style.width`; on a tablet (idiom `"pad"`) the prompt is the window less
  `ui_style.tablet_edge` a side (part 05), so the room shrinks with it. The minimum is one lamp, plus the caption.
- **Zoom.** Every length scales with k; the lamp limit is recomputed from the zoomed pitch.
- **Platforms.** The same code draws the bar on macOS, Linux, Windows, iOS and Android; there is no `#if` in it. The HDR
  peak applies where the display reports headroom above 1 (see Undetermined).

## Session lights in menus

In the session menu under an AI's tab (part 07 owns the menu, its rows and keys), each row starts with a round light
for that session's state: a circle `round(0.5 em)` of the tab label's role across, `round(0.5 em)` before the label,
radius half its size (`sessionDropMenu`, `src/view.cpp:7243-7291`). The row of the session the tab shows takes the
tab's own cursor (so a prompt just sent shows working at once); other rows take the server's state for their session
(`view->sessionList`, `src/frame_host.cpp:1480-1495`). The lights are steady; they do not pulse.

| State | Light colour | Approximate sRGB |
|---|---|---|
| Idle, None (including idle out of credits) | `tab_style.ink` (part 03) | grey |
| Busy | `ui_style.cursor_busy_bright_*` | `#8ddcff`, light blue |
| Working | `ui_style.cursor_working_*` | `#f8962d`, orange |
| Down | `ui_style.cursor_down_*` | `#ea3d38`, red |
| CreditsCheck | `ui_style.cursor_down_*` (full breath) | `#ea3d38`, red |
| Lost | `ui_style.cursor_lost_*` | `#4d4d4d`, dark grey |

The light draws `cursorFill` at `kBreathLevels - 1`, the top of the breath, so for Busy only the `bright` colour shows.

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.cursor_busy_bright_lightness` | `0.86` | config.json | configurable: `ui_style.cursor_busy_bright_lightness` |
| `ui_style.cursor_busy_bright_chroma` | `0.1` | config.json | configurable: `ui_style.cursor_busy_bright_chroma` |
| `ui_style.cursor_busy_bright_hue` | `235` | config.json | configurable: `ui_style.cursor_busy_bright_hue` |
| `ui_style.cursor_busy_dim_lightness` | `0.66` | config.json | configurable: `ui_style.cursor_busy_dim_lightness` (draws nothing in vanilla) |
| `ui_style.cursor_busy_dim_chroma` | `0.1` | config.json | configurable: `ui_style.cursor_busy_dim_chroma` (draws nothing in vanilla) |
| `ui_style.cursor_busy_dim_hue` | `235` | config.json | configurable: `ui_style.cursor_busy_dim_hue` (draws nothing in vanilla) |
| `ui_style.cursor_working_lightness` | `0.76` | config.json | configurable: `ui_style.cursor_working_lightness` |
| `ui_style.cursor_working_chroma` | `0.16` | config.json | configurable: `ui_style.cursor_working_chroma` |
| `ui_style.cursor_working_hue` | `62` | config.json | configurable: `ui_style.cursor_working_hue` |
| `ui_style.cursor_idle_lightness` | `0.5` | config.json | configurable: `ui_style.cursor_idle_lightness` (draws nothing in vanilla) |
| `ui_style.cursor_idle_chroma` | `0.15` | config.json | configurable: `ui_style.cursor_idle_chroma` (draws nothing in vanilla) |
| `ui_style.cursor_idle_hue` | `262` | config.json | configurable: `ui_style.cursor_idle_hue` (draws nothing in vanilla) |
| `ui_style.cursor_lost_lightness` | `0.42` | config.json | configurable: `ui_style.cursor_lost_lightness` |
| `ui_style.cursor_lost_chroma` | `0` | config.json | configurable: `ui_style.cursor_lost_chroma` |
| `ui_style.cursor_lost_hue` | `0` | config.json | configurable: `ui_style.cursor_lost_hue` |
| `const:src/cursor.h:40:kBreathLevels` | `32` | src/cursor.h:40 | not yet configurable (C++ at src/cursor.h:40) |
| `const:src/view.cpp:7244:session light size` | `std::round(0.5f * em)` | src/view.cpp:7244 | not yet configurable (C++ at src/view.cpp:7244) |
| `const:src/view.cpp:7245:session light column` | `light + std::round(0.5f * em)` | src/view.cpp:7245 | not yet configurable (C++ at src/view.cpp:7245) |

### Keys that draw nothing in vanilla

`cursor_idle_*` (a dark blue, about `#305eb7`) is drawn nowhere: the idle cell is `prompt_style.fill` and the idle
session light is `tab_style.ink`. `cursor_busy_dim_*` is drawn nowhere: the strip uses `scanner_ink`, and the session
light uses only the top of the breath. The breathing CreditsCheck red is drawn nowhere at less than full breath. On
the bar itself the colour of Busy and Working is `scanner_ink` (or `tab_style.selected_fill`), not `cursor_busy_*` or
`cursor_working_*`; those colour only the session lights.

### How the values reach the window

`window.star` passes `ui_style` through as config.json has it (`window.star:906`). Its C++ fallbacks are generated from
config.json at build time (`cmake/ui_defaults.cmake` writes `nexus_ui_defaults.inc`, included by `src/ui_settings.h:14-16`),
so they cannot differ; the window refuses a `scanner_spread` below 0.01, a `scanner_decay_seconds` above 3, a glow
radius above 64 and a glow strength or `scanner_core` above 1 (`src/window_app.cpp:832-834`). `transcript_style` goes
through `_transcript_style` (`window.star:44-57`, `:918`), which adds `scanner_curve` and `scanner_motion`; the window
reads it with the ranges in the tables (`src/window_app.cpp:560-576`), and a key the policy leaves out keeps the C++
default in `src/window_app.h:230-240`. In vanilla, config.json supplies `scanner_nudge_*` and `scanner_count_hold`;
`scanner_seconds`, `scanner_peak`, `scanner_pulse_floor`, `scanner_gap`, `scanner_pause`, `scanner_ease`,
`scanner_fade` and `scanner_ink` come from the C++ defaults. Every key in this part is configurable by a person's
client layer or a fork (part 01).

## Keys

The bar is display only. It takes no focus, no pointer and no key; nothing on it is clickable. The keys that change
what it shows:

| Key (macOS; off macOS Command is Alt) | Effect on the bar | Owner of the key |
|---|---|---|
| Enter on an empty prompt, nothing held | the nudge (cosmetic, or real with something unread) | part 05, `ui_keys.submit` |
| Command-Enter | the nudge with a full send, or the cosmetic nudge on nothing; a plain send shows working at once | part 05, `ui_keys.queue` |
| Command-Shift-Enter | the force full send: the nudge, working at once | part 05, `ui_keys.force_send` |
| Enter with text | holds it; no change to the bar | part 05 |
| Command-Escape | a stop; the bar turns grey when the server says stopped | part 10 |
| Command-N | a new session; see "Loading a new session" | part 10 |
| The session menu's keys | show another session, and its state on the bar | part 07 |

No element or action of the bar lacks a keyboard path.

## Disagreements

1. The idle cosmetic nudge has no knight rider: the LOCKED table (AGENTS.md:157-158, 162, Glenn 2026-12-02/03) gives an
   empty Enter on an idle AI and Command-Enter on nothing "nudge sound + knight rider"; in v1.0.19 the settled grey
   cell draws every light at activity 0 as `prompt_style.fill` (`src/view.cpp:816`, `:5575`), so only the chime
   shows. Read from the code; not observed in a running window.
2. Session light for Working is orange: AGENTS.md:338 (2026-12-04 rule) "blue at work, grey stopped, red down"; code
   colours Working with `cursor_working_*`, oklch(0.76 0.16 62), about `#f8962d` (`src/view.cpp:7288-7289`,
   `:763`), and the comment at `src/view.cpp:7226` also says "blue at work". Lost is a fourth colour (`cursor_lost_*`).
3. Broken session not red at once in v1.0.19: owner 2026-11-29 "if the session is broken, just make the cursor red. the
   end." vs `Supervisor::activity` showing Busy while a recovery is owed (`src/server/supervisor.cpp:555-557`).
   Fixed by #987, merged after v1.0.19.
4. Command-N not shown as active in v1.0.19: owner 2026-12-04 "always go to activity of the AI in the knight rider pip
   while you are loading that AI in the new session" vs `cursorShown` (`src/frame_host.cpp:1044-1054`) with no pending
   case. Fixed by #996, merged after v1.0.19.
5. Nudge timing copies: `ScannerNudge::seconds` 1.2 and `dark` 0.22 (`src/scanner_glow.h:183-184`) vs
   `transcript_style.scanner_nudge_seconds` 0.3 and `scanner_nudge_dark_seconds` 0.055 (config.json:283-284, and
   `src/window_app.h:239`). The shipped policy supplies 0.3 and 0.055.
6. Nudge dark comment: `src/window_app.h:237-238` says the dark "is the nudge sound's length: sounds.nudge duration_ms,
   220 ms shipped", and `src/scanner_glow.h:176` calls it "the nudge sound's length"; the shipped dark is 0.055 s
   (55 ms), and the sound (`sounds.nudge.duration_ms`, part 09) ends within the fade plus dark (0.355 s).
7. Afterglow copies: `ScannerSweep::decay` 0.7 (`src/scanner_glow.h:85`) vs `ui_style.scanner_decay_seconds` 0.35
   (config.json:408). The shipped policy supplies 0.35.
8. `src/cursor.h:15` says Idle is "steady dark blue"; the idle cell is drawn in `prompt_style.fill` (grey), as
   AGENTS.md:196 says ("one prompt-gray cell").
9. `src/scanner_glow.h:224` names the pulse floor "ui_style scanner_pulse_floor"; the key is
   `transcript_style.scanner_pulse_floor` (`src/window_app.cpp:571`).
10. `docs/policy.md:1165-1166` says "A take-queue (an empty Enter with prompts queued) is a send and does not flash"
   and `:1156` that the sweep holds "briefly at each end"; the code flashes on the take (`window.star:1142`,
   `src/view.cpp:5776-5784`) and the shipped curve has no hold. AGENTS.md:192 (2026-12-02) agrees with the code.
11. Lamp limit: v1.0.19 shows at most half the lamps that fit, plus one (`/ 2 + 1`, `src/view.cpp:5559-5563`), and
   counts the rest in `+N`, against Glenn, 2026-12-05 (live): "there is no need to limit the knight rider bar like
   this" / "Unless you are truly at the right of the screen, then you do :)". The ruling: the full width, `+N` only at
   the right edge. Fix in progress.
12. Bubbles beside a long bar: v1.0.19 keeps the person's bubbles beside the bar however far it reaches (`src/view.cpp:5518-5545`), against Glenn, 2026-12-05 (live): "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that." The ruling: above the bar once it passes 50% of the row (configurable). Fix in progress.
13. Count caption: v1.0.19 shows `+N`, the agents not drawn (`src/view.cpp:5628-5632`), against Glenn, 2026-12-05 (live): "You can keep the number bubble at the end, but don't do +5, we can't count that many, just put the total # in there". The ruling: the
   caption shows the total of active agents. Fix in progress.

## Merged, not yet live

- In progress (not merged): the end caption shows the total number of active agents instead of `+N` (Glenn, 2026-12-05 (live): "You can keep the number bubble at the end, but don't do +5, we can't count that many, just put the total # in there".)
- In progress (not merged): The person's bubbles that share the bar's row stay beside it until the bar passes 50% of the row (a configurable share), then move to the line above the bar. v1.0.19 does not do this: the bubbles always stand beside the bar, whatever its length. (Glenn, 2026-12-05 (live): "I guess, maybe if you go past 50% then we need to put the human bubbles above it? That's OK when you do that.")
- #987 (server, merged after v1.0.19): a broken session shows Down in the step it breaks and while its recovery is owed;
  the work the recovery starts shows Busy; a recovery still owed once the break is mended shows Busy
  (`Supervisor::activity`, `BrokenNeverBusy` in `models/Supervisor.tla`). Needs a new server.
- #996 (window, merged after v1.0.19): from the Command-N press until the window hears the server's answer to the
  create, the tab's cursor and the session menu's light for it show working (Busy), whatever the session shown before
  is doing; once the server makes the session its own state shows, and the sweep is not restarted; a refused create
  ends it (`FrameHost::cursorShown`, `Mirror::pending`; `PendingIsActive` in `models/PressedLook.tla`). C++ change:
  not live until a new client build.
- In progress (not merged): the bar uses the full width of the room and shows `+N` only at the right edge (Glenn,
  2026-12-05 (live)); removes the `/ 2 + 1` limit at `src/view.cpp:5563`.
- No change after v1.0.19 to `src/scanner_glow.h`, `src/cursor.h`, `src/cursor.cpp`, the scanner code of `src/view.cpp`,
  or the `scanner_*` and `cursor_*` keys of config.json and window.star.

## Not yet configurable

1. Lost outline stroke, 1.5 pt (src/cursor.h:36)
2. Breath levels, 32 (src/cursor.h:40)
3. Which look each state has, and that CreditsCheck draws none (src/cursor.cpp:5-17)
4. Link quiet time before Lost, 6000 ms (src/sync/client.h:29)
5. CreditsCheck dim red offsets, -0.20 lightness, -0.06 chroma (src/view.cpp:770-771)
6. Glow room factor 1.5 (src/view.cpp:5525)
7. Lamp limit, half plus one, and the +1 in the pitch (src/view.cpp:5561-5563)
8. Overflow caption text and role (src/view.cpp:5632)
9. Afterglow step 1/120 s (src/scanner_glow.h:119)
10. Afterglow horizon, ln 510 (src/scanner_glow.h:121)
11. Ease shape, half cosine (src/scanner_glow.h:51)
12. Head Gaussian shape (src/scanner_glow.h:112-115)
13. Brightness curve, light squared (src/view.cpp:813)
14. Core curve, light cubed (src/view.cpp:814)
15. Rim blur 0.55 and spread 0.06 of the cell (src/view.cpp:859)
16. Halo blur 0.45 and alpha 0.7 (src/view.cpp:1308)
17. Bloom blur 1.1 and alpha 0.55 (src/view.cpp:1309)
18. Glow and HDR peak quantum 1/64 (src/view.cpp:1306, :5617)
19. Glow stacking level, light / 32 (src/view.cpp:5630)
20. Spread snap 0.008 (src/view.cpp:5504)
21. Nudge fade shape, squared (src/scanner_glow.h:189-191)
22. Reduced-motion head phase 0.25 (src/view.cpp:5557)
23. Red cell's place by `cursor_gap` rather than the strip's row (src/view.cpp:497-503)
24. Session light size and column, 0.5 em each (src/view.cpp:7244-7245)
25. Session light uses the top breath level only (src/view.cpp:7289)
26. Pressed look: Busy from a send over the server's idle (src/frame_host.cpp:1044-1054)

## Undetermined

- Which platforms report display headroom above 1 (so draw the HDR peak): the value comes from Prax
  (`prUiDisplay(ui).headroom`); looked in `src/view.cpp:5546` and the platform files, not in Prax.
- How the box shadows render (Gaussian sigma per blur unit, whether shadows follow the rounded corners exactly): Prax
  internals; looked at `glowShadows`, `src/view.cpp:1305-1311`.
- Whether the idle cosmetic nudge shows anything in a running window: read from the code only (Disagreement 1); no
  window was started.
- The exact colour of the `+N` caption: the Meta role and status tone resolve in the theme (part 03); looked at
  `src/view.cpp:5632`.
