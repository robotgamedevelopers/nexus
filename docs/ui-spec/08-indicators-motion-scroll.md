# 08 Indicators, motion and scroll

Line numbers: v1.0.19. Every `src/...`, `policy/...` and `config.json` line cited here is in the v1.0.19 tree (commit
8ed00239); `config.json` means `policy/rules/config.json`. A change merged after v1.0.19 is cited with its PR and
named "Merged, not yet live".

This part describes vanilla nexus (the repository's shipped defaults, nothing of any person's customization) in four
areas:

- the indicators not owned elsewhere: the connecting pulse, glyph birth and the person flash;
- the overlay's show and hide, and the macOS transition activity around them;
- every way the window scrolls, how each one feels, and which keys scroll;
- the rules every animation in the window shares (reduced motion, idle animation, HDR peaks).

Tables use four columns: `| key | value | source | configurable |`. "configurable: yes" means the key can be set in
the policy (config.json, or a fork's override of it) and the window reads it live. "not yet configurable" means the
value is compiled in; the place is given, and the item is listed again at the end.

## Terms

- **Window**: the nexus client's one window. On macOS, Windows and Linux it is normally an **overlay**: a panel that
  covers the whole screen above other apps, shown and hidden by a system-wide hotkey (part 10 owns the hotkey).
- **Tab**: one page of the window (an AI's conversation, the Dashboard, a terminal). Part 03 owns the tab strip.
- **Transcript**: the scrolling column of an AI tab that holds the conversation. Part 04 owns its content.
- **Prompt**: the text field at the foot of an AI tab. Part 05 owns it.
- **Dashboard**: the sprint board's tab, a web page drawn by Prax's HTML view.
- **Prax**: the UI toolkit nexus is built on (layout, text, input, its own scroll containers). It is outside this
  repository; what it does is listed under Undetermined where this part depends on it.
- **k**: the text scale (the person's zoom, part 03 `ui_style.zoom_*`). Every length in points is multiplied by k.
- **Headroom**: how far above SDR white the display can show light (1 on an SDR display). Prax reports it per frame.
- **Peak**: a key that caps how bright, as a multiple of white, an HDR light may go.
- **Reduce Motion**: the operating system's accessibility setting that asks apps not to animate.
- **Logical px**: Prax's device-independent pixel (a point on Apple systems).

## What moved out of this part

The wave-1 draft of this file also held the prompt and the working indicator. They now live in two parts; this part
names their keys only.

- The prompt box, its caret, Markdown as typed, the pending (held) bubble, its dashed outline and its text pulse, and the
  prompt pulse that `prompt_style.caret_seconds`, `caret_hold`, `caret_bottom_hold`, `caret_fall_ratio`, `caret_peak`
  and `ui_style.caret_floor` drive: part 05 (`prompt_style.*`, `transcript_style.pending_*`,
  `ui_style.pending_dash_*`, `ui_style.caret_floor`).
- The scanner under the last text (the "Knight Rider" bar), the state cursor, the pips (one lamp per active agent),
  the nudge, the glow and bloom, the afterglow, and the session lights' colours: part 06
  (`transcript_style.scanner_*`, `ui_style.scanner_*`, `ui_style.cursor_*`).
- The modal outline's breath (`transcript_style.modal_pulse_slowdown`): part 07.
- The selected tab's highlight pulse and flash (`transcript_style.highlight_*`, `ui_style.highlight_*`,
  `transcript_style.flash_seconds`): part 03.

## Rules every animation shares

### Reduced motion and idle animation

Every pulse and sweep in the window asks one question each frame: may it animate? (`idleAnimation`,
`src/view.cpp:1272-1277`.) It may when all three hold:

1. `transcript_style.idle_animations` is true;
2. the system's Reduce Motion is off;
3. the machine is not saving power, or `transcript_style.battery_animation_idle_seconds` is 0, or the person's last
   input came less than that many seconds ago.

"Saving power" means the system's low power mode is on or the machine runs on battery (`src/main.cpp:743`, `:1091`).
Vanilla never stops animating for power, since the idle seconds are 0.

When animation may not run, each pulse holds its lit level and nothing moves: the connecting line stands at full light,
and parts 05, 06 and 07 say how their own lights hold. Glyph birth and the person flash ignore the idle rule and read
only Reduce Motion (`src/view.cpp:2915`, `:2942`, `:5001`, `:5934`).

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.idle_animations` | `true` | config.json:337 | yes |
| `transcript_style.battery_animation_idle_seconds` | `0` | config.json:338 | yes (0 to 3600, `src/window_app.cpp:535`) |

The C++ fallbacks (`src/window_app.h:172-173`) equal these.

### HDR peaks

Some lights in nexus are drawn brighter than white on a display with headroom. Every such light uses the same rule:
its gain is `clamp(headroom, 1, <peak key>)`, so on an SDR display the gain is 1 and the extra light is not drawn.
Gains are rounded to steps of 1/64 or 1/128, so the number of distinct paint styles the renderer keeps stays small
(`src/view.cpp:2921`, `:5008`). The peaks of this part are `transcript_style.glyph_peak` and
`transcript_style.person_flash_peak`; both are 1 in vanilla, so neither light is drawn.

## Indicators

### The connecting pulse

What it is: while the window has no link to its server yet, it says so in one line of text that breathes. The text is
`ui_text.connecting_label` (part 02). It exists so the person sees at once that the window is waiting for the server,
not broken or empty.

When it shows: whenever the link's phase is Connecting (`src/frame_host.cpp:764`; a window starts Connecting,
`src/frame_host.cpp:1703`). It stands in one of three places, chosen by the panels the policy lays out
(`window.star:722-738`):

- on an AI tab whose prompt is not open: in the foot of the window, where the prompt would be (the Status panel,
  `src/view.cpp:8789-8792`);
- with no tab yet: under the empty transcript, in the same foot;
- on the Dashboard tab when the board has no page: as a whole-window line in the middle (`src/view.cpp:2405-2407`).

What it looks like: centred text in the Title role, at `ui_style.connecting_text_size` (part 03), line height
`ui_style.display_line_height` (part 03), ink `ui_colors.connecting_ink` (part 03) (`connectingMessage`,
`src/view.cpp:6006-6022`). It has no box and no shape, so it has no corners.

How it moves: its ink is multiplied each frame by the prompt pulse's gain at full amplitude
(`promptPulseGain(true, 1)`, `src/view.cpp:5947-5961`). So it breathes from `ui_style.caret_floor` of full light up to
full light (and on an HDR display up to `prompt_style.caret_peak`) and back, once each `prompt_style.caret_seconds`,
on the curve part 05 describes. Under reduced motion it stands at full light.

Keys: none. It is a status display; it takes no focus and no input. What closes it: the link leaving Connecting
(connected, or failed, when the link's own status line takes its place, part 02).

Edge cases: a very narrow window wraps the line (the kit's labels wrap); a long fork wording wraps the same way.

### Glyph birth

What it is: a way to make an AI's reply visibly arrive. New reply text, as it streams in, is drawn brighter than
white on an HDR display and fades to its normal ink, so the newest words glow for a moment (`lightNewText`,
`glyphLight`, `src/view.cpp:2911-2955`).

In vanilla it is off: `transcript_style.glyph_peak` is 1, so no gain above white is ever drawn, and `lightNewText`
returns at once (`src/view.cpp:2942-2943`). The owner's rule, AGENTS.md "How nexus behaves": "New AI reply text has no
HDR flash by default (`transcript_style.glyph_peak = 1`)."

How it works when a customization raises the peak:

1. Each packet of new reply text is cut into at most 16 runs, never splitting a grapheme (`src/view.cpp:2945-2948`).
2. A run is born `ui_style.glyph_birth_spacing` seconds per byte after the packet's start, but never later than
   `transcript_style.glyph_stagger` after it, so a packet's text lights left to right quickly
   (`src/view.cpp:2950-2951`).
3. From its birth, a run's gain is `1 + (peak - 1) * t^2`, where `t` falls from 1 to 0 over
   `transcript_style.glyph_seconds`, and peak is `clamp(headroom, 1, glyph_peak)`; it is rounded to 1/128
   (`src/view.cpp:2917-2921`). The fade is fast at first and slows into the normal ink.
4. A run older than `glyph_seconds` is dropped (`expire`, `src/view.cpp:2957-2961`).

It never runs on an SDR display or with Reduce Motion. Quoted text inside a reply is not lit (`src/view.cpp:4821`).
Keys: none; it is display only.

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.glyph_peak` | `1` | config.json:246 | yes (1 to 8, `src/window_app.cpp:555`) |
| `transcript_style.glyph_seconds` | `0.133333` | config.json:247 | yes (0.05 to 3, `src/window_app.cpp:556`) |
| `transcript_style.glyph_stagger` | `0.018333` | config.json:248 | yes (0 to 0.3, `src/window_app.cpp:554`) |
| `ui_style.glyph_birth_spacing` | `0.008` | config.json:426 | yes |
| `const:src/view.cpp:2945:runs per packet` | `(end - start + 15) / 16` (at most 16 runs) | src/view.cpp:2945 | not yet configurable |

### The person flash

What it is: when the person sends a message, their bubble can flash brighter than white on an HDR display and fade,
so the eye sees the send land. In vanilla it is off: `transcript_style.person_flash_peak` is 1.

How it works when a customization raises the peak (`src/view.cpp:4999-5010`):

- A flash is recorded only when `person_flash_peak` is above 1 and Reduce Motion is off, at the press, for a plain
  send of text that does not start with `/` (not a queue, not a command), and for a held bubble sent with
  Command-Enter (`src/view.cpp:5901-5904`, `:5932-5935`).
- The bubble's text gain is `1 + (peak - 1) * r^2`, `r` falling from 1 to 0 over
  `transcript_style.person_flash_seconds`, peak `clamp(headroom, 1, person_flash_peak)`, rounded to 1/128.
- The flash is found by the tab, the transcript's generation and the text, so it lights only the bubble that was sent.

The bubble's shape and colours are part 04's (after sending) and part 05's (while sending). Keys: the send keys of part
05; the flash itself takes no input.

| key | value | source | configurable |
|---|---|---|---|
| `transcript_style.person_flash_peak` | `1` | config.json:278 | yes (1 to 8, `src/window_app.cpp:558`) |
| `transcript_style.person_flash_seconds` | `0.15` | config.json:279 | yes (0.05 to 3, `src/window_app.cpp:559`) |

## The overlay's show and hide

### What the person sees in v1.0.19

The overlay appears and disappears at once. There is no zoom and no fade in v1.0.19 on any platform.

Show (the hotkey, a notification click, a restart, launch where the rules show it; `carryOut`,
`src/main.cpp:314-381`, and `trace`, `src/main.cpp:1262-1285`):

1. The window is given the whole screen.
2. If it was hidden, it is ordered onto the screen at opacity 0 ("veiled"), and nexus asks for an unpaced frame
   (`src/main.cpp:363-372`). On the Dashboard the board's page is prepared first and the reveal waits for it.
3. When nexus's own current frame has been drawn on it, opacity jumps to 1 in that frame, the window takes the
   keyboard, and the open cue `sounds.open` plays (part 09) (`src/main.cpp:1268-1279`). So the person never sees a
   stale or blank frame; the cost is about one frame of delay.
4. Half a second later nexus checks the window really has the keyboard (`kKeyCheckSeconds`, `src/main.cpp:293`;
   part 10).

Hide (the hotkey again, Escape, losing the keyboard, the app switcher and the rest; part 10): if the window was
visible, the close cue `sounds.close` plays, the window is ordered out at once, and on macOS and Windows the keyboard
goes back to the app the person was in (`src/main.cpp:323-348`).

A press of the hotkey while a show is still veiled hides it (`src/main.cpp:1157`).

On macOS AppKit's own panel animation is turned off (`window.animationBehavior = NSWindowAnimationBehaviorNone`,
`src/platform_mac.mm:448`), so nothing grows or fades.

Keys: the overlay hotkey (part 10). Every show and hide has a keyboard path.

### The owner's ruling

AGENTS.md (on main, added by #996), "Launch and the overlay", LOCKED: "The hotkey's toggle zooms and fades, on macOS
(Glenn, 2026-12-04: "Hey, you used to have a really cool sort of zoom in thing you did on toggle", "with the system
hotkey. that is suspiciously not here, as well as the quick fade in.", "get it back, and lock that in. we don't lose
that. disappointed.")." And: "A fix for something else never removes the toggle's zoom and fade, or changes its look:
that is the owner's to change".

v1.0.19 does not zoom or fade (see Disagreements).

### Merged, not yet live: the hotkey zoom and fade (#996, 21ec30c5, 2026-12-05)

#996 adds the zoom and fade. It is C++ (`src/toggle_motion.h`, `src/toggle_motion.cpp`, `src/main.cpp`,
`src/platform_mac.mm` `scaleOverlay`), so it needs a new build; it cannot arrive by client hot reload. On origin/main:

- Only the person's system hotkey animates, on macOS. Launch, a restart, a notification and every other show or hide
  (Escape, Command-Q, a lost keyboard, the app switcher, a launcher, the key check, the lock, shutdown) stay at once.
- Show: the window is veiled at alpha 0 at the zoom's start size until nexus's own frame is drawn, as in v1.0.19. Then
  alpha rises from 0 to 1 and the scale from `ui_style.overlay_scale_from` to 1, about the window's centre, over
  `ui_style.overlay_show_seconds`, on the ease `1 - (1 - p)^3` (fast at first, settling). Its clock starts at the
  press, counting at most one 60 Hz frame (`kLead`) before the first frame, so the first frame is already part way in.
  It ends exactly at alpha 1, scale 1.
- Hide: alpha falls to 0 and the scale to `overlay_scale_from` over `ui_style.overlay_hide_seconds`, same ease. The
  keyboard goes back at once; the window passes clicks and counts as hidden while it fades; it is ordered out in the
  frame the fade ends.
- Scale is always `scale_from + (1 - scale_from) * alpha`, so a press during a hide's fade zooms back in from where it
  is (and plays `sounds.open`), and a hide during a show continues from where it is.
- 0 seconds makes that direction instant. A timing change waits for the next toggle.
- If the window server's transform cannot be set, the toggle fades without the zoom and says so once on stderr.
- The window refuses show or hide seconds above 1 and a scale outside 0.5 to 1 (`src/window_app.cpp:954-955` on main).
- Windows and Linux stay instant (roadmap `overlay-toggle-zoom-windows`, `overlay-toggle-zoom-linux`).

| key | value (origin/main) | source (origin/main) | configurable |
|---|---|---|---|
| `ui_style.overlay_show_seconds` | `0.12` | config.json:510 | yes, once live (0 to 1) |
| `ui_style.overlay_hide_seconds` | `0.12` | config.json:511 | yes, once live (0 to 1) |
| `ui_style.overlay_scale_from` | `0.98` | config.json:512 | yes, once live (0.5 to 1) |
| `const:src/toggle_motion.h:93:kLead` | `1.0 / 60.0` | src/toggle_motion.h:93 (main) | not yet configurable |
| `const:src/toggle_motion.cpp:27:toggleEase` | `1 - q * q * q`, `q = 1 - p` | src/toggle_motion.cpp:27-30 (main) | not yet configurable |

Shape during the zoom: the panel is scaled as a whole; what its outer corners look like while it is smaller than the
screen is listed under Undetermined.

### macOS transition activity

What it is: on macOS, each show or hide that changes whether the window is visible asks the system to keep nexus at
full speed while the window server orders the panel in or out, so the change does not stutter on a busy or
power-saving machine (`prioritizeOverlayTransition`, `src/platform_mac.mm:258-270`, called at `src/main.cpp:322`).

It begins a user-interactive process activity (idle system sleep still allowed) and ends it after the longer of
0.35 s and AppKit's current animation duration. It runs only while `ui_flags.foreground_priority` is true (part 10;
true in vanilla). The person sees and hears nothing of it. No other platform has it.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/platform_mac.mm:265:transition activity floor` | `0.35` | src/platform_mac.mm:265 | not yet configurable |

### Per platform

| Platform | Show and hide in v1.0.19 | After #996 | Transition activity |
|---|---|---|---|
| macOS | at once, veiled until nexus's frame | hotkey: zoom and fade; others at once | yes |
| Windows | at once, veiled until nexus's frame | unchanged | no |
| Linux | at once (fullscreen or layer surface), veiled | unchanged | no |
| iOS, iPadOS, Android | no overlay; the app is the window | unchanged | no |

## Scrolling

### How scrolling feels

nexus scrolls in four different ways, by surface.

- The **transcript** moves at once. A key jumps a page or to an end in one frame; the wheel and trackpad move it as
  Prax's scroll container moves it. It shows no scrollbar. It starts at the newest entry and stays there as the AI
  writes; scrolled up, it holds still while new text arrives below. Each AI tab remembers where it was.
- The **help sheet** moves at once too, a line or a page per key, like reading a page in Safari.
- The **Dashboard** glides, as Safari does on macOS: a key or a wheel notch coasts the page to its target and eases to
  rest; a held arrow runs at a steady speed; a key at an end bounces past it and springs back on a rubber band; a
  finger drags it 1:1 and lets it coast.
- On the **phone**, the list of AIs follows the finger as an iPhone list does: drag, fling, rubber band, spring back.

On every touch screen a finger's drag scrolls and never selects text (AGENTS.md "Phones and tablets", owner,
2026-12-03: "the touch and drag in the output window is scroll oK?", "not select.").

### The transcript

Layout. The transcript is a vertical scroll container that fills the room between the tab strip and the prompt. It
scrolls up and down only (`overflowX` hidden), and draws no scrollbar (`kNoScrollbars`, `src/view.cpp:246-248`,
`:330-347`); the wheel, the keys and the trackpad still scroll it.

Stays at the newest entry. Seen fresh, a transcript shows its end. While the view is at its end, it follows the end
as entries arrive and as the AI's reply grows (`prUiFollowEnd`, `src/view.cpp:5198-5199`; scroll anchoring off at the
end, `src/view.cpp:344-347`). "At the end" means the scroll offset is at the bottom of its range.

Scrolled up holds still. When the person has scrolled up, the view does not move as text arrives: scroll anchoring
keeps the entries in sight where they are (`overflowAnchor` Auto, `src/view.cpp:347`).

Goes to the end when the person acts. The view jumps to the newest entry:

- when the person presses a prompt key (Enter, Command-Enter and the other sending keys of part 05) with text in the
  prompt or a held bubble (`promptKey`, `src/view.cpp:5737-5739`, then `src/view.cpp:5197-5205`);
- when text was cut to fit the prompt, so the line saying so is in sight (`cutFollow`, `src/view.cpp:9059`).

Each AI keeps its place. Switching tabs saves the AI's scroll: an AI that showed its end (or was never shown) comes
back at its end, following new text; one scrolled up comes back at the same offset from the top, where the same
entries show, since entries only arrive at the end (`keepScroll`, `leaveTranscript`, `src/view.cpp:2270-2298`).

Hide mode keeps the reader's place. When hide mode changes (Command-H, part 10), every AI's transcript scrolled up
stands again on the entry that was at its top, as far into it as it was; where that entry is now hidden, on the
next one that shows; with none after it, at the end (`src/view.cpp:2300-2320`, `:5240-5270`).

Keys that scroll the transcript (bound by part 10, `transcript_scroll_keys`; only on an AI tab with the prompt open,
`window.star:1015-1020`; an open account picker's own keys win):

- page up and page down move by `ui_style.scroll_page_fraction` of the visible height, clamped to the range;
- top and bottom go to the oldest and newest entry.

Each is at once, with no glide (`WindowCommand::ScrollTranscript`, `src/view.cpp:7867-7881`). With the vanilla 0.9,
a page keeps a tenth of the view in sight across the jump.

Wheel and trackpad: Prax's scroll container moves the content; nexus sets no values for it (Undetermined). A finger's
drag on iOS comes from UIKit's pan as Scroll events; on Android from `TouchPan` (below). In both the content follows
the finger 1:1 and coasts after the lift.

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.scroll_page_fraction` | `0.9` | config.json:417 | yes |
| `const:src/view.cpp:248:kNoScrollbars` | `PrLayoutScrollbarWidth_None` | src/view.cpp:248 | not yet configurable |

### Reveal: bringing something into view

"Reveal" is nexus scrolling a container so a chosen thing is in sight. Every reveal in nexus is instant
(`PrUiScrollBehavior_Instant`); none glides.

- **Output selection** (part 10's keys that step through the transcript's blocks): when the selected block is out of
  sight, the transcript scrolls so the top of its entry (or, in a long entry, of the piece holding the block) is at
  the top of the view, below the column's inset; then the block itself is revealed (`src/view.cpp:5272-5292`,
  `:5368-5372`).
- **Find** (part 07's find bar): when the current match's item lies outside the view, the transcript scrolls so that
  item's top stands a third of the view below the top, leaving context above; then the match's own line is revealed
  (`src/view.cpp:5294-5325`, `:4013-4015`).
- **A picker row**: the account selector's lit row is revealed as the person steps to it (`src/view.cpp:1926`).
- **The selected tab**: where the tab strip overflows, the selected tab is revealed when it changes or the strip's
  width changes (`src/view.cpp:2183-2189`).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:5321:find reveal fraction` | `top - viewport / 3` | src/view.cpp:5321 | not yet configurable |

### The help sheet

The help sheet (part 07 owns its look) scrolls inside its card when it is taller than the window allows. It is fully
modal: only Escape closes it; every other key and click only scrolls it (`helpInput`, `src/view.cpp:9644-9684`).

- Up and Down move one help line (a line of its text plus the row gap).
- Page Up, Page Down, Space and Shift-Space move a page: the view's height less one line, so one line of the old page
  stays in sight, as Safari does.
- Home, End, Command-Up and Command-Down go to the ends.
- A wheel or trackpad moves it by its pixels; a wheel notch counts as one help line.

All of these are at once, clamped to the range (`scrollHelp`, `src/view.cpp:9627-9641`). Before the sheet has a
layout, the page is `ui_style.scroll_page_fraction` of the window's height. The sheet opens at its top
(`src/view.cpp:9552`).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:9653:help page step` | `std::max(line, portExtent.y - line)` | src/view.cpp:9653 | not yet configurable |

### The Dashboard glide (`ui_scroll`)

The `ui_scroll` keys tune the Dashboard alone (`GlideScroller`, `src/scroll_glide.h`, `src/scroll_glide.cpp`; the
board takes the policy's values every frame, `src/view.cpp:8948`, `src/board.cpp:370-377`, `:581`). Prax's HTML view
would scroll keys and notches smoothly by itself, but with none of the motion below, so nexus asks the view where a key
or notch would go and then moves the page there itself (`PraxBoard::scrollEvent`, `src/board.cpp:1192-1235`).

The owner's ruling, AGENTS.md "Scrolling (like Safari on macOS)" (2026-11-10, Command keys updated 2026-12-02 and by
#996): "Up and Down scroll for as long as the key is held, driven by key-down and key-up, never by key repeat. A tap
moves one line." "Each glide has momentum and eases to rest. A key at an end bounces past it and springs back,
rubber-banded on Apple's curve." "A click or a trackpad scroll stops a glide where the page is."

How it moves, as the person feels it:

- **Coast** (a key, a wheel notch, a held key let go): the page heads for its target with a speed proportional to the
  distance left, so it starts fast and eases to rest: `y(t) = T + (y0 - T) e^(-kt)`, where the speed kept each
  millisecond is `ui_scroll.coast_decay_per_ms`. Keys and notches in the same direction add up: each new target is
  measured from the last target, not from where the page shows.
- **Hold** (Up or Down held): for `ui_scroll.hold_tap_seconds` the target is one line on; after that it runs at
  `ui_scroll.hold_pixels_per_second` and the page follows it as a coast does. Released within the tap time, the page
  comes to rest exactly one line on. Released later, it coasts on to rest from the speed it had. The system's key
  repeats are dropped (`src/scroll_glide.cpp:177-195`).
- **Bump** (a key or notch at an end): the page aims `ui_scroll.bump_pixels` past the end, then springs back.
- **Spring** (past an end): a critically damped spring of rate `ui_scroll.spring_omega` pulls the page back to the end,
  never crossing inside: `e(t) = (e0 + (v0 + w e0) t) e^(-wt)`.
- **Rubber band**: past an end the page is drawn moved `(1 - 1 / (x c / d + 1)) d`, Apple's curve, where `x` is how far
  past it is, `d` the view's height and `c` is `ui_scroll.rubber_band_coefficient`. The further past, the less it
  gives.
- **Rest**: a coast or a spring is at rest within `ui_scroll.settle_pixels` of its target and slower than
  `ui_scroll.settle_speed`, or after `ui_scroll.coast_max_seconds` (coast) or `ui_scroll.spring_max_seconds` (spring),
  when it snaps to its target (`src/scroll_glide.cpp:310-340`).
- **Interrupt**: a click, or a trackpad's pixel scroll, stops the motion where the page shows; a trackpad's own pixels
  and momentum then pass straight to the page (`src/board.cpp:1227-1232`).
- **Finger** (where touches pan): the finger catches the page where it shows, the page follows it 1:1 (rubber-banded
  past an end), and after the lift the system's coast moves it; a lift past an end, or a coast that reaches one,
  springs back (`GlideScroller::pan`, `src/scroll_glide.cpp:249-306`).
- **Leaving**: when the page leaves the screen, a motion jumps to where it was going (`hide`,
  `src/scroll_glide.cpp:226-241`).

Keys that scroll the Dashboard (`keyDirection`, `src/board.cpp:1143-1154`): Up, Down (hold to run), Page Up,
Page Down, Space, Shift-Space, Home, End, and Command-Up / Command-Down to the ends (on Windows and Linux, where
Command is Alt, these reach the page as Home and End, `src/board.cpp:1176-1188`). A key held with Option does not
scroll. How far Page Up and Space go is Prax's view's choice (Undetermined).

| key | value | source | configurable |
|---|---|---|---|
| `ui_scroll.coast_decay_per_ms` | `0.99` | config.json:632 | yes (must be below 1, `src/window_app.cpp:821`) |
| `ui_scroll.hold_pixels_per_second` | `2000` | config.json:633 | yes |
| `ui_scroll.hold_tap_seconds` | `0.08` | config.json:634 | yes |
| `ui_scroll.spring_omega` | `16` | config.json:635 | yes |
| `ui_scroll.bump_pixels` | `24` | config.json:636 | yes |
| `ui_scroll.rubber_band_coefficient` | `0.55` | config.json:637 | yes |
| `ui_scroll.settle_pixels` | `0.5` | config.json:638 | yes |
| `ui_scroll.settle_speed` | `10` | config.json:639 | yes |
| `ui_scroll.coast_max_seconds` | `2` | config.json:640 | yes |
| `ui_scroll.spring_max_seconds` | `1` | config.json:641 | yes |

How these reach the window: `window.star:913` passes `ui_scroll` through as config.json has it; `src/window_app.cpp:718`
reads it. The C++ fallback `UiScroll{}` (`src/ui_settings.h:54-59`) is generated from config.json at build time
(`cmake/ui_defaults.cmake`), so it cannot differ from the shipped values. `src/scroll_glide.h:52-66` holds a third
copy of seven of these values as named constants; they agree today, and only `kSettlePixels` and `kSpringMaxSeconds`
are read (by the phone list, below).

With the vanilla values: a coast loses about 1% of its speed each millisecond (half-life about 69 ms); a tap moves
one line; a held arrow scrolls 2000 px/s after 80 ms; a bounce goes 24 px past an end.

### The phone's list of AIs (FingerScroll)

On a phone (iPhone, and Android at phone size), the window opens on a list of AIs (part 07 and `window.star:757-783`).
When the rows do not fit, the list scrolls under the finger as an iPhone list does (`FingerScroll`,
`src/finger_scroll.h`, `src/finger_scroll.cpp`; wired at `src/frame_host.cpp:2422-2464`, drawn at
`src/view.cpp:990-1020`):

- A press that moves less than `kSlopPixels` is a tap on the row under it. Past that it is a drag: the row's press is
  cancelled and the list follows the finger, rubber-banded past an end.
- Let go faster than `kFlingMinSpeed`, it flings on, keeping `kFlingDecayPerMs` of its speed each millisecond (the
  iPhone's normal deceleration), and stops below `kFlingMinSpeed`. The finger's speed is measured over its moves within
  `kVelocityWindow` before the lift.
- A fling that reaches an end, or a release past one, springs back to the end.
- A finger on a moving list catches it where it shows, and that press is no tap.
- When rows come and go, the list stays inside its new range.

The spring, rubber band and settle use the compiled `UiScroll{}` and `scroll_glide.h`'s `kSettlePixels` and
`kSpringMaxSeconds` (`src/finger_scroll.cpp:53-54`, `:194`), not the live `ui_scroll`: a customised `ui_scroll` does
not reach this list.

Keys: none. The list has no keyboard or wheel scroll (see Disagreements).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/finger_scroll.h:29:kSlopPixels` | `10` | src/finger_scroll.h:29 | not yet configurable |
| `const:src/finger_scroll.h:31:kFlingDecayPerMs` | `0.998` | src/finger_scroll.h:31 | not yet configurable |
| `const:src/finger_scroll.h:33:kFlingMinSpeed` | `50` | src/finger_scroll.h:33 | not yet configurable |
| `const:src/finger_scroll.h:35:kVelocityWindow` | `0.1` | src/finger_scroll.h:35 | not yet configurable |

### A finger's drag on Android (TouchPan)

Android gives a finger only as pointer events. `TouchPan` (`src/touch_pan.h`, `src/touch_pan.cpp`; used at
`src/main_android.cpp:664-669`) turns them into the same Scroll events Prax's UIKit backend makes on iOS, so one shared
code scrolls the transcript, the Dashboard, the pickers and help under a finger on both systems:

- **Track**: a finger down that has moved less than `kSlopPixels` passes as it came, so a tap is a tap and a double tap
  quotes.
- **Pan**: past the slop its pointer is cancelled and the content follows the finger 1:1.
- **Coast**: lifted at `kFlingMinSpeed` or faster, the content coasts on with `kFlingDecayPerMs` until slower than
  `kFlingMinSpeed`.
- A finger that comes down on a coast stops it and is no press.

It pans everywhere except while the phone's list of AIs shows (`View::touchPans`, `src/view.h:926`), which has its own
`FingerScroll`. It knows nothing of ends: what scrolls bands and springs at its own (the Dashboard's glide; the
transcript's Prax container). It uses the `finger_scroll.h` constants above.

### Tap slop

"Tap slop" is how far a press may move and still count as a tap. Past it, the press is a drag or a scroll.

- On a touch screen with no hardware keyboard, a tap outside the prompt's box ends editing and lowers the software
  keyboard (`FrameHost::watchTap`, `src/frame_host.cpp:2335-2366`). A press that moves more than `kTapSlop`, a cancel,
  a scroll or a gesture is not a tap. A tap on a tab does not end editing. With a hardware keyboard this never happens
  (desktop rules).
- A tap on the prompt that brings up the software keyboard uses its own copy, `PromptTap::kSlop`
  (`src/soft_keyboard.h:48`).
- The phone list and `TouchPan` use `kSlopPixels` (above).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/frame_host.cpp:2325:kTapSlop` | `10` | src/frame_host.cpp:2325 | not yet configurable |
| `const:src/soft_keyboard.h:48:PromptTap::kSlop` | `10` | src/soft_keyboard.h:48 | not yet configurable |

Merged, not yet live: on origin/main (after v1.0.19) a finger's tap outside a modal card does what Escape does, with a
third copy of `kTapSlop = 10` in `src/frame_host.cpp` (C++; needs a new build).

### Keys that scroll, by surface

The keys are bound and owned by part 10 (global and transcript keys) and part 07 (keys inside cards). This table says
only which surface each scroll key moves and how.

| Surface | Keys | Motion | Owner of the binding |
|---|---|---|---|
| Transcript | `transcript_scroll_keys` (page up, page down, top, bottom) | at once | part 10 |
| Transcript | output selection keys (reveal) | at once | part 10 |
| Transcript | find bar next and previous (reveal) | at once | part 07 |
| Help sheet | Up, Down, Page Up, Page Down, Space, Shift-Space, Home, End, Command-Up, Command-Down | at once | part 07 (fixed in C++, `src/view.cpp:9672-9678`) |
| Dashboard | Up, Down (held runs), Page Up, Page Down, Space, Shift-Space, Home, End, Command-Up, Command-Down | glide | Prax's HTML view, `src/board.cpp:1143-1154` |
| Tab strip | tab selection keys (reveal) | at once | part 10 |
| Account picker | Up, Down (reveal) | at once | part 07 |
| Phone list of AIs | none | finger only | none |
| Terminal | the terminal's own | part 10 | part 10 |

### Per platform

| Item | macOS | Linux | Windows | iOS / iPadOS | Android |
|---|---|---|---|---|---|
| Transcript wheel / trackpad | Prax | Prax | Prax | UIKit pan (finger), Prax (pointer) | `TouchPan` (finger) |
| Dashboard glide | yes | yes | yes | yes, finger pans | yes, finger pans |
| Command-Up/Down on the Dashboard | Command | reaches Prax as Home/End | reaches Prax as Home/End | Command | Command |
| Phone list `FingerScroll` | no | no | no | iPhone | phone size |
| Tap ends editing (`kTapSlop`) | no | no | no | without a hardware keyboard | without a hardware keyboard |

## Disagreements

- Overlay zoom and fade: the owner's LOCKED ruling (AGENTS.md "Launch and the overlay", Glenn, 2026-12-04: "get it
  back, and lock that in. we don't lose that.") vs v1.0.19, which shows and hides the overlay at once with AppKit's
  animation off (`src/platform_mac.mm:448`; opacity 0 to 1 in one step, `src/main.cpp:370`, `:1272`;
  ordered out at once, `src/main.cpp:337`). Merged in #996, not yet live.
- Glyph timing copies: `transcript_style.glyph_seconds` `0.133333` and `glyph_stagger` `0.018333` at config.json:247-248
  (the shipped policy supplies these) vs `glyphSeconds = 0.4f`, `glyphStagger = 0.055f` at `src/window_app.h:226`.
- Person flash copy: `transcript_style.person_flash_seconds` `0.15` at config.json:279 (the shipped policy supplies it)
  vs `personFlashSeconds = 0.45f` at `src/window_app.h:227`.
- Finger fling rest: the comment at `src/finger_scroll.h:11` says a fling "comes to rest when slower than ui_scroll's
  settle_speed" (10) vs the code, which stops it below `kFlingMinSpeed` (50) (`src/finger_scroll.cpp:185`).
- Keyboard first: the phone's list of AIs scrolls only under a finger; no key or wheel scrolls it
  (`src/frame_host.cpp:2422-2464`, `src/view.cpp:1004-1020`: its offset comes from `FingerScroll` alone and its viewport
  clips rather than scrolls, so revealing a focused row cannot move it).
- No square edges: this part draws no shapes of its own in v1.0.19 (the connecting line, glyph birth and the person
  flash are light on text). No square edge found here.

## Merged, not yet live

- #996 (21ec30c5): the hotkey zoom and fade, and `ui_style.overlay_show_seconds`, `overlay_hide_seconds`,
  `overlay_scale_from`. C++; needs a new build. See "Merged, not yet live: the hotkey zoom and fade".
- After v1.0.19 on origin/main: a finger's tap outside a modal card dismisses it as Escape, with its own `kTapSlop`.
  C++. See "Tap slop".
- No change after v1.0.19 to `src/scroll_glide.*`, `src/finger_scroll.*`, `src/touch_pan.*`, the `ui_scroll` values,
  the glyph or person flash keys, or the transcript's scroll code (checked with `git diff v1.0.19 origin/main`).

## Not yet configurable

| Item | file:line |
|---|---|
| Glyph birth's runs per packet (16) | src/view.cpp:2945 |
| HDR gain rounding steps (1/64, 1/128) | src/view.cpp:2921, :5008, :5960 |
| Glyph birth and person flash ignore `idle_animations` (Reduce Motion only) | src/view.cpp:2915, :2942, :5001 |
| Overlay show/hide is instant in v1.0.19 (no timing key) | src/main.cpp:370, :1272; src/platform_mac.mm:448 |
| Overlay veil (wait for nexus's frame before showing) | src/main.cpp:363-372 |
| Key check after a show (0.5 s) | src/main.cpp:293 |
| Transition activity floor (0.35 s) | src/platform_mac.mm:265 |
| Transition activity reason and options | src/platform_mac.mm:261-262 |
| Toggle ease and `kLead` (main only) | src/toggle_motion.cpp:27-30, src/toggle_motion.h:93 (origin/main) |
| No scrollbars on the transcript and help sheet | src/view.cpp:248 |
| Transcript key scroll is instant (no glide) | src/view.cpp:7867-7881 |
| Transcript follows its end when at the end; anchoring when scrolled up | src/view.cpp:344-347, :5198-5199 |
| Sending scrolls the transcript to its end | src/view.cpp:5737-5739 |
| Per-AI scroll memory on tab switch | src/view.cpp:2270-2298 |
| Hide mode's scroll anchor | src/view.cpp:2300-2320, :5240-5270 |
| Selection reveal places the entry at the view's top | src/view.cpp:5272-5292 |
| Find reveal at a third of the view | src/view.cpp:5321 |
| Every reveal is instant | src/view.cpp:1926, :2187, :4014, :5371 |
| Help sheet keys and page step (a page less a line) | src/view.cpp:9653, :9672-9678 |
| Help wheel notch = one help line | src/view.cpp:9682 |
| Dashboard scroll keys and Option exclusion | src/board.cpp:1143-1154 |
| Dashboard Command-Up/Down as Home/End on Windows and Linux | src/board.cpp:1176-1188 |
| Phone list `kSlopPixels`, `kFlingDecayPerMs`, `kFlingMinSpeed`, `kVelocityWindow` | src/finger_scroll.h:29-35 |
| Phone list spring, rubber band and settle ignore live `ui_scroll` | src/finger_scroll.cpp:53-54, :194 |
| `TouchPan` slop, decay and minimum speed | src/touch_pan.cpp:13, :101, :134, :153 |
| Tap slop (ends editing) | src/frame_host.cpp:2325 |
| Prompt tap slop | src/soft_keyboard.h:48 |
| Phone list has no keyboard or wheel scroll | src/frame_host.cpp:2422-2464 |

Count: 29 items.

## Undetermined

- How Prax's scroll container moves the transcript and help sheet for a wheel and a trackpad (line size, any smoothing,
  any rubber band at the ends): Prax is outside this repository. Looked at `src/view.cpp:246-248`, `:330-347`,
  `:9681-9684` and `prAppEventScrollPixels` call sites; nexus sets no values.
- UIKit's pan deceleration rate for the transcript on iOS, and whether the transcript bands past its ends under a
  finger: in Prax's UIKit backend (the fork branches named in `src/touch_pan.h:2-3`), not here.
- How far Prax's HTML view sends Page Up, Page Down and Space on the Dashboard (its `scrollByKey`), which the glide then
  moves to: named in `src/scroll_glide.h:1-4`, code outside this repository.
- `NSAnimationContext.currentContext.duration` at run time, which may lengthen the transition activity past 0.35 s
  (`src/platform_mac.mm:265`).
- The display's headroom on a given machine, which decides whether any HDR peak shows (`prUiDisplay(ui).headroom`,
  reported by Prax).
- How Reduce Motion is read on Linux and Windows (`prUiUserPreferences`, Prax).
- (origin/main) What the overlay's outer corners look like while #996 scales the full-screen panel below the screen's
  size: depends on the panel's backdrop and the window server's drawing (`scaleOverlay`, `src/platform_mac.mm` on
  main); the overlay window's shape is part 03's.
- Scope of AGENTS.md "Scrolling (like Safari on macOS)": it stands after "The sprint tab", and the code applies it to
  the Dashboard alone; whether the owner means the transcript to glide too is not said. Not listed as a Disagreement.
