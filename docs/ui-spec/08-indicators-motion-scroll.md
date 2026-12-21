# 8. Indicators, motion and scroll

This part covers the indicators no other part owns (the connecting pulse, glyph birth, the person flash), the
overlay's show and hide, every way the window scrolls, and the rules every animation shares. The prompt and its caret
are part 05's; the knight rider bar and the state cursor part 06's; the modal outline's breath part 07's; the selected
tab's pulse part 03's. Wheel, trackpad and touch handling inside the toolkit is 11.7, the Dashboard page's own keys
11.8, and what the display and system report 11.11.

## 8.1 Rules every animation shares

**May it animate.** Every pulse and sweep asks each frame whether animation may run. It may when all three hold:

1. `transcript_style.idle_animations` is true;
2. the system's Reduce Motion is off;
3. the machine is not saving power (low power mode, or on battery), or `battery_animation_idle_seconds` is 0, or the
   person's last input came less than that many seconds ago. Vanilla's 0 means power never stops animation.

When it may not, each pulse holds its lit level and nothing moves (suppressing animation holds a Busy/Working blue
state cursor lit and never converts it to Grey — see part 06, R239). Glyph birth and the person flash ignore the idle
rule and power, and read only Reduce Motion (fixed).

**Reduce Motion per platform** (11.11): macOS and iOS read the system's Reduce Motion setting; Windows treats it as on
when "Animation effects" is off; Linux and Android never read a setting, so it is always off there. Inside the
toolkit, the Dashboard page's key scrolls do not follow it (11.8); nexus's own glide (8.11) does not read it either.

**HDR peaks.** A light drawn brighter than white uses gain `clamp(headroom, 1, peak)`, so on an SDR display (and always
on Linux and Android, 11.11) the gain is 1 and nothing extra is drawn. Gains are rounded to steps of 1/64 or 1/128
(fixed) to keep the renderer's paint styles few.

| key | value |
|---|---|
| `transcript_style.idle_animations` | `true` |
| `transcript_style.battery_animation_idle_seconds` | `0` (0 to 3600) |

## 8.2 The connecting pulse

While the window has no link to its server (the link's phase is Connecting, as every window starts), it says so in
one breathing line, `ui_text.connecting_label` (part 02), so the person sees it is waiting, not broken. It stands:

- on an AI tab whose prompt is not open, and with no tab yet: in the window's foot, where the prompt would be;
- on the Dashboard with no page: centred in the whole window.

It is centred Title text at `ui_style.connecting_text_size`, line height `ui_style.display_line_height`, ink
`ui_colors.connecting_ink` (part 03), with no box. Its ink is multiplied each frame by the prompt pulse's gain at full
amplitude: it breathes from `ui_style.caret_floor` of full light up to full light (to `prompt_style.caret_peak` on an
HDR display) and back, once each `prompt_style.caret_seconds`, on part 05's curve. These `caret_*` keys time this line
and the prompt's selection fill, never the caret itself (the caret runs on the scanner clock, part 05). With animation
held it stands at full light. It takes no focus and no input; it goes when the link leaves Connecting. A narrow window
or a long wording wraps it.

## 8.3 Glyph birth

New reply text, as it streams in, can be drawn brighter than white and fade to its ink, so the newest words glow.
**It is off in vanilla**: `transcript_style.glyph_peak` is 1, so no gain above white exists and nothing runs. When a
customization raises the peak:

1. Each packet of new reply text is cut into at most 16 runs (fixed), never splitting a grapheme.
2. A run is born `ui_style.glyph_birth_spacing` seconds per byte after the packet's start, never later than
   `glyph_stagger` after it, so a packet lights left to right.
3. From birth its gain is `1 + (peak - 1) · t²`, `t` falling from 1 to 0 over `glyph_seconds`, rounded to 1/128; fast
   at first, slowing into the ink. Older runs are dropped.

It never runs on SDR or under Reduce Motion. Quoted text inside a reply is not lit.

| key | value |
|---|---|
| `transcript_style.glyph_peak` | `1` (1 to 8) |
| `transcript_style.glyph_seconds` | `0.133333` (0.05 to 3) |
| `transcript_style.glyph_stagger` | `0.018333` (0 to 0.3) |
| `ui_style.glyph_birth_spacing` | `0.008` |

## 8.4 The person flash

When the person sends, their bubble's text can flash brighter than white and fade, so the eye sees the send land.
**It is off in vanilla**: `transcript_style.person_flash_peak` is 1. With a higher peak and Reduce Motion off, a flash
is recorded at the press for a plain send of text not starting with `/` (not a queue, not a command), and for a held
bubble sent with Command-Enter (Build this: apply the same Reduce Motion and leading-`/` checks to held-bubble
release at `src/view.cpp:6155-6156`, which currently omits both). Gain `1 + (peak - 1) · r²`, `r` falling from 1 to 0 over `person_flash_seconds`,
rounded to 1/128. It is matched by tab, transcript generation and text, so only the sent bubble lights. The bubble's
shape is part 04's (sent) and 05's (sending).

| key | value |
|---|---|
| `transcript_style.person_flash_peak` | `1` (1 to 8) |
| `transcript_style.person_flash_seconds` | `0.15` (0.05 to 3) |

## 8.5 The overlay's show and hide

The person's system hotkey zooms and fades the overlay in and out on macOS; nothing else animates (R006, locked: no
fix for something else may remove or change it). It is nexus's own animation; the system's panel animation stays off.

**Show by the hotkey.** The window is given the whole screen and ordered on at alpha 0 ("veiled") at the zoom's start
size, and nexus asks for an unpaced frame (on the Dashboard, the page is prepared first). When nexus's own current
frame is drawn, alpha rises from 0 to 1 and the scale from `overlay_scale_from` to 1, about the window's centre, over
`overlay_show_seconds`, on the ease `1 − (1 − p)³` (fixed): quick at first, settling. Its clock starts at the press,
counting at most one 60 Hz frame (fixed) before the first frame, so the first frame is already part way in. It ends
exactly whole (alpha 1, scale 1). The window takes the keyboard and `sounds.open` plays (part 09). The person never
sees a stale or blank frame.

**Hide by the hotkey.** `sounds.close` plays, the keyboard goes back at once to the app the person was in, and alpha
falls to 0 and the scale to `overlay_scale_from` over `overlay_hide_seconds`, same ease. While it fades the window
passes clicks and counts as hidden; it is ordered out in the frame the fade ends, with no afterimage.

**Reversal.** Scale is always `scale_from + (1 − scale_from) · alpha`, so a press during a hide's fade zooms back in from
where it is (and plays `sounds.open`), and a hide during a show continues from where it is. 0 seconds makes a
direction instant. A timing change waits for the next toggle. If the window server's transform cannot be set, the
toggle fades without the zoom and says so once in the log. The window refuses seconds above 1 and a scale outside 0.5
to 1.

**Everything else is at once**, with the same veil until nexus's frame: launch (which shows nothing, R003), a restart,
a notification click, Escape, Command-Q, a lost keyboard, the app switcher, a launcher, the key check, the lock,
shutdown. Half a second after any show nexus checks it really has the keyboard (fixed; part 10). Windows and Linux
show and hide at once, veiled; iOS, iPadOS and Android have no overlay. Not determined: what the panel's outer corners
look like while it is smaller than the screen (window server drawing).

| key | value |
|---|---|
| `ui_style.overlay_show_seconds` | `0.12` (0 to 1) |
| `ui_style.overlay_hide_seconds` | `0.12` (0 to 1) |
| `ui_style.overlay_scale_from` | `0.98` (0.5 to 1) |

## 8.6 macOS transition activity

On macOS each show or hide that changes visibility asks the system to keep nexus at full speed while the panel is
ordered in or out, so it does not stutter on a busy or power-saving machine: a user-interactive activity (idle sleep
still allowed), ended after the longer of 0.35 s (fixed) and the system's current animation duration. It runs only
while `ui_flags.foreground_priority` is true (part 10; true in vanilla). It is invisible. Other platforms lack it.

## 8.7 How scrolling feels

- The **transcript** and the **help sheet** move at once for keys; wheel and trackpad move them as the toolkit does
  (11.7: smooth wheel lines, trackpad points at once, no rubber band).
- The **Dashboard** glides as Safari does on macOS: keys and notches coast and ease to rest, a held arrow runs, an end
  bounces and springs back, a finger drags 1:1 and coasts.
- The **phone's list of AIs** follows the finger as an iPhone list does.

On every touch screen a finger's drag scrolls and never selects; a double tap selects and quotes (R015). A terminal
scrolls by its own keys (part 10). Scroll key bindings belong to part 10 (window and transcript keys) and part 07
(keys inside cards); this part says only what each moves and how.

## 8.8 The transcript

A vertical scroll container between the tab strip and the prompt, vertical only, with no scrollbar (fixed); wheel,
keys and trackpad still scroll it.

- **Follows the end.** Shown fresh it shows its end, and while at the end (offset at the bottom of its range) it
  follows new entries and the growing reply. Scrolled up, it holds still: scroll anchoring keeps the entries in sight.
- **Goes to the end when the person acts**: a prompt key (part 05) with text or a held bubble, and when text was cut to
  fit the prompt (so the line saying so shows).
- **Each AI keeps its place** across tab switches: at the end (or never shown) comes back at the end, following;
  scrolled up comes back at the same offset from the top.
- **Hide mode keeps the reader's place** (Command-H, part 10): each scrolled-up transcript stands again on the entry
  at its top, as far into it; if that entry is now hidden, on the next shown one; with none, at the end. Single-entry non-tool item heights unmeasured in one mode are backfilled from heights measured in the other mode (adjusting for `kItemContinuesReply` gap differences when width matches within `1 px`) and `view.hiddenItems` clears with `view.items` on live `transcriptStyle` changes, keeping `0.00 px` movement across Command-H toggles when nothing visible changes (R258).
- **Keys** (`transcript_scroll_keys`, part 10; R167; only on an AI tab with the prompt open; an open account picker's
  keys win): page up/down move `scroll_page_fraction` of the visible height (vanilla 0.9 keeps a tenth in sight),
  clamped; top and bottom go to the oldest and newest entry. All at once.
- **Finger**: on iOS the toolkit's hidden pan (11.7); on Android `TouchPan` (8.13). Content follows 1:1 and coasts.

| key | value |
|---|---|
| `ui_style.scroll_page_fraction` | `0.9` |

## 8.9 Reveal

Bringing a thing into view is always instant (fixed), never a glide.

- **Output selection** (part 10): an out-of-sight block's entry (or, in a long entry, the piece holding it) is put at
  the view's top below the column inset, then the block revealed.
- **Find** (part 07): an out-of-view match's item is put a third of the view below the top (fixed), then its line
  revealed.
- **Account picker** row as it is stepped to; the **selected tab** when it changes or the strip's width changes.

## 8.10 The help sheet

When taller than the window allows, the help sheet (part 07) scrolls inside its card. Only Escape closes it; every
other key and click only scrolls it. Up and Down move one help line (text line plus row gap); Page Up, Page Down,
Space, Shift-Space a page, the view's height less one line (fixed), so one line stays in sight; Home, End,
Command-Up, Command-Down the ends; a wheel or trackpad by its pixels, a notch as one help line (fixed). All at once,
clamped. Before it has a layout a page is `scroll_page_fraction` of the window's height. It opens at its top.

## 8.11 The Dashboard glide (`ui_scroll`)

The toolkit's page view would scroll keys and notches itself, without this motion, so nexus asks it where a key or
notch would go (11.8) and moves the page there itself, reading `ui_scroll` live each frame.

- **Coast** (a key, a notch, a held key let go): `y(t) = T + (y0 − T)e^(−kt)`, keeping `coast_decay_per_ms` of its
  speed each millisecond: fast, easing to rest. Same-direction presses add: each target is measured from the last.
- **Hold** (Up or Down held, by key-down and key-up, never key repeat): for `hold_tap_seconds` the target is one line
  on; then it runs at `hold_pixels_per_second`. Released within the tap time it rests exactly one line on; later, it
  coasts on from its speed.
- **Bump**: a key or notch at an end aims `bump_pixels` past it, then springs back.
- **Spring**: critically damped, `e(t) = (e0 + (v0 + ωe0)t)e^(−ωt)`, ω = `spring_omega`, never crossing inside.
- **Rubber band**: past an end the page is drawn moved `(1 − 1/(xc/d + 1))d`, Apple's curve: `x` how far past, `d`
  the view's height, `c` = `rubber_band_coefficient`.
- **Rest**: within `settle_pixels` of target and slower than `settle_speed`, or after `coast_max_seconds` /
  `spring_max_seconds`, it snaps to target.
- **Interrupt**: a click or a trackpad pixel scroll stops it where it shows; the trackpad's pixels and momentum then
  pass straight to the page.
- **Finger**: catches the page where it shows, follows 1:1 (banded past an end), coasts after the lift; a lift past
  an end, or a coast reaching one, springs back.
- **Leaving**: when the page leaves the screen, a motion jumps to where it was going.

Keys: Up, Down (hold to run), Page Up, Page Down, Space, Shift-Space, Home, End, Command-Up/Down to the ends (fixed;
on Windows and Linux they reach the page as Home and End). Any key with Option does not scroll. With the vanilla
values a coast loses about 1% of its speed a millisecond (half-life about 69 ms) and a held arrow runs 2000 px/s
after 80 ms.

| key | value |
|---|---|
| `ui_scroll.coast_decay_per_ms` | `0.99` (below 1) |
| `ui_scroll.hold_pixels_per_second` | `2000` |
| `ui_scroll.hold_tap_seconds` | `0.08` |
| `ui_scroll.spring_omega` | `16` |
| `ui_scroll.bump_pixels` | `24` |
| `ui_scroll.rubber_band_coefficient` | `0.55` |
| `ui_scroll.settle_pixels` | `0.5` |
| `ui_scroll.settle_speed` | `10` |
| `ui_scroll.coast_max_seconds` | `2` |
| `ui_scroll.spring_max_seconds` | `1` |

## 8.12 The phone's list of AIs

On a phone (iPhone, Android at phone size) the window opens on a list of AIs (part 07). When the rows do not fit it
scrolls under the finger as an iPhone list:

- A vertical movement below `ui_scroll.touch_slop` (10 px by default) leaves the row pressed. At the threshold
  the drag cancels the press and the list follows the finger, rubber-banded past either end.
- Release at or above `ui_scroll.fling_min_speed` (50 px/s by default) to fling. Speed decays by a fixed factor
  of 0.998 per millisecond until below that threshold. The list samples recent moves over
  `ui_scroll.velocity_window_seconds` (0.1 s by default). Holding still longer than that before lifting cancels the fling.
- A fling reaching an end, or a release past one, springs back. A finger on a moving list catches it, and is no tap.
  When rows come and go the list stays in its new range.

The list's spring, rubber band and settle read the live `ui_scroll` values (`view.menuScroll.tuning = surface.scroll`,
8.11), so a customized `ui_scroll` reaches it (`#1020`). Note: in v1.0.35, `GlideScroller::pan` (`scroll_glide.cpp:280-284`)
zeroes outward fling velocity on `PanPhase::End` while past an end (Build this: preserve outward velocity and spring
back as `PanPhase::Coast` and `FingerScroll` do).

**Build this:** the list also scrolls by keys and wheel, and a focused row out of sight is revealed (R019).

## 8.13 A finger on Android (TouchPan)

Android gives a finger only as pointer events; nexus turns them into the same scroll events iOS makes, so one path
scrolls the transcript, Dashboard, pickers and help under a finger:

- **Track** forwards pointer events while vertical travel stays below `ui_scroll.touch_slop`.
- **Pan** cancels the pointer at that threshold and follows the finger one for one.
- **Coast** uses the live speed threshold and sampling window from 8.12 and the same fixed decay.
- A finger on a coast stops it and is no press.

It pans everywhere except over the phone's list (8.12). It knows nothing of ends; what scrolls bands at its own.

## 8.14 Tap slop

`ui_scroll.touch_slop` defaults to 10 px. It applies to keyboard taps, the phone list and Android `TouchPan`.
On a touch screen with no hardware keyboard, tapping outside the prompt ends editing and lowers the keyboard.
Moving past the slop, cancelling, scrolling or gesturing prevents dismissal. Tapping a tab keeps editing active.

Transcript links have a separate `ui_scroll.link_slop` (3 px by default). Moving farther than that on either
axis cancels the pending link, even if the pointer returns before release.

## 8.15 Selection highlight

Selected tabs (03) and lit selection-dialog rows (07) pulse and flash their fill (`highlight()`, `src/view.cpp:1303-1322`)
whenever `idleAnimation(since)` is true and `transcript_style.highlight_energy > 0` (`view.energyAnimating = true`):

- `age = max(0, view.time - since)`, `phase = 2π × view.time / highlight_seconds`, `flash = exp(-age / flash_seconds)`.
- **SDR** (`headroom <= 1`): `alpha = min(1, opacity × (1 + highlight_energy × (highlight_sdr_pulse × sin(phase) + highlight_sdr_flash × flash)))`.
- **HDR** (`headroom > 1`): `pulse = highlight_hdr_floor + highlight_hdr_pulse × cos(phase)`,
  `lift = (pulse + highlight_hdr_flash × flash) × highlight_energy`,
  `gain = round(128 × (1 + lift × min(1, (headroom - 1) × 4))) / 128`, applied linearly.

| key | value |
|---|---|
| `transcript_style.highlight_energy` | `2.5` |
| `transcript_style.highlight_seconds`, `flash_seconds` | `4`, `0.22` (built-in fallbacks, `src/window_app.h`) |
| `ui_style.highlight_sdr_pulse`, `highlight_sdr_flash` | `0.1`, `0.19` |
| `ui_style.highlight_hdr_floor`, `highlight_hdr_pulse`, `highlight_hdr_flash` | `0.1`, `0.1`, `1.25` |
