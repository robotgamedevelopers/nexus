# 05 The prompt, indicators (T7), motion (M1) and scroll (M2)

This part covers the prompt box, the window's state indicators, its animations and its scrolling, in vanilla nexus
(the repository's `policy/rules/config.json`, the shipped `policy/rules/client/window.star`, and C++ values only where
nothing else supplies one). Every value appears once, in a `| key | value | source |` table. Prose names keys only.

Keys this part owns, and states: every `prompt_style.*` key; `ui_scroll.*`; the `ui_style` keys of the caret, the
cursor, the scanner, the glow, the pending dash, glyph birth, the highlight pulse, the overlay toggle, `tablet_edge`
and `scroll_page_fraction`; and the motion keys of `transcript_style` (`glyph_*`, `person_flash_*`, `scanner_*`,
`pending_*`, `highlight_*`, `flash_seconds`, `modal_pulse_slowdown`, `idle_animations`,
`battery_animation_idle_seconds`). Other parts state the keys they own (`tab_style.*`, `transcript_style.radius`,
`ui_style.entry_gap`, `ui_style.line_pitch`, `ui_style.bubble_padding_*`, `ui_style.footer_padding`,
`ui_style.connecting_text_size`, `ui_colors.connecting_ink`, `ui_flags.*`, `sounds.*`, `ui_keys.*`), and this part refers
to them by key.

How the values reach the window. `window.star` passes `ui_style` (`window.star:993`) and `ui_scroll`
(`window.star:1000`) through as config.json has them. Their C++ fallbacks are generated from config.json
(`cmake/ui_defaults.cmake` writes `nexus_ui_defaults.inc`, included by `src/ui_settings.h`), so they cannot differ.
`prompt_style` goes through `_prompt_style` (`window.star:26-42`, `:1012`), which adds `caret_curve` and
`caret_motion`. `transcript_style` goes through `_transcript_style` (`window.star:44-57`, `:1005`), which adds
`scanner_curve`, `scanner_motion` and `reply_measure`. `src/window_app.cpp` reads them (`:1004-1027` for
`prompt_style`, `:628-699` for `transcript_style`); a key the policy leaves out keeps the C++ struct default
(`src/window_app.h:93-110`, `:189-301`). That default is the shipped value only for keys config.json does not have.

"k" below is the text scale (the person's zoom; `ui_style.zoom_*`, another part). Every length in points is multiplied
by k.

## Common motion rules

### Reduced motion and idle animation

Every pulse in this part asks one question each frame: may it animate (`idleAnimation`, `src/view.cpp:1268-1273`)?
It may when `transcript_style.idle_animations` is true, the system's Reduce Motion preference is off, and either the
machine is not saving power, `transcript_style.battery_animation_idle_seconds` is 0, or input came within that many
seconds. When it may not, each pulse holds its lit level (the caret, the scanner's single pip, the modal outline and
the connecting line hold at full light; the pending text holds at full ink; the pending dashes stop). Glyph birth and
the person flash read only Reduce Motion (`src/view.cpp:2911`, `:4997`).

| key | value | source |
|---|---|---|
| `transcript_style.idle_animations` | `true` | config.json |
| `transcript_style.battery_animation_idle_seconds` | `0` | config.json |

### Curves and motion between keyframes

A curve is a list of `[fraction of cycle, level]` pairs, from 0 to 1, times rising (`readCurve`,
`src/window_app.cpp:387-402`). Between keyframes the level moves as the curve's motion says (`src/scanner_glow.h:38-62`):
`"ease"` is a half cosine, `(1 - cos(pi t)) / 2`, slowing to a stop at each keyframe; `"linear"` is a straight line.
Any other name is refused by the window.

### HDR peaks

On a display with headroom (extended range above SDR white), several lights are drawn brighter than white: the gain is
`clamp(headroom, 1, <peak key>)`. On an SDR display every peak is 1 and the extra brightness is not drawn. Gains are
quantised (to 1/64 or 1/128) so the renderer's style records stay bounded.

## The prompt box

### What it is and when it shows

The prompt is the rounded box at the foot of an AI tab, where the person types. "Nothing stands under or around the
prompt but its box: no labels, hints or placeholder text (a tool for experts)" (AGENTS.md, "How nexus behaves").
What the keys do in it (sending, holding, history, completion) belongs to the keys part; this section is its look.

### Box look

The box is a flex row: the text area, then the microphone button where voice is on (the voice part's `voice_mic`),
`prompt_style.gap` apart (`src/view.cpp:684`). It has a border `ui_style.prompt_border_width` wide in
`prompt_style.border`, a fill `prompt_style.fill`, corners `prompt_style.radius`, and side padding
`prompt_style.padding_x` (`src/view.cpp:451-458`). The text is `prompt_style.ink`, in the Body role, or the Strong
role when `prompt_style.bold` is true (`src/view.cpp:6675`). On an HDR display the draft is drawn at
`prompt_style.text_peak` (`src/view.cpp:6781`, `:6876`).

| key | value | source |
|---|---|---|
| `prompt_style.fill` | `"#272728"` | config.json |
| `prompt_style.border` | `"#3a3a3a"` | config.json |
| `prompt_style.ink` | `"#f3f3f3"` | config.json |
| `prompt_style.radius` | `20.16` | config.json |
| `prompt_style.bold` | `false` | config.json |
| `prompt_style.text_peak` | `1.8` | config.json |
| `prompt_style.padding_x` | `0.8f * kU` (22.4 at the body size) | src/style.h:33 |
| `prompt_style.gap` | `0.72f * kU` (20.16) | src/style.h:34 |
| `ui_style.prompt_border_width` | `1` | config.json |

`prompt_style.padding_x`, `gap`, `height`, `max_lines` and `selection` are read by the window
(`src/window_app.cpp:1007-1013`) but config.json has none of them: vanilla uses the C++ values. Configurable:
`prompt_style.<key>`.

### Width, per platform

The box is `prompt_style.width` percent of the window's width, centred. The conversation column, the attachment row
and the scanner's room take the same width (`src/view.cpp:334`, `:349`, `:1680`, `:5557`).

On a tablet (idiom `"pad"`) the width is the window less `ui_style.tablet_edge` on each side, as a percentage:
`100 * (W - 2 * tablet_edge) / W`, when `W > 2 * tablet_edge` (`promptWidthFor`, `src/view.cpp:10216-10224`). The
tablet's first tab starts at the same edge (`src/view.cpp:2057`).

| Platform | Idiom | Prompt width |
|---|---|---|
| macOS, Linux, Windows | `"desktop"` (never asked) | `prompt_style.width` |
| iPhone | `"phone"` (UIKit, `src/platform_ios.mm`) | `prompt_style.width` |
| iPad | `"pad"` (UIKit) | window less `ui_style.tablet_edge` a side |
| Android | from the window: `"pad"` when its smaller side is at least `kTabletSmallestWidth` logical px, else `"phone"` (`src/idiom.h:20-22`, `src/main_android.cpp:627`) | as iPad or iPhone |

| key | value | source |
|---|---|---|
| `prompt_style.width` | `98` | config.json |
| `ui_style.tablet_edge` | `20` | config.json |
| `const:src/idiom.h:17:kTabletSmallestWidth` | `600` | src/idiom.h:17 |

### Height, lines and padding

With one line the box is `prompt_style.height` tall. The padding above and below the text area is
`max(0, (height*k - (line_pitch*k + 10)) / 2 - 1)` (`promptPadY`, `src/view.cpp:249-257`; the 10 is the kit text
area's own padding and border, copied in `oneLineArea`). The box grows one `ui_style.line_pitch` per line of text, up
to `prompt_style.max_lines` lines, then the text scrolls inside it (`promptRows`, `src/view.cpp:5719-5731`). The row
count is read from the text's height at the last layout. While the prompt holds a quote, the area is exactly as tall
as its text, up to the same limit (`quoteAreaHeight`, `src/view.cpp:5701-5713`).

| key | value | source |
|---|---|---|
| `prompt_style.height` | `2.9f * kU` (81.2) | src/style.h:31 |
| `prompt_style.max_lines` | `8` | src/style.h:35 (`kPromptMaxLines`) |
| `const:src/view.cpp:250:oneLineArea kit chrome` | `2 * 4 + 2` | src/view.cpp:250 |

### Markdown faces in the prompt

The person's Markdown renders as it is typed, with the bubble's own parse (`chatSourceRuns`, `chatInlineSpans`;
AGENTS.md: "the idea is that markdown renders as it's typed", Glenn, 2026-12-01). The prompt has seven text styles
(`src/view.cpp:6699-6707`):

| Style | Look |
|---|---|
| text | Body role (Strong when `prompt_style.bold`), secondary tone, `prompt_style.ink` |
| quote | the quote role and look of the quote part (`quote_style.*`), muted ink |
| emphasis (`*x*`, `_x_`) | italic at the prompt's own weight (`ui_style.normal_weight`, or `ui_style.bold_weight` when bold) |
| strong | Strong role (bold) |
| strong emphasis | bold italic |
| inline code | the bubble's inline code look (`inlineCodeLook`, `src/view.cpp:3460`: mono family, `transcript_style.code_*`) |
| hidden | a span's markers out of sight (next section) |

Only the first `kPromptStyledSpans` spans take faces; spans after them show as typed, markers dimmed
(`src/view.cpp:6171-6177`). Headings, lists, code blocks, rules and tables are not drawn: their markers show dimmed
at `ui_style.prompt_markup_opacity` of `prompt_style.ink` (`promptMarkdown`, `src/view.cpp:6370-6400`). A link shows in
`transcript_style.link_ink` (falling back to `tab_style.selected_fill`) with its source in sight; a press in the prompt
places the caret and opens no link. With `transcript_style.markdown` false only quotes are styled.

| key | value | source |
|---|---|---|
| `const:src/view.cpp:6158:kPromptStyledSpans` | `64` | src/view.cpp:6158 |
| `ui_style.prompt_markup_opacity` | `0.5` | config.json |

### Markers hidden unless the caret is in the span

A finished span's markers (`*`, `**`, `` ` ``) stay characters of the draft (the caret, a selection, a copy and the
bytes sent keep them), but are drawn in no ink, at a hundredth of a point, with no line height (`hiddenLook`,
`src/view.cpp:3443-3455`). They come back, dimmed as above, while the prompt has the focus and the caret is in the
span or on either edge of it, or a selection overlaps it. The exception: the caret standing on the edge because the
person just typed the closing marker leaves them hidden until it moves (`src/view.cpp:6179-6205`). Markers hide only
where the bubble's parse makes a span (`2*3*4` draws 3 italic; `snake_case_name` keeps every character).

| key | value | source |
|---|---|---|
| `const:src/view.cpp:3447:hidden marker size` | `0.01f` | src/view.cpp:3447 |

Configurable: none (no key turns marker hiding off; `transcript_style.markdown` turns all faces off).

### Attachments in the prompt

Attachments waiting to be sent stand in a row above the prompt, as wide as `prompt_style.width` (the attachment part
owns their look, `ui_style.attachment_stamp_*`). When sent, each is written into the message by reference, one line
each before the typed text: `[<name> (<bytes> bytes) #<id>]`, with `Pasted` for a paste
(`src/frame_host.cpp:1971-1976`; the words part owns this text). The prompt itself never shows the attachment's
contents.

### Draft look

The draft is the prompt's text; nothing else is drawn for it. A draft held with Command-Enter shows above the prompt
as the pending bubble (see "Pending outline" and "Pending dash and text pulse"). A queued prompt shows as an ordinary
sent bubble; there is no third look (Glenn, 2026-12-02: "an extra state was invented for the bubble";
`src/view.cpp:5671-5672`).

### Selection in the prompt

A selection in the prompt is filled with `prompt_style.caret_ink` at the prompt pulse's gain (see "The prompt pulse"),
moving `ui_style.selection_pulse_amplitude` of the pulse's range around its middle, at `ui_style.selection_opacity`
(`src/view.cpp:6696`). `prompt_style.selection` is not used in the prompt: it is the transcript's and other controls'
selection colour (the transcript part owns `ui_style.transcript_selection_opacity`).

| key | value | source |
|---|---|---|
| `prompt_style.selection` | `0x3d5a80` | src/window_app.h:96 |
| `ui_style.selection_opacity` | `0.42` | config.json |
| `ui_style.selection_pulse_amplitude` | `0.25` | config.json |

### The caret

What it is: the insertion point is a rounded orange block, drawn as a one-pip scanner lamp: the scanner's lamp, rim
and glow (see "Scanner lamps") in `prompt_style.caret_ink` (`promptCaret`, `src/view.cpp:6023-6102`).

When it shows: only while the prompt has the focus, nothing is selected, no picker or secret card takes the input,
and the caret's place lies inside the text area.

Size and place: `prompt_style.caret_height` tall and `caret_height * caret_aspect` wide (`segmentSize`,
`src/window_app.h:104-107`), corners `prompt_style.caret_radius`. It is centred on the caret's line, moved down
`prompt_style.caret_offset_y`, kept inside the field. At the end of the text (no line feed last) it stands
`prompt_style.caret_gap` after the last character. Inside the text it is thin: `max(insertion_caret_min_width,
insertion_caret_width * k)`, rounded to whole device pixels and centred on the insertion point (`src/view.cpp:6070-6080`).
At the end of a hidden closing marker it takes the line's top and bottom from the last visible text.

Light: the caret's light is the one-pip scanner pulse (`PipPulse`, `src/scanner_glow.h:221-236`) half a cycle out of
phase with the scanner's blue pip, on the same clock: the seconds since the tab's AI began working, or the frame time
when it has no scanner (`scannerClock`, `src/view.cpp:5968-5973`; Glenn, 2026-11-30: "make the prompt orange equivalent
to a one pip knight rider bar (but have it out of phase, thanks!)"). So its cycle is `transcript_style.scanner_seconds`,
its curve `scanner_curve` moved by `scanner_motion`, its lowest light `scanner_pulse_floor`, its HDR peak
`scanner_peak`. It does not blink off and has no separate rise and fall timing. When animation may not run it is held
fully lit (`src/view.cpp:5992`). The goal's outline is drawn in the same lamp (the goal part).

| key | value | source |
|---|---|---|
| `prompt_style.caret_ink` | `"#ff801f"` | config.json |
| `prompt_style.caret_height` | `28` | config.json |
| `prompt_style.caret_aspect` | `0.618034` | config.json |
| `prompt_style.caret_radius` | `3.36` | config.json |
| `prompt_style.caret_offset_y` | `2` | config.json |
| `prompt_style.caret_gap` | `2` | config.json |
| `ui_style.insertion_caret_width` | `2.5` | config.json |
| `ui_style.insertion_caret_min_width` | `2` | config.json |

`caret_height` is refused above the body size `kBodySize` (`src/style.h:18`, the typography part; `src/window_app.cpp:1017`).

### The prompt pulse (the caret_* timing keys)

The keys `prompt_style.caret_seconds`, `caret_hold`, `caret_bottom_hold`, `caret_fall_ratio`, `caret_curve`,
`caret_motion`, `caret_peak` and `ui_style.caret_floor` do not time the caret. They drive the "prompt pulse"
(`promptPulseGain`, `src/view.cpp:5943-5958`), used by the prompt's selection fill and the connecting line.

`window.star _prompt_style` builds `caret_curve` when the policy gives none (`window.star:28-38`): with cycle
`caret_seconds`, a top hold `caret_hold / caret_seconds` and a bottom hold `caret_bottom_hold / caret_seconds`, each
capped at 0.45, the rise takes `(1 - top - bottom) / (1 + caret_fall_ratio)` of the cycle and the fall
`caret_fall_ratio` times that. The points are `[0,0]`, `[rise,1]`, `[rise+top,1]`, `[1-bottom,0]`, `[1,0]`.

The gain each frame is `round(64 * (caret_floor + (peak - caret_floor) * (0.5 + amplitude * (wave - 0.5)))) / 64`,
where `wave` samples `caret_curve` at `time mod caret_seconds` with `caret_motion` (1 when animation may not run), `peak`
is `clamp(headroom, 1, caret_peak)`, and `amplitude` is 1 for the connecting line and
`ui_style.selection_pulse_amplitude` for the selection.

| key | value | source |
|---|---|---|
| `prompt_style.caret_seconds` | `1.8` | config.json |
| `prompt_style.caret_hold` | `0.1` | config.json |
| `prompt_style.caret_bottom_hold` | `0.1` | config.json |
| `prompt_style.caret_fall_ratio` | `2` | config.json |
| `prompt_style.caret_peak` | `3` | config.json |
| `window.star:_prompt_style[caret_curve]` | computed: `[[0,0],[0.296296,1],[0.351852,1],[0.944444,0],[1,0]]` | window.star:28-38 |
| `window.star:_prompt_style[caret_motion]` | `"ease"` | window.star:41 |
| `window.star:_prompt_style[hold cap]` | `0.45` | window.star:30-31 |
| `ui_style.caret_floor` | `0.48` | config.json |

So the vanilla prompt pulse rises over 0.533 s, holds lit 0.1 s, falls over 1.067 s and holds low 0.1 s. The C++
copy of the rise/hold arithmetic (`src/view.cpp:5948-5952`) is used only when `caret_curve` is empty, which never
happens with the shipped `window.star`.

## T7 Indicators

### The state cursor

What it is: under the last text of an AI's tab, on its own line, a mark that shows the session's state from the
server's state only (AGENTS.md, "The state cursor"). When it appears: on every AI tab while a state is known or the
link is lost; never on other tabs.

States come from `sync::cursorFrom` and `withCredits` (`src/sync/client.cpp:39-66`): a lost link or no state is Lost;
otherwise the server's activity (Working, Busy, Down, Idle). Out of credits, Busy and Working become CreditsCheck and
Idle becomes None. A prompt the person sent, not yet in the server's state, and a new session (Command-N) until the
server answers, show Busy from the press (`FrameHost::cursorShown`, `src/frame_host.cpp:1141-1158`).

Each state has one look (`cursorLook`, `src/cursor.cpp`):

| State | Look | What is drawn |
|---|---|---|
| Busy (a turn open, starting or stopping) | Pulse | the scanner strip, one lamp per active agent (next section) |
| Working (waiting for tools) | Pulse | the same strip; no difference from Busy |
| Idle (waiting for the person) | Grey | one lamp of the strip, settled: a solid cell in `prompt_style.fill`, with the cursor glow in that colour |
| Down (driver crashed, failing, no login, no driver) | Red | a solid cell in the Down colour, steady, with the cursor glow in that colour (`src/view.cpp:5629-5634`) |
| Lost (link lost, no state) | Outline | a hollow cell where Idle's stands: a `kLostOutlinePoints` stroke in `prompt_style.fill`, corners `caret_radius`, no glow (`paintLostOutline`, `src/view.cpp:926-939`) |
| CreditsCheck (out of credits, a turn runs) | None | nothing; the credits bubble is the status (Glenn, 2026-11-30: "No cursor is fine.") |
| None (no server, not an AI tab, idle out of credits) | None | nothing |

Every cell is `caret_height` by `caret_height * caret_aspect`, corners `caret_radius`, the prompt caret's size, so the
first cell lines up with the caret's left edge (the prompt's border plus `padding_x` from the panel's side;
`leftEdgeInset`, `src/view.cpp:272-274`). The Red cell stands `ui_style.cursor_gap` under the last text
(`src/view.cpp:494-499`); the strip (Pulse, Grey, Outline) is placed by the scanner row's own margins
(`src/view.cpp:5505-5512`), centred in the prompt-height band `prompt_style.height` with `caret_offset_y`.

Down colour and the cursor glow (OKLCH lightness, chroma, hue):

| key | value | source |
|---|---|---|
| `ui_style.cursor_down_lightness` | `0.62` | config.json |
| `ui_style.cursor_down_chroma` | `0.21` | config.json |
| `ui_style.cursor_down_hue` | `27` | config.json |
| `ui_style.cursor_glow_radius` | `6` | config.json |
| `ui_style.cursor_glow_strength` | `0.5` | config.json |
| `ui_style.cursor_gap` | `14` | config.json |
| `const:src/cursor.h:36:kLostOutlinePoints` | `1.5f` | src/cursor.h:36 |

The other `cursor_*` colours are used only by the session lights (below). `cursor_idle_*` and `cursor_busy_dim_*`
are drawn nowhere in vanilla (see Disagreements).

What closes it: the state changing; the tab closing.

### Scanner lamps (the working strip, "pips")

What it is: while the AI works (Pulse), the cursor is a row of lamps, one per active agent, that a light sweeps across
and back, as KITT's scanner (Glenn, 2026-11-30: "Give it the 80s knight rider vibe"). The person calls each lamp a pip.

Lamp count: the count of agents working, taken from the server (`activeAgents`). A change shows only once it has held
`transcript_style.scanner_count_hold` seconds (`ScannerCount`, `src/scanner_glow.h:146-170`); starting to work shows
the count at once. A lamp comes and goes whole at the strip's end, and nothing else moves (AGENTS.md: "Please just
add/remove pips as a whole, don't do anything else.", Glenn, 2026-11-30); the cycle under way finishes over the lamps it
began with (`ScannerSpans`, `src/scanner_glow.h:65-79`).

Lamps max and overflow: at most half of the lamps that fit, plus one: `min(count, floor(room / ((cell + gap)*k + 1)) / 2
+ 1)`, where room is the prompt's width less the left edge inset and, in the conversation panel, the bubble's side
padding (`src/view.cpp:5556-5559`). At a 1000-point window that is 21 lamps. When more agents work than lamps show, a
caption `+N` (N the ones not shown) follows the lamps in the Meta role and status tone (`src/view.cpp:5628`).

Look of one lamp (`scannerLamp`, `src/view.cpp:805-820`): unlit it is `prompt_style.fill`; lit it is the scanner ink,
`transcript_style.scanner_ink`, or `tab_style.selected_fill` when unset. Its brightness, in linear light, is
`lerp(scanner_dim_gain, peak, light^2)`; its core burns toward white by `scanner_core * light^3`. Its rim is an inset
shadow in the lamp's body colour (blur 0.55 of the cell, spread 0.06 of the cell, `src/view.cpp:855`); its glow is two
outer shadows in the body colour, a halo (blur 0.45 of the reach, alpha 0.7 of the strength) and a bloom (blur 1.1 of
the reach, alpha 0.55 of the strength) (`glowShadows`, `src/view.cpp:1301-1307`). The glow's strength is
`scanner_glow_strength * light^2` and its reach `scanner_glow_radius` while working; as the strip settles they move to
`cursor_glow_strength` and `cursor_glow_radius`. A brighter lamp is stacked over a dimmer neighbour (level / 32). The
row is clipped across, never up or down, so the glow above and below stays (`src/view.cpp:5521-5538`).

HDR glow: the lamps' peak is `clamp(headroom, 1, transcript_style.scanner_peak)`.

| key | value | source |
|---|---|---|
| `transcript_style.scanner_ink` | unset (falls back to `tab_style.selected_fill`) | src/window_app.h:267 |
| `transcript_style.scanner_peak` | `3` | src/window_app.h:273 |
| `transcript_style.scanner_gap` | `0.15f * style::kU` (4.2) | src/window_app.h:272 |
| `transcript_style.scanner_count_hold` | `0.25` | config.json |
| `ui_style.scanner_dim_gain` | `0.09` | config.json |
| `ui_style.scanner_core` | `0.7` | config.json |
| `ui_style.scanner_glow_radius` | `9` | config.json |
| `ui_style.scanner_glow_strength` | `0.75` | config.json |
| `const:src/view.cpp:855:rim blur, spread` | `cell * 0.55f`, `cell * 0.06f` | src/view.cpp:855 |
| `const:src/view.cpp:1304-1305:halo, bloom` | `reach * 0.45f` at `alpha * 0.7`; `reach * 1.1f` at `alpha * 0.55` | src/view.cpp:1304 |
| `const:src/view.cpp:5559:lamps max` | `... / 2 + 1` | src/view.cpp:5559 |
| `const:src/view.cpp:5628:overflow caption` | `"+" + std::to_string(count - lamps)` | src/view.cpp:5628 |

The sweep's motion is under "Scanner motion". Per platform: the same on all five.

### Session lights in menus

What it is: in the session drop menu under an AI's tab, each row starts with a round light for that session's state
(`sessionDropMenu`, `src/view.cpp:7239-7332`). Its diameter is `round(0.5 em)` of the tab label's role, with
`round(0.5 em)` after it. Colours (`src/view.cpp:7298-7299`): Idle and None in `tab_style.ink`; every other state in
its cursor colour at full breath. The row of the session the tab shows takes the tab's own cursor (so a sent prompt or
Command-N shows Busy at once); other rows take the server's state for that session (`src/frame_host.cpp:1590-1592`).

| State | Light |
|---|---|
| Idle, None | `tab_style.ink` |
| Busy | `cursor_busy_bright_*` |
| Working | `cursor_working_*` |
| Down, CreditsCheck | `cursor_down_*` |
| Lost | `cursor_lost_*` |

| key | value | source |
|---|---|---|
| `ui_style.cursor_busy_bright_lightness` | `0.86` | config.json |
| `ui_style.cursor_busy_bright_chroma` | `0.1` | config.json |
| `ui_style.cursor_busy_bright_hue` | `235` | config.json |
| `ui_style.cursor_working_lightness` | `0.76` | config.json |
| `ui_style.cursor_working_chroma` | `0.16` | config.json |
| `ui_style.cursor_working_hue` | `62` | config.json |
| `ui_style.cursor_lost_lightness` | `0.42` | config.json |
| `ui_style.cursor_lost_chroma` | `0` | config.json |
| `ui_style.cursor_lost_hue` | `0` | config.json |
| `const:src/view.cpp:7253:session light size` | `std::round(0.5f * em)` | src/view.cpp:7253 |
| `const:src/cursor.h:40:kBreathLevels` | `32` | src/cursor.h:40 |

The lights do not pulse. The menu itself (rows, keys, marks) is the menus part.

### Pending outline

What it is: the held bubble (a draft held with Command-Enter, not yet sent) has an orange dashed outline, the
"orange dashed" bubble of AGENTS.md "Prompts and sending". Look: a stroke `transcript_style.pending_outline_width`
wide, inside the bubble's edge, corners `transcript_style.radius`, in `prompt_style.caret_ink`, dashes
`ui_style.pending_dash_length` times the stroke width, gaps `ui_style.pending_dash_gap` times the width
(`paintBubbleOutline`, `src/view.cpp:898-916`). A width of 0 draws none. Its motion is under "Pending dash and text
pulse". It goes when the held text is sent or deleted.

| key | value | source |
|---|---|---|
| `transcript_style.pending_outline_width` | `3` | config.json |
| `ui_style.pending_dash_length` | `3` | config.json |
| `ui_style.pending_dash_gap` | `2` | config.json |

### Connecting pulse

What it is: while the window has no server state yet, its middle shows `ui_text.connecting_label` in the Title role,
centred, at `ui_style.connecting_text_size`, ink `ui_colors.connecting_ink` (the whole-window lines part). Its ink is
multiplied by the prompt pulse's gain with amplitude 1, so it breathes from `caret_floor` to full over `caret_seconds`
(`connectingMessage`, `src/view.cpp:6002-6021`). It goes when the state arrives.

## M1 Motion

### Overlay toggle zoom and fade (macOS)

The owner's rule, locked (AGENTS.md, "Launch and the overlay"): "The hotkey's toggle zooms and fades, on macOS (Glenn,
2026-12-04: "Hey, you used to have a really cool sort of zoom in thing you did on toggle", "with the system hotkey.
that is suspiciously not here, as well as the quick fade in.", "get it back, and lock that in. we don't lose that.
disappointed.")." and "A fix for something else never removes the toggle's zoom and fade, or changes its look: that is
the owner's to change".

What it does (`src/toggle_motion.h`, `src/toggle_motion.cpp`, `src/main.cpp:343-420`):
- Only the person's system hotkey animates. Launch, a restart, a notification and every other show or hide (Escape,
  Command-Q, a lost keyboard, the app switcher, a launcher, the key check, the lock, shutdown) are at once.
- Show: the window is ordered in at alpha 0 (veiled) until nexus's own frame is drawn on it, so no stale or blank frame
  shows. Then alpha rises from 0 to 1 and scale from `ui_style.overlay_scale_from` to 1 about the window's centre, over
  `ui_style.overlay_show_seconds`, with the ease `1 - (1 - p)^3` (fast first, settling). Its clock starts at the press,
  counting at most `kLead` before the first frame. It ends exactly at alpha 1, scale 1.
- Hide: alpha falls from 1 to 0 and scale to `overlay_scale_from` over `ui_style.overlay_hide_seconds`, same ease. The
  keyboard is given back at once, the window passes clicks and counts as hidden while it fades, and it is ordered out
  in the frame the fade ends.
- A press during a hide's fade zooms it back in from the look it has (and plays the open cue); a hide during a show
  continues from the look it has. Scale is always `scale_from + (1 - scale_from) * alpha`.
- 0 seconds makes that direction at once. A timing change waits for the next toggle.
- If the window server's transform cannot be set, the toggle fades without the zoom and says so once on stderr
  (`src/platform.h:80-83`).

| key | value | source |
|---|---|---|
| `ui_style.overlay_show_seconds` | `0.12` | config.json |
| `ui_style.overlay_hide_seconds` | `0.12` | config.json |
| `ui_style.overlay_scale_from` | `0.98` | config.json |
| `const:src/toggle_motion.h:93:kLead` | `1.0 / 60.0` | src/toggle_motion.h:93 |
| `const:src/toggle_motion.cpp:29:toggleEase` | `1 - q * q * q` | src/toggle_motion.cpp:29 |

The window refuses show or hide seconds above 1 and a scale outside 0.5 to 1 (`src/window_app.cpp:954-955`).

Per platform: macOS animates. On Windows and Linux the hotkey is treated as not the hotkey (`src/main.cpp:350`), so
every show and hide is at once (roadmap `overlay-toggle-zoom-windows`, `overlay-toggle-zoom-linux`). iOS and Android
have no overlay.

### macOS transition activity

On macOS, each show or hide that changes what the person sees begins a user-interactive process activity, so the
system keeps nexus at full speed through the window server's ordering, and ends it after the longer of a fixed time and
AppKit's current animation duration (`prioritizeOverlayTransition`, `src/platform_mac.mm:259-270`, called at
`src/main.cpp:357`). Only when `ui_flags.foreground_priority` is true (the flags part). No other platform has it.

| key | value | source |
|---|---|---|
| `const:src/platform_mac.mm:266:transition activity floor` | `0.35` | src/platform_mac.mm:266 |

### Scanner motion

The head (`ScannerSweep`, `src/scanner_glow.h:81-133`): its position over one cycle of `transcript_style.scanner_seconds`
is `scanner_curve` (0 the first lamp, 1 the last) moved by `scanner_motion`. The shipped curve goes out and back once
per cycle, easing into each end (Glenn, 2026-11-30, of linear: "the constant time looks terrible. Please go back to
ease-in"; `window.star:47-51`). Each lamp takes a Gaussian of `ui_style.scanner_spread` lamp spacings around the head.
Every lamp the head lit keeps that light and lets it die to 1/e in `ui_style.scanner_decay_seconds`: the past is walked
in 1/120 s steps, back to where the glow falls below half an 8-bit level (`decay * ln 510`). The sweep's clock is the
time since that AI began working, kept per AI across tab changes (AGENTS.md: "it should be tracked as a function of
time so I can return and it is not reset to left.").

One lamp: a strip of one lamp does not sweep; its light pulses in place, `lerp(scanner_pulse_floor, 1,
curve(phase))` (`PipPulse`).

Starting and stopping (`src/view.cpp:5476-5502`, `:5564`): starting to work spreads the strip out of the one cell; the
spread eases toward its goal with time constant `transcript_style.scanner_ease`, snapping when within 0.008. When work
stops, the spread holds for `transcript_style.scanner_pause` and then closes, and the lamps' colour fades from lit to
the Grey cell over `transcript_style.scanner_fade` (activity), the glow moving from the scanner's to the cursor's.

Reduced motion (or idle animation off): the head stands still at the curve's quarter-cycle point (the middle lamp with
the shipped curve), with no afterglow, no spread animation and no fade (`src/view.cpp:5553`, `:5562-5565`).

| key | value | source |
|---|---|---|
| `window.star:_transcript_style[scanner_curve]` | `[[0, 0], [0.5, 1], [1, 0]]` | window.star:47 |
| `window.star:_transcript_style[scanner_motion]` | `"ease"` | window.star:51 |
| `transcript_style.scanner_seconds` | `1.5f` | src/window_app.h:273 |
| `transcript_style.scanner_pulse_floor` | `0.12f` | src/window_app.h:273 |
| `transcript_style.scanner_pause` | `0.1f` | src/window_app.h:271 |
| `transcript_style.scanner_ease` | `1.f / 30` | src/window_app.h:271 |
| `transcript_style.scanner_fade` | `0.17f` | src/window_app.h:271 |
| `ui_style.scanner_spread` | `0.55` | config.json |
| `ui_style.scanner_decay_seconds` | `0.35` | config.json |
| `const:src/scanner_glow.h:119:afterglow step` | `1.0 / 120` | src/scanner_glow.h:119 |
| `const:src/view.cpp:5553:reduced phase` | `0.25` | src/view.cpp:5553 |
| `const:src/view.cpp:5500:spread snap` | `0.008f` | src/view.cpp:5500 |

### The nudge

When: an Enter (or Command-Enter) that the policy plans as a nudge on an AI tab: the empty Enter while working or idle,
the full send, the force full send (AGENTS.md "Prompts and sending", LOCKED 2026-12-02: "nudge sound + knight rider").
It is drawn on the press, before any round trip (`src/view.cpp:5772-5780`).

What moves (`ScannerNudge`, `src/scanner_glow.h:181-207`): every lamp lights to `transcript_style.scanner_nudge_peak`
at once; the flash fades as `(1 - t / scanner_nudge_seconds)^2`; the strip stays dark for
`scanner_nudge_dark_seconds`; then the sweep starts again from the left, as if the AI had begun working then. A second
nudge during it starts it afresh. With reduced motion there is no flash or dark: the sweep restarts at the nudge
(`src/view.cpp:5977-5981`). The nudge's sound is `sounds.nudge` (the sounds part).

| key | value | source |
|---|---|---|
| `transcript_style.scanner_nudge_peak` | `1` | config.json |
| `transcript_style.scanner_nudge_seconds` | `0.3` | config.json |
| `transcript_style.scanner_nudge_dark_seconds` | `0.055` | config.json |

So the vanilla sweep restarts 0.355 s after the press.

### Modal outline breath

A card that takes all input has an outline `transcript_style.modal_outline_width` wide (the modal part) in the caret's
lamp. It breathes with the caret's pulse made `transcript_style.modal_pulse_slowdown` times slower (at least 1), half a
cycle out of phase, on the frame clock (`modalOutline`, `src/view.cpp:1398-1409`; Glenn, 2026-12-02: "make the nexus help
thick outline pulse MUCH slower" / "maybe 5X"). Held lit when animation may not run or the card asks for a still
outline.

| key | value | source |
|---|---|---|
| `transcript_style.modal_pulse_slowdown` | `5` | config.json |

### Glyph birth

What it is: new AI reply text, as it streams in, would be drawn brighter than white on an HDR display and fade to its
ink (`lightNewText`, `glyphLight`, `src/view.cpp:2907-2952`). Each new run of text (at most 16 runs a packet, whole
graphemes) is born `ui_style.glyph_birth_spacing` seconds per byte after the packet's start, capped at
`transcript_style.glyph_stagger`, and its gain falls as `1 + (peak - 1) * t^2` over `transcript_style.glyph_seconds`,
peak `clamp(headroom, 1, glyph_peak)`.

In vanilla it is off: `glyph_peak` is 1, so nothing is lit (AGENTS.md: "New AI reply text has no HDR flash by default
(`transcript_style.glyph_peak = 1`)."). It never runs on an SDR display or with Reduce Motion.

| key | value | source |
|---|---|---|
| `transcript_style.glyph_peak` | `1` | config.json |
| `transcript_style.glyph_seconds` | `0.133333` | config.json |
| `transcript_style.glyph_stagger` | `0.018333` | config.json |
| `ui_style.glyph_birth_spacing` | `0.008` | config.json |

### Person flash

What it is: the person's sent bubble would flash brighter than white on an HDR display and fade over
`transcript_style.person_flash_seconds` as `1 + (peak - 1) * r^2`, peak `clamp(headroom, 1, person_flash_peak)`
(`src/view.cpp:4994-5004`). It is recorded only when `person_flash_peak` is above 1 (`src/view.cpp:5899`, `:5930`), for a
plain send (not a queue, not a command). In vanilla it is off (`person_flash_peak` is 1).

| key | value | source |
|---|---|---|
| `transcript_style.person_flash_peak` | `1` | config.json |
| `transcript_style.person_flash_seconds` | `0.15` | config.json |

### Pending dash and text pulse

The held bubble's dashes march: the dash offset moves 5 stroke widths (one dash and one gap at the shipped `pending_dash_length` and `pending_dash_gap`) each
`transcript_style.pending_dash_seconds`, in 64 steps (`src/view.cpp:910`, `:5666-5669`). Its text breathes darker by up
to `transcript_style.pending_text_pulse`, a raised cosine of period `pending_text_seconds` (`src/view.cpp:5660-5662`).
Both stop (dashes still, text full) when animation may not run. 0 dash seconds stops the march.

| key | value | source |
|---|---|---|
| `transcript_style.pending_dash_seconds` | `2` | src/window_app.h:203 |
| `transcript_style.pending_text_pulse` | `0.10f` | src/window_app.h:204 |
| `transcript_style.pending_text_seconds` | `2.8f` | src/window_app.h:204 |
| `const:src/view.cpp:910:dash march` | `-5 * width * view.pendingDashStep / 64` | src/view.cpp:910 |

### Selection energy (highlight pulse)

The selected tab's fill and the lit row of the account selector pulse and flash when selected (`highlight`,
`src/view.cpp:1275-1294`; used at `:1546`, `:2040`). On SDR the fill's alpha is multiplied by `1 + highlight_energy *
(highlight_sdr_pulse * sin(phase) + highlight_sdr_flash * flash)`; on HDR its linear gain is lifted by
`(highlight_hdr_floor + highlight_hdr_pulse * cos(phase) + highlight_hdr_flash * flash) * highlight_energy`, scaled by
`min(1, (headroom - 1) * 4)`. The phase runs over `transcript_style.highlight_seconds`; the flash is
`exp(-age / flash_seconds)` from the selection. 0 energy, or no animation, draws the plain fill.

| key | value | source |
|---|---|---|
| `transcript_style.highlight_energy` | `2.5` | config.json |
| `transcript_style.highlight_seconds` | `4` | src/window_app.h:268 |
| `transcript_style.flash_seconds` | `0.22f` | src/window_app.h:268 |
| `ui_style.highlight_sdr_pulse` | `0.1` | config.json |
| `ui_style.highlight_sdr_flash` | `0.19` | config.json |
| `ui_style.highlight_hdr_floor` | `0.1` | config.json |
| `ui_style.highlight_hdr_pulse` | `0.1` | config.json |
| `ui_style.highlight_hdr_flash` | `1.25` | config.json |
| `const:src/view.cpp:1292:HDR ramp` | `(display.headroom - 1) * 4` | src/view.cpp:1292 |

## M2 Scroll

### The transcript

Keys (bound by the keys part: `transcript_scroll_keys`): page up and down move the transcript by
`ui_style.scroll_page_fraction` of its visible height; top and bottom go to its ends. Each is at once, with no glide
(`src/view.cpp:8029-8042`). Wheel, trackpad and finger scrolling are Prax's scroller's own (pixels at once; on iOS
UIKit's pan and deceleration; on Android the touch pan below).

Reveal: a selection's reveal, the find bar's reveal, a picker row and the selected tab are brought into view at once
(`PrUiScrollBehavior_Instant`, `src/view.cpp:1929`, `:2183`, `:4010`, `:5367`).

Find reveal fraction: when the find bar's current match lies outside the view, the transcript scrolls so the match's
item starts a third of the view below the top (`src/view.cpp:5317-5318`); then its line is revealed at once.

| key | value | source |
|---|---|---|
| `ui_style.scroll_page_fraction` | `0.9` | config.json |
| `const:src/view.cpp:5318:find reveal fraction` | `viewport / 3` | src/view.cpp:5318 |

### The help sheet

Up and Down move one help line (the line plus the row gap); Page Up, Page Down, Space and Shift-Space move a page, the
view's height less one line, as Safari does; Home, End, Command-Up and Command-Down go to the ends (`helpInput`,
`src/view.cpp:10133-10166`). Before the sheet is laid out the page is `scroll_page_fraction` of the window.

| key | value | source |
|---|---|---|
| `const:src/view.cpp:10141:help page step` | `std::max(line, prLayoutUnitToPx(info.portExtent.y) - line)` | src/view.cpp:10141 |

### The Dashboard glide (ui_scroll)

`ui_scroll` tunes only the Dashboard (sprint board) page (`GlideScroller`, `src/scroll_glide.h`;
`setScrollStyle`, `src/view.cpp:9158`, live each frame). A key or a wheel notch coasts the page to Prax's target with
speed proportional to the distance left, decaying by `coast_decay_per_ms` each millisecond. A held Up or Down is a tap
(exactly one line) for `hold_tap_seconds`, then a target running at `hold_pixels_per_second`. A key or notch at an end
aims `bump_pixels` past it and bounces. Past an end a critically damped spring, `spring_omega`, pulls the page back,
never crossing inside; the page is drawn rubber-banded by `(1 - 1/(x * rubber_band_coefficient / d + 1)) * d`. A motion
is at rest within `settle_pixels` and below `settle_speed`, or after `coast_max_seconds` (coast) or
`spring_max_seconds` (spring). A trackpad's pixels and a finger's pan move the page at once; a finger's lift past an
end springs back.

| key | value | source |
|---|---|---|
| `ui_scroll.coast_decay_per_ms` | `0.99` | config.json |
| `ui_scroll.hold_pixels_per_second` | `2000` | config.json |
| `ui_scroll.hold_tap_seconds` | `0.08` | config.json |
| `ui_scroll.spring_omega` | `16` | config.json |
| `ui_scroll.bump_pixels` | `24` | config.json |
| `ui_scroll.rubber_band_coefficient` | `0.55` | config.json |
| `ui_scroll.settle_pixels` | `0.5` | config.json |
| `ui_scroll.settle_speed` | `10` | config.json |
| `ui_scroll.coast_max_seconds` | `2` | config.json |
| `ui_scroll.spring_max_seconds` | `1` | config.json |

`coast_decay_per_ms` must be below 1 (`src/window_app.cpp:952`).

### Finger scroll (iPhone's list) and touch pan (Android)

`FingerScroll` (`src/finger_scroll.h`, `.cpp`) scrolls the phone menu of AIs under a finger (`src/view.h:957`): the
list follows the finger, rubber-banded past an end; a press that moves less than `kSlopPixels` is a tap for the row
under it. Let go faster than `kFlingMinSpeed`, it flings on, its speed kept `kFlingDecayPerMs` each millisecond, and
stops below `kFlingMinSpeed`; a fling that reaches an end, or a release past one, springs back. The finger's speed is
measured over its moves within `kVelocityWindow`. A press on a moving list catches it and is no tap.

It ignores live `ui_scroll`: its spring, rubber band and settle use the compiled `UiScroll{}` and two `scroll_glide.h`
constants (`src/finger_scroll.cpp:46-73`, `:191-194`). Since those are generated from config.json they equal the
shipped values, but a customised `ui_scroll` does not reach it.

`TouchPan` (`src/touch_pan.h`, `.cpp`) turns a finger's drag on Android into the Scroll events iOS's UIKit backend
makes (`src/main_android.cpp:453`): past `kSlopPixels` the pointer is cancelled and the content follows the finger 1:1;
lifted at `kFlingMinSpeed` or faster it coasts with `kFlingDecayPerMs`; a finger on a coast stops it. A finger's drag
scrolls and never selects. It uses the same constants, not `ui_scroll`.

| key | value | source |
|---|---|---|
| `const:src/finger_scroll.h:29:kSlopPixels` | `10` | src/finger_scroll.h:29 |
| `const:src/finger_scroll.h:31:kFlingDecayPerMs` | `0.998` | src/finger_scroll.h:31 |
| `const:src/finger_scroll.h:33:kFlingMinSpeed` | `50` | src/finger_scroll.h:33 |
| `const:src/finger_scroll.h:35:kVelocityWindow` | `0.1` | src/finger_scroll.h:35 |

### Tap slop

A press that moves more than `kTapSlop` logical pixels is a drag, not a tap: for a tap ending prompt editing on a
touch screen (`watchTap`, `src/frame_host.cpp:2509-2533`), and for a finger's tap outside a modal card, which dismisses
it as Escape does (a mouse click outside does not) (`src/frame_host.cpp:2819-2832`). Each site has its own copy.

| key | value | source |
|---|---|---|
| `const:src/frame_host.cpp:2509:kTapSlop` | `10` | src/frame_host.cpp:2509 |
| `const:src/frame_host.cpp:2821:kTapSlop (outside tap)` | `10` | src/frame_host.cpp:2821 |

## Per platform differences

| Item | macOS | Linux | Windows | iOS / iPadOS | Android |
|---|---|---|---|---|---|
| Prompt width | `prompt_style.width` | same | same | iPhone: same; iPad: `tablet_edge` sides | by smaller side: phone or tablet |
| Toggle zoom and fade | animated | at once | at once | no overlay | no overlay |
| Transition activity | yes (`ui_flags.foreground_priority`) | no | no | no | no |
| Finger scrolling | trackpad pixels | wheel/touch as Prax gives | as Prax gives | UIKit pans | `TouchPan` |
| Phone AI list | none | none | none | `FingerScroll` (iPhone) | `FingerScroll` (phone) |
| Tap slop rules | mouse: none | mouse: none | mouse: none | touch | touch |

Everything else in this part (cursor, lamps, caret, pulses, nudge, prompt faces) is the same shared code on all five.

## Disagreements

- Prompt fill: `"#272728"` at config.json `prompt_style.fill` vs `0x303030` at src/window_app.h:96.
- Prompt width: `98` at config.json `prompt_style.width` vs `kPromptPercent = 82` at src/style.h:74 (used by
  src/window_app.h:97).
- Prompt text peak: `1.8` at config.json vs `textPeak = 1` at src/window_app.h:100.
- Caret gap and offset: `caret_gap 2`, `caret_offset_y 2` at config.json vs `caretGap = 0, caretOffsetY = 0` at
  src/window_app.h:101.
- Caret seconds: `1.8` at config.json vs `1.5f` at src/window_app.h:102 and `style.get("caret_seconds", 1.5)` at
  window.star:29.
- Caret fall ratio: `2` at config.json vs `0.5f` at src/window_app.h:103 and `style.get("caret_fall_ratio", 0.5)` at
  window.star:32.
- Prompt pulse description: docs/policy.md:1168 says the pulse "rises for two thirds of the moving part" and falls over
  `caret_fall_ratio` times the rise "(default 0.5)" vs config.json `caret_fall_ratio 2` (rises one third, falls two
  thirds).
- Glyph timing: `glyph_seconds 0.133333`, `glyph_stagger 0.018333` at config.json vs `0.4f`, `0.055f` at
  src/window_app.h:263.
- Person flash: `person_flash_seconds 0.15` at config.json vs `0.45f` at src/window_app.h:264.
- Nudge struct defaults: `seconds = 1.2`, `dark = 0.22` at src/scanner_glow.h:183-184 vs config.json
  `scanner_nudge_seconds 0.3`, `scanner_nudge_dark_seconds 0.055` (the struct defaults are never reached:
  `scannerNudge`, src/view.cpp:5976-5981, always passes the style's).
- Nudge dark length: comments at src/window_app.h:274-275 and src/scanner_glow.h:176-178 say the dark is "the nudge
  sound's length: sounds.nudge duration_ms, 220 ms shipped" vs config.json `scanner_nudge_dark_seconds 0.055`
  (`sounds.nudge.duration_ms` is 220).
- Afterglow default: `decay = 0.7` at src/scanner_glow.h:85 vs `ui_style.scanner_decay_seconds 0.35` at config.json
  (struct default never reached).
- Pulse floor key: the comment at src/scanner_glow.h:224 names "ui_style scanner_pulse_floor"; the window reads
  `transcript_style.scanner_pulse_floor` (src/window_app.cpp:665), and config.json has neither.
- Finger fling rest: the comment at src/finger_scroll.h:11 says a fling "comes to rest when slower than ui_scroll's
  settle_speed" vs code src/finger_scroll.cpp:185, which stops below `kFlingMinSpeed` (50).
- FingerScroll vs live policy: src/finger_scroll.cpp:46-73, :194 use compiled `UiScroll{}` and
  `scroll_glide.h` `kSettlePixels`, `kSpringMaxSeconds`, not the live `ui_scroll`.
- Dead duplicates: src/scroll_glide.h:52-66 repeat every `ui_scroll` value (they agree today); only `kSettlePixels`
  and `kSpringMaxSeconds` are read, by finger_scroll.cpp.
- Credits check cursor: AGENTS.md "Out of credits with a reset time..." says "the red cursor pulsing while it runs" vs
  code (src/cursor.cpp `CreditsCheck` -> `None`) drawing no cursor, which AGENTS.md "Out of credits is a status display
  with no cursor" also says.
- Session light comment: src/view.h:313 says "grey stopped, blue at work, red down" vs code: Working draws
  `cursor_working_*` (hue 62, amber), only Busy is blue (src/view.cpp:7298-7299).
- Idle cursor colour: config.json `cursor_idle_lightness/chroma/hue` (0.5, 0.15, 262, a blue) vs code: the Idle cell
  is drawn in `prompt_style.fill` (src/view.cpp:805-818, activity 0) and the Idle session light in `tab_style.ink`;
  `cursor_idle_*` is read only by `cursorFill` for Idle, which nothing calls for Idle.
- Busy dim colour and credits-check breath: config.json `cursor_busy_dim_*` (0.66, 0.1, 235) and the CreditsCheck dim
  offsets (`- 0.20f`, `- 0.06f`, src/view.cpp:766-767) are reached only at breath levels below the top, and every
  caller passes level 0 for Down only or `kBreathLevels - 1` (src/view.cpp:5632, :7299): they are never drawn.
- Cursor comment vs drawing: src/cursor.h:13 calls Busy "pulsing light blue"; the strip is the scanner ink
  (`tab_style.selected_fill`) for Busy and Working alike, and the "breathe" of `kBreathLevels` is not used by the strip.

## Undetermined

- What Prax does for wheel, trackpad and finger scrolling of the transcript and help sheet (its own deceleration,
  rubber band and bounce): Prax is outside this repository; nexus sets no values for them (looked at src/view.cpp
  scroller setup, src/scroll_glide.h, src/touch_pan.h).
- UIKit's pan deceleration rate on iOS for the transcript: in Prax's UIKit backend (fork branches named in
  src/touch_pan.h), not here.
- `NSAnimationContext.currentContext.duration` at run time, which may lengthen the transition activity beyond its
  floor (src/platform_mac.mm:266).
- Display headroom per machine, which decides whether any HDR peak (text_peak, caret_peak, scanner_peak) is visible:
  reported by Prax at run time (`prUiDisplay(ui).headroom`).
- Whether `scaleOverlay` succeeds on a given macOS window server (src/platform_mac.mm:481); on failure the toggle
  fades without zoom.
- The tab label role's em size used for session lights (`kTabRole` = MonoNum, src/view.cpp:171) comes from the kit
  theme built from `ui_style` sizes (another part); its exact point size was not traced.
- How the Reduce Motion preference is read on Linux and Windows (`prUiUserPreferences`, Prax).
