# 3. Window chrome, text roles and glyphs

This part is the window on each platform, the canvas and theme, the tab strip, the clock, the text scale, the faces
and text roles, and the glyphs and icons. It owns `ui_colors`, `ui_fonts`, `ui_palette`, `tab_style`, `tab_labels`,
`clock`, `overlay_opacity`, the chrome flags of `ui_flags` and the `ui_style` keys no other part owns. Other parts own
the transcript (4), the prompt and caret (5), the knight rider bar (6), cards and menus (7), motion (8), sounds (9),
keys (10) and the toolkit's own behaviour (11).

Terms: the **overlay** is the desktop window by default, a borderless panel over the whole screen shown and hidden by
a hotkey. The **description** is what `window.star` answers to `describe`. The **canvas** is the background under
everything. The **header** is the **strip row** (tabs and clock) and, under it, the **divider** across the whole width.
The **pill** is the rounded fill behind the selected tab. A **group** is a run of tabs of related kinds (dashboards,
AIs, terminals), each its own strip. The **idiom** is `"desktop"`, `"pad"` or `"phone"`.

## 3.1 How a value reaches the window

A linked window takes the server's applied client bundle when available (#1701). The window validates it locally,
writes an accepted bundle atomically and keeps the person's own settings on top. A refusal leaves the previous
bundle in place. A local apply during the link takes precedence until reconnect. Older peers can continue without
bundle exchange.

1. `policy/rules/config.json` holds the shipped values. `window.star` copies `ui_style`, `ui_colors`, `ui_palette`,
   `ui_fonts`, `ui_flags`, `clock`, `tab_style`, `show_tabs`, `reorder_tabs` and `overlay_opacity` into the
   description unchanged, and adds `clock_text` (3.8) and `tab_titles` (3.7.5).
2. The window checks each value. A key of `ui_style`, `ui_colors`, `ui_text`, `ui_keys`, `ui_flags`, `ui_fonts` or
   `ui_scroll` that this build's `config.json` did not ship is refused (the retired `ui_flags.hide_on_blur` alone is
   allowed and ignored). Every `ui_style` value is a number from 0 to 4096, narrower where stated. A refused
   description keeps the last good one, and the window draws nothing about it: the reason goes to the log and to the
   AI that asked for the change only (R220; words in 2.7).
3. The built-in fallbacks of the seven `ui_*` groups are generated from `config.json` at build time. `tab_style`,
   `prompt_style`, `transcript_style`, `overlay_opacity` and the clock's names have hand-written C++ fallbacks
   (`src/window_app.h`), reached only when the policy gives no value (for instance, `TabStyle::fill` falls back to
   `#1b1b1b` vs shipped `#000000`, and `window.star` defaults `caret_seconds` 1.5 and `caret_fall_ratio` 0.5 vs shipped
   1.8 and 2); `ui_*` groups also reject unknown or bad keys by name (`"<group>.<key> is no setting the window knows"`
   or `"has a value the window cannot take"`, 1.5).

Read once at launch: `ui_flags.overlay_blur`, `ui_flags.overlay_accessory`, `ui_style.window_width` and
`window_height`. Everything else here is live.

## 3.2 The whole window, per platform

Sizes are points at k = 1.

### 3.2.1 Desktop overlay (macOS, Windows, Linux; the default)

After the hotkey the whole screen, menu bar or taskbar included, is nexus; nothing behind shows through.

```
+--------------------------------------------------------------+ screen edge
|  (Sprint)  Rowan   Claude   ~/src       Fri 5 Dec 10:45 AM   | strip row
| ============================================================ | divider
|                                                              | footer_padding
| .----------------------------------------------------------. |
| | transcript panel (4): replies left, person's bubbles right| |
| '----------------------------------------------------------' |
|                                                              | footer_padding
| .----------------------------------------------------------. |
| | prompt (5)                                               | |
| '----------------------------------------------------------' |
+--------------------------------------------------------------+
```

- `(Sprint)` is the selected tab: a pill behind white bold text; the others have no fill and grey text. Order: the
  dashboards group, then the AIs, then the terminals.
- Header height: `tab_style.height` × k + `ui_style.strip_border_height` + `ui_style.tab_divider_height` = 55 at k = 1.
- The panel and the prompt are `prompt_style.width` percent wide, centred (5). The panel stands
  `ui_style.footer_padding` × k under the divider while its content fits; once it overflows, its top meets the
  divider (corners: 3.9).
- A dashboard's page or a terminal fills everything under the header.

### 3.2.2 Desktop normal window (`--windowed`)

The same content in an ordinary opaque window with the system's title bar ("nexus"), opened centred at
`ui_style.window_width` × `window_height` (1000 × 780) and resized like any window. Escape does nothing to it.

```
.--------------------------------------------------. system title bar
|  (Sprint)  Rowan   Claude   Fri 5 Dec 10:45 AM   |
| ================================================ |
|  .--------------------------------------------.  |
|  | transcript panel                           |  |
|  '--------------------------------------------'  |
|  .--------------------------------------------.  |
|  | prompt                                     |  |
|  '--------------------------------------------'  |
'--------------------------------------------------'  1000 x 780 at launch
```

### 3.2.3 iPad (iPadOS; Android tablets alike, without the "+")

The system's status bar, with its own clock, is on top. Inside the safe area the strip starts at
`ui_style.tablet_edge` from the left, the edge the transcript and prompt share. No clock in the header. On iPadOS a
"+" after the last tab opens a terminal. At `default_zoom_mobile` (0.8) the header is 44.6 tall.

```
.--------------------------------------------------.
| 9:41  Fri 5 Dec                        (system)  | status bar, outside nexus
|  (Sprint)  Rowan   Claude   +                    | first tab at tablet_edge
| ================================================ |
|  .--------------------------------------------.  | tablet_edge each side
|  | transcript panel, replies full width       |  |
|  '--------------------------------------------'  |
|  .--------------------------------------------.  |
|  | prompt                                     |  |
|  '--------------------------------------------'  |
'--------------------------------------------------'
```

### 3.2.4 iPhone (iOS; Android phones alike)

No tab strip. The app opens on a list of tabs, one large row each, then the policy's rows (`New terminal` while one
can be opened, `Hide mode`), with a microphone at the bottom. A tap opens that tab full screen under a back bar with
a chevron and the tab's title centred (7 owns the list and the back bar).

```
.--------------------------.        .--------------------------.
| 9:41           (system)  |        | 9:41           (system)  |
|   Sprint                 |        |  <        Rowan          | back bar
|   Rowan                  |  tap   |--------------------------|
|   Claude                 | -----> | transcript, full width   |
|   New terminal           |        | .----------------------. |
|   Hide mode              |        | | prompt               | |
|        ( Talk )          |        | '----------------------' |
'--------------------------'        '--------------------------'
```

Build this: with a hardware keyboard, Tab and Enter reach and open a list row (11.3), a tab key (`tab_1` ... `tab_10`)
closes the list and shows that tab, and Escape with nothing open in a tab goes back to the list (R019).

### 3.2.5 Edge cases

- **No tabs yet**: no tabs, but with a clock the header still draws: a filler pushes the clock right and the divider
  draws under it. The window's middle says the link's state (2).
- **Many tabs, no notch**: tabs keep their full width and scroll together in the space left by the clock.
  Selecting a tab or resizing the lane reveals the selection (#1911). For a notch see 3.7.4.
- **Long names**: an AI's name is at most 64 characters of letters, digits, `-`, `_` and `.`. A terminal's title is
  its shell's, of any length; a tab title over 512 bytes refuses the whole description. An untitled terminal's tab is
  blank.
- **Phone title too long**: cut with "…" to fit between the chevron's room on both sides.

## 3.3 The overlay window

nexus shows it on macOS, Windows and Linux unless started with `--windowed`: one window, made hidden at launch, shown
and hidden by the hotkey (10). It is a borderless panel above other apps, on every Space and beside fullscreen apps,
covering the whole screen, with no Dock icon (R002); how each platform makes it is 11.13. Fixed: title "nexus", a
transparent surface that asks for HDR (the toolkit uses the display's range), made hidden.

| key | value |
|---|---|
| `ui_flags.overlay_blur` | `false` |
| `ui_flags.overlay_accessory` | `true` |
| `overlay_opacity` | `1` (0 to 1) |

- Backdrop transparent, or blurred with `overlay_blur` (per platform, 11.13; Linux has none). With
  `overlay_accessory` the app has no Dock icon or taskbar button (11.13).
- The canvas is `ui_colors.background` at alpha `overlay_opacity`: at 1 nothing behind shows through (R001). Both
  built-in fallbacks are 1 too. With `ui_flags.opaque_history_backdrop` (shipped `false`) the transcript area is
  painted `background` at full alpha whatever the opacity. The strip row's fill ignores `overlay_opacity`.
- At launch, while hidden, and at each show it is given the whole screen: on macOS the full frame of the screen under
  the pointer (else the main screen), menu bar included, with the system's order-in and order-out animation off; on
  Windows the monitor under the pointer, taskbar included; on Wayland the Fullscreen state, or a layer surface over
  the output where wlr-layer-shell exists. When the screen cannot be given it covers the work area and one line goes
  to stderr. Its corners are the screen's.
- On macOS, the show zooms and fades in and the hide zooms and fades out (R006); Windows and Linux show and hide
  instantaneously (`src/main.cpp:348`). Part 8 owns the motion and its keys.

## 3.4 The normal window (`--windowed`)

The toolkit's normal role with the system's decoration (11.13): title bar "nexus", the system's corners and shadow,
opened visible and centred (fixed), at `ui_style.window_width` `1000` × `ui_style.window_height` `780` (each at least
100). The canvas is `ui_colors.background`, opaque. Escape does nothing to it and it is a regular app (hiding and
the accessory presence are the overlay's). A `--screenshot` with `--windowed` and no size draws a `window_width` ×
`window_height` frame.

nexus sets no minimum window size on any platform. A `--windowed` window can be resized down to the system's own least
size (on Windows, the width of the title bar's buttons; on macOS and Linux, none of nexus's choosing). `window_width`
and `window_height` are only the size it opens at. The layout has no minimum: widths are percentages, and the knight
rider bar keeps at least one lamp (6).

## 3.5 The phone and tablet window (iOS, iPadOS, Android)

| key | value |
|---|---|
| `ui_style.tablet_edge` | `20` (at most 200; not × k) |
| `ui_flags.mobile_full_width_replies` | `true` |
| `ui_style.default_zoom_mobile` | `0.8` |
| (fixed) tablet threshold | 600 logical pixels |

- The window fills its scene or activity whatever size it asks for (`window_width` × `window_height`). Opaque
  (fixed); no overlay, hotkey or `overlay_opacity`. Content starts inside the safe area.
- Layout follows the form factor, never the operating system (R013). iOS and iPadOS take UIKit's idiom; `--idiom
  phone|pad` overrides it. Android is `"pad"` when the window's smaller side reaches the threshold, else `"phone"`.
- No clock (R014). The phone has no strip: `window.star` sets `show_tabs` and `reorder_tabs` false there.
- **Tablet edge** (`"pad"`, R016): the prompt and transcript column stand `tablet_edge` in from each side (the
  prompt's width becomes `100 × (width − 2 × edge) / width` percent in place of `prompt_style.width`), and the first
  tab's left margin is the same edge.
- **Full width** (R073): with `mobile_full_width_replies`, the AI's replies and the person's bubbles take the whole
  column in place of `transcript_style.reply_width` and `ui_style.person_bubble_max_percent`. Never on a desktop.
- **The "+"**: iPadOS only (fixed). With a hardware keyboard its key is `open_terminal` (Command-T).
- `ui_flags.mobile_top_dialogs` is 7's, `mobile_tap_ends_editing` 10's.

## 3.6 Canvas, theme and palette

The theme is the toolkit's Studio theme, Dark variant, for the window and a terminal's first frame (fixed). nexus
fills these palette slots from its settings (fixed wiring): `bg0` the canvas (`ui_colors.background`, at
`overlay_opacity` in the overlay); `bg1` the strip (`tab_style.fill` at `tab_style.opacity`); `bg2` a tab under the
pointer (`ui_colors.control_hover`); `line2` (`ui_colors.control_divider`); `text1`, `text3`, `text4`
(`control_ink`, `control_muted_ink`, `control_faint_ink`); `text2` and `textSelection` (`prompt_style.ink`,
`selection`, 5); `textInverse` (`message_card.ink`, 7); and the tones `axisX` chat, `axisW` person, `axisY` notice,
`axisZ` status (`transcript_style.ink`, `person_ink`, `notice_ink`, `status_ink`, 4).

`ui_palette` (shipped `{}`) maps a slot to `#RRGGBB` or `#RRGGBBAA`, applied last, alpha included. Allowed slots:
`accent`, `accentWeak`, `textSelection`, `accentText`, `accentHover`, `accentPress`, `success`, `warning`, `danger`,
`bg0`–`bg4`, `bgViewport`, `line1`–`line3`, `text1`–`text4`, `textInverse`, `hudFill`, `hudBorder`, `axisX`–`axisW`;
any other refuses the description. Slots nexus does not fill keep the values in 11.10.

**ui_colors** (each `#RRGGBB`; any other key is refused):

| key | value | use |
|---|---|---|
| `ui_colors.background` | `#0c0f13` | canvas (`bg0`) |
| `ui_colors.output_border` | `#282a2e` | the panel's outline |
| `ui_colors.control_hover` | `#303030` | `bg2` |
| `ui_colors.control_divider` | `#373737` | `line2`; the divider's top rule |
| `ui_colors.control_ink`, `control_muted_ink`, `control_faint_ink` | `#f3f3f3`, `#9e9e9e`, `#8c8c8c` | `text1`, `text3`, `text4` |
| `ui_colors.clock_ink` | `#f3f3f3` | the clock |
| `ui_colors.connecting_ink` | `#ffffff` | the connecting line (8) |
| `ui_colors.image_copy_flash` | `#ffffff` | successful image copy (4, 9.5) |
| `ui_colors.table_highlight_ink` | `#0c0f13` | highlighted table text (4) |
| `ui_colors.find_match`, `find_current` | `#5c4a12`, `#c77a1a` | find fills (4, 7) |
| `ui_colors.credits_fill`, `credits_outline`, `credits_ink` | `#831a18`, `#ea3d38`, `#ffffff` | out-of-credits bubble (4) |
| `ui_colors.switch_fill`, `switch_outline`, `switch_ink` | `#1479b0`, `#5cb4ef`, `#ffffff` | switch bubble (4) |

## 3.7 The tab strip

The row holding the tabs, any group captions, the iPadOS "+" and the clock, with the divider under it. Every page is
one tab; the strip shows which exist and which one shows. It shows while `show_tabs` is true.

| key | value |
|---|---|
| `show_tabs`, `reorder_tabs` | `true`, `true` |
| `tab_style.fill`, `opacity` | `#000000`, `1` (0 to 1) |
| `tab_style.height` | `52` (12 to 256) |
| `tab_style.ink`, `weight` | `#999999`, `400` (100 to 900) |
| `tab_style.selected_fill`, `selected_opacity` | `#86c5ff`, `0.5` (0 to 1) |
| `tab_style.selected_ink`, `selected_weight` | `#ffffff`, `700` (100 to 900) |
| `tab_style.selected_radius` | `8` (0 to 64) |
| `tab_style.reserve_width` | `true` |
| `tab_style.divider` | `#686868` (built-in, not shipped) |
| `tab_style.tab_height` | `42` (10 to 256) |
| `tab_style.gap`, `leading` | `8`, `22.4` (0 to 128 each; built-in, not shipped) |
| `ui_style.strip_border_height`, `tab_divider_height` | `1`, `2` (not × k) |

### 3.7.1 Layout, left to right

1. **Header**: `tab_style.height` × k + `strip_border_height` + `tab_divider_height`, taller beside a notch. There is
   one when the window has a tab, a clock or a notch.
2. **Strip row**: the header less the divider, filled with `tab_style.fill` at `tab_style.opacity`.
3. **Groups**: `dashboards` (kind `dashboard`), `ais` (`ai`), `terminals` (`terminal`), in that order, with no gap
   between; a fork orders and assigns them with `tab_groups`. A group of extension tabs only gets its name before its
   tabs when there is more than one group, in BodySmall, status tone (fixed); vanilla has none.
4. **Each tab**: its title (3.7.5) on one line, centred vertically; active `kSelectedTabRole` in `selected_ink`,
   others `kTabRole` in `ink` (3.11). Height: the smaller of `tab_height` and `height`, × k: 42 (5 pt top/bottom margin inside the 52 pt strip; a tab carrying the
   account caption takes `height`, only with `centered_account_menu` false; vanilla ships it true). Width: with
   `reserve_width`, the title in the wider of the two tab faces plus the toolkit's padding (11.6), so selecting never
   changes a width; else its current face. Left margin: the first tab's `leading` × k (`tablet_edge` on a tablet),
   later tabs' `gap` × k.
5. **Scrolling**. All groups and the optional "+" scroll together in the space left by the clock.
   Use measured tab bounds to reveal the selection and keep the trailing drop target reachable.
6. **The "+"** (iPadOS, while a terminal can be opened): a Ghost large button reading "+" (11.4) that opens a terminal.
7. **The clock** (3.8).
8. **The divider**: `tab_divider_height` of `tab_style.divider`, over the panel's top edge; with a strip row, a top rule
   `strip_border_height` thick in `ui_colors.control_divider` under tabs and clock alike. Build this: the eye sees a
   1-point `#373737` line over a full 2-point `#686868` band (in v1.0.35, `Part::TabDivider` puts the 1 px top border
   inside a 2 px box, leaving 1 px of `#686868` visible, and `main.cpp` subtracts `+ 1` for board `initialExtent.y`).
   A terminal's room is the window less the whole header.

### 3.7.2 Tab states

| state | what shows |
|---|---|
| Rest | No fill; `ink`, `weight`. |
| Hover, press | `bg2` on hover, `bg3` pressed (11.6). Build this: both fills take the pill's shape, `tab_style.selected_radius` × k on every corner (R020). A press focuses the tab and a click selects it at once, on the input event; a press that slides becomes a drag. |
| Selected | The pill: `selected_fill` at `selected_opacity`, every corner `selected_radius` × k, the tab's size, no bottom border (fixed); `selected_ink`, `selected_weight`. Over the black strip it reads about `#43627f`. |
| Just selected | The pill flashes, then breathes (8 owns it); steady with idle animations off, Reduce Motion, or on battery after the idle time. |
| Selected by a key | Until the pointer moves or presses, every other tab's fill is cleared (fixed). |
| Focused | Focus never rests on a tab but the active one. The keyboard focus ring is 11.3's. Build this: the ring follows the pill's corners, `selected_radius` × k plus its offset (R020). |
| Dragged | With `reorder_tabs`, within its group (11.6); a drop in another group leaves it in place. Escape cancels the drag (10.11). |
| Menu open | The selected AI tab and its session menu draw as one shape, rounded where they join (R138; 7). |

No tab carries a dot or other attention mark (R012). A tab change plays `sounds.tab` (9). A click on the dashboard tab,
selected or not, takes its page home.

### 3.7.3 Keys of the tab strip

Every tab action has a key (R019); 10 owns the chords. Command is Alt off macOS.

| action | key |
|---|---|
| Select tab 1 to 10 | `tab_1` ... `tab_10` (Command-1 ... Command-0); the shown dashboard's own number takes it home |
| Previous, next tab | `tab_navigation` (Command-Left, Command-Right, R168) moves one tab per press across groups, including with the menu open. Wrap at both ends unless `tab_navigation_wrap` is false. Holding the key leaves the selection in place after that step (2026-12-17, supersedes R166) |
| Within a focused strip | Left, Right once per press (11.6) |
| Move the tab | `tab_reorder` (Command-Shift-PageUp, PageDown) |
| Open a terminal | `open_terminal` (Command-T, R170) |
| Close | With `close_tab` (Command-W) a terminal or pending new page closes at once. Archive a session with live siblings or clear the last session. Ask first when dirty (R148, R149, R221) |
| Undo terminal close | `reopen_terminal` (Command-Shift-T) restores the latest running local shell in its old position. Keep up to 16 for 600 seconds by default. Remote shells close immediately |
| New session | `new_session` (Command-N) |
| Session menu | a click on the selected AI tab (R139), or Command-Up, Command-Down (R167); 7 owns it |

### 3.7.4 Notch lanes (macOS only)

| key | value |
|---|---|
| `ui_flags.notch_aware` | `true` |
| `ui_style.notch_margin` | `12` |
| `ui_style.notch_min_lane_width` | `280` |

Each frame the window reads the camera housing from the screen's safe area and sends it to the policy as `ui.notch`.
With `notch_aware` and the housing over the strip, the header splits: tabs in a left lane ending `notch_margin` × k
before the housing, scrolling sideways, with the selected tab scrolled into view whenever it or the lane's width
changes; the clock in a right lane starting the same margin after it, right-aligned and clipped. The row is as tall as
the strip or the housing, whichever is taller (split rules fixed).

```
| Sprint  Rowan  Claude  zs> |  [ camera housing ]  |  Fri 5 Dec 10:45 AM |
```

When either lane would be narrower than `notch_min_lane_width` × k, the header moves below the housing: an empty band
as tall as the housing, then the strip, its tabs scrolling sideways. Other platforms measure no notch.

### 3.7.5 Tab labels

| key | value |
|---|---|
| `tab_labels` | `{"sprint": "Dashboard"}` |

The window sends each tab's `kind` (`"ai"`, `"dashboard"`, `"extension"`, `"terminal"`) and `label`; `window.star`
returns the titles as `tab_titles` (when `centered_account_menu` is true or `tab_labels` is set, both so in vanilla;
else the window uses the label).

- **AI tab**: the AI's name alone, as the person named it, with one session or many, on every platform. Nothing is
  appended, prefixed or substituted (no session name, number, count, model, account or state), and switching the
  session shown changes nothing in the strip (R142). A second AI of one product shows as "Claude 2".
- **Only the person creates sessions (R267, superseding R242)**: a new session of an AI comes from the person alone,
  with Command-N or by typing `/new` with an optional name (10.3). No AI tool or driver message opens a sibling
  session. `nexus_session_open` is retired (v1.0.52,
  PR #1136), and the server treats the old `session-open` driver message as an unknown kind and skips it.
- **Other tabs**: `tab_labels[kind]` when present, else the label: the server's dashboard name, the shell's terminal
  title, an extension's own. `tab_labels.sprint` never applies in vanilla (no tab has kind `"sprint"`); a person's
  `tab_labels.dashboard` would rename the dashboard.

## 3.8 The clock

The local date and time at the strip's right end on a desktop, since the overlay covers the menu bar. macOS, Windows
and Linux show it; iOS, iPadOS and Android never do, their system shows one (R014; fixed per platform).

| key | value |
|---|---|
| `clock.visible` | `true` |
| `clock.format` | `"{weekday} {day} {month} {hour12}:{minute} {ampm}"` |
| `clock.weekdays`, `months`, `am`, `pm` | 2 owns the words (7 and 12 entries; each at most 64 bytes) |
| `ui_style.clock_size` | `28` |
| `ui_style.clock_margin_left`, `clock_margin_right`, `clock_offset_y` | `16`, `22.4`, `0` |
| `ui_colors.clock_ink` | `#f3f3f3` |
| (fixed) clock tick | 1 second |

Each tick and each frame the window reads the local calendar (system time zone and daylight saving), asking for a
frame when it changed and the window is visible, and on a desktop sends `ui.clock`: weekday (Sunday 0), day, month
(from 1), year, hour 0–23, minute, second. `window.star` answers `""` when `ui.clock` is absent or `clock.visible` is
false; otherwise it fills `clock.format`: `{weekday}`, `{day}`, `{month}`, `{year}`, `{hour12}` (12 for 0 and 12),
`{hour24}`, `{minute}` and `{second}` (two digits), `{ampm}` (`am` before noon, else `pm`). Vanilla:
`Fri 5 Dec 10:45 AM`. The result, `clock_text`, is at most 256 bytes; empty draws no clock.

Look: one line, clipped, never wrapped; role Meta (fixed) at `clock_size` × k, UI face, `ui_style.normal_weight`,
`clock_ink`; margins left, right and top (`clock_offset_y`) × k; centred vertically on the strip. No shape, no input.
The same names write the out-of-credits reset time (2 owns `ui_text.credits_resets_at`).

## 3.9 Corners

Every shape nexus draws has rounded corners, and where two shapes join their edges round as one (R020).

| shape | corners |
|---|---|
| Selected tab pill; tab hover and press fills; focus ring | `tab_style.selected_radius` × k (3.7.2) |
| The "+" button | Build this: `tab_style.selected_radius` × k on every corner, its hover and press fills alike (R020). |
| Strip row | Build this: its two lower corners round at `tab_style.selected_radius` × k over the canvas; its upper corners lie on the window's edge (R020). |
| Divider and its top rule | Build this: each ends in a full round (radius half its thickness), stopping `tab_style.selected_radius` × k in from each side where the strip row's corners begin (R020). |
| Transcript panel | `transcript_style.radius` × k (4). Build this: while it overflows and meets the divider, its upper corners stay `transcript_style.radius` × k, the canvas showing in the corners under the divider (R020). |
| Overlay; `--windowed` | the screen's; the system's (11.13) |

## 3.10 Text scale

| key | value |
|---|---|
| `ui_style.zoom_step` | `0.1` (0.01 to 1) |
| `ui_style.zoom_min`, `zoom_max` | `0.5` (0.1 to 1), `2` (1 to 8) |
| `ui_style.default_zoom_desktop` | `1` (within min..max) |

k (the glossary's) is one scale for every tab; every size, gap and radius "× k" scales together (R171). A saved scale
outside the range is held to it. Keys: `zoom_in`, `zoom_out` (Command-=, Command-Shift-+, Command--; 10); no reset key
(R210; 10.10). Not scaled: `tab_divider_height`, `strip_border_height`, `tablet_edge` (and in v1.0.35 `ui_style.prompt_border_width` and
`ui_style.output_border_width` on `Part::Transcript`, even though tables and attachment frames scale `output_border_width × k`).
A terminal's cells are `ui_style.terminal_size` × k.

## 3.11 Faces and text roles

`ui_fonts.ui` and `ui_fonts.mono` ship `""`: the system's UI and mono faces (per platform: 11.10; the default family is
the system UI, fixed). A name in `ui` replaces the face of every role but Mono; a name in `mono` replaces Mono's and
the terminals'. Fallback fonts (emoji, CJK) load on their own thread at launch.

Every role gets italic off, weight `ui_style.normal_weight`, letter spacing `ui_style.letter_spacing` and its mono flag,
then the overrides below; sizes × k. Wrapping and default tone are the toolkit's (11.10).

| role | size / line height | weight | at k = 1 |
|---|---|---|---|
| Body; BodyItalic (italic) | `body_size` / `line_pitch` | normal | 28 / 39.76 |
| Strong | as Body | `message_card.email_weight` (7) | 700 |
| Title | `title_scale` × Body's | `heading_weight` | 37.8 / 53.68, 700 |
| Heading | `heading_scale` × Body's | `heading_weight` | 32.2 / 45.72, 700 |
| Display | `message_card.text_size` / × `display_line_height` | normal | 34 / 48.28 |
| BodySmall | `label_size` / × `small_line_height` | normal | 24 / 28.8 |
| Meta | `meta_size` / × `meta_line_height` | normal | 21 / 27.3 |
| Mono | `tool_size` / `tool_pitch`, mono | normal | 21.84 / 28.392 |
| `kSelectedTabRole`, `kTabRole` | as Body | `tab_style.selected_weight`, `weight` | 700, 400 |
| `kAccountRole` | as Body | `message_card.unselected_weight` (7) | |

The last three reuse the toolkit's MonoStrong, MonoNum and Caption slots but take the UI face; a table header's code
cell asks for MonoStrong and so draws in the UI face. Bold outside Strong (prompt Markdown with `prompt_style.bold`,
the help sheet) uses `ui_style.bold_weight`.

**Role per element** (fixed; tone after the comma, inverse is `textInverse`):

- **Body**: the whole-window line (notice, centred); dialog rows; the prompt (Strong with `prompt_style.bold`,
  BodyItalic italic, Mono code); the credits bubble after its first line; the phone voice text (centred).
- **Strong**: switch, compaction and bare `/name` heading bubbles (chat); the credits bubble's first line; the
  selected `/account` (and selector) row (inverse, centred). **`kAccountRole`**: the other `/account` (and selector) rows
  (inverse, centred). (The goal overlay uses `ui_style.bold_weight`, not Strong.)
- **Title**: phone list rows (chat); the connecting line (notice, centred, size `ui_style.connecting_text_size`).
- **Heading**: the phone title (chat, centred); the curly quote marks.
- **Display**: the selector heading and the sign-in, ask, lock and Disconnected cards (inverse, centred).
- **BodySmall**: group caption, find count, dashboard status, status line, prompt mic trouble line, phone small lines
  (status); an attachment problem (danger).
- **Meta**: the clock, account anchor and attachment captions (status); the bus label (chat).
- **Mono**: tool lines (status). **Tab faces**: tab titles; session menu rows (`kTabRole`).
- **Markdown**: code Mono; h1 Title; h2 and deeper Heading; strong Strong; emphasis BodyItalic; else Body.

## 3.12 Type metrics and other ui_style keys

| key | value |
|---|---|
| `ui_style.body_size`, `line_pitch` | `28`, `39.76` (each at least 1) |
| `ui_style.label_size`, `meta_size` | `24`, `21` |
| `ui_style.tool_size`, `tool_pitch` | `21.84`, `28.392` (pitch at least 1) |
| `ui_style.terminal_size` | `21` |
| `ui_style.title_scale`, `heading_scale` | `1.35`, `1.15` |
| `ui_style.small_line_height`, `meta_line_height`, `display_line_height` | `1.2`, `1.3`, `1.42` |
| `ui_style.normal_weight`, `heading_weight`, `bold_weight` | `400`, `700`, `700` |
| `ui_style.letter_spacing` | `0` |
| `ui_style.footer_padding` | `28` |
| `ui_style.action_width` | `80` (1 to 100) |
| `ui_style.output_border_width` | `1` |
| `ui_style.dashboard_retry_seconds` | `10` (at least 1) |

- The phone list and back bar have independent `ui_style` values (#1879). The list uses `phone_menu_gap` 9.94,
  `phone_menu_side` 39.76, `phone_menu_vertical` 19.88 and `phone_menu_row_height` 75.544. The conversation uses
  `phone_talk_bottom` 49.699997, `phone_back_edge` 19.88, `phone_bar_top` 9.94 and `phone_back_size` 87.472.
- `footer_padding` × k: above and below the prompt's footer, and the panel's gap under the divider at rest.
- `action_width`: the action row, percent of the window. `output_border_width`: the panel's outline in
  `ui_colors.output_border`; 0 hides it. `dashboard_retry_seconds`: the wait before the dashboard asks again after a
  failed load.

Owned elsewhere: `connecting_text_size`, `code_line_height`, `quote_line_pitch`, `list_column_em`, `entry_gap`,
`bubble_padding_x`/`_y`, `bubble_max_percent`, `person_bubble_max_percent`, `column_inset`,
`transcript_selection_opacity`, `credits_outline_width`, `sessions_kept_per_tab` (4); the prompt's and caret's keys
(5); cursor and scanner keys (6); selector, account and dialog keys (7); `highlight_*`, `glyph_birth_spacing`,
`scroll_page_fraction` and the overlay motion keys (8); `notification_interval_seconds` (10). Other `ui_flags` keys are
7's or 10's.

Built-in constants nothing reaches (each fixed): the unit 28 the built-in fallbacks are written in; the tab size 26
(unshipped fallback `tab_height` 45.5 = 1.75 × 26; vanilla ships `tab_style.height` 52 and `tab_height` 42); the terminal's base cell 21, divided out so the drawn cell is `terminal_size`; the
bubble padding across 1.07 × 28; the tool gap 0.3 × 28. The Command key is the key left of the space bar: Command on a
Mac, Alt on a PC (10).

## 3.13 Glyphs and icons

Every glyph is fixed.

- **Quote marker** `│ `: starts each quoted paragraph from the parser; the transcript removes it and draws the quote's
  bar, and copy and quote-into-prompt remove it. A literal `│ ` in the source is swapped for `┃ ` while classifying
  only; `┃ ` is never drawn.
- **Thematic break**: Build this: a full-measure horizontal hairline rule with rounded ends (in v1.0.35, `chat_markdown.cpp` emits literal `────` text; see 4.4.1). **List marker**: `•` or `N.`, then ` ☑` or ` ☐` for a task, then a space; the marker
  columns set the hanging indent.
- **Remote image**: alt text and ` (address)` for an image whose address is not an absolute local path. Only
  `http://` and `https://` links are clickable.
- **Quote marks** `“` `”`: Heading spans, only with `quote_style.show_marks` (4; shipped off).
- **Ellipsis** `…`: ends a menu row, dialog row, session name or field cut to fit, between whole characters; if only
  the ellipsis fits it stands alone, if not even that the text is empty. The goal's last fitting line ends with it,
  trailing spaces removed. The phone title keeps what fits, then it. The voice tail is it plus the reply's last
  280 bytes. A tool line is cut at the last whole character that fits, with no mark.
- **`+`**: after the find count when the match list is capped (2 owns `ui_text.find_count`); the iPadOS new-terminal
  button; and the knight rider bar's little grey `+<N>` `CaptionBubble` overflow pill to the right of the lamps whenever
  active agent cells are clipped at the `2/3`-row (`66.666667%`, matching AI text) width cap (R245, R246, updating R093).
- **Secret mask** `••••••••` in place of a stored secret (7).
- Built elsewhere: `account_menu.mark` (7), `ui_text.attachment_more`, the "Account · " caption and the `/usage`
  separator (2), the help sheet's key caps (7, 10).

**Icons** are the toolkit's Studio icon kinds, drawn as 11.4 says (fixed per control): phone open-AI button
ChevronRight (Ghost, small); phone microphone Audio, Stop while listening (Primary, large); phone back ChevronLeft
(Ghost, large, icon only); prompt microphone Audio or Stop (Ghost, medium); attachment stamp Script, More while
loading, Alert when failed; account anchor ChevronDown at `meta_size` × k × `ui_style.account_chevron_scale`; account popover
row ChevronRight when it previews, else none, with the kit check on the current row (selection dialog rows have no
kit check; v1.0.35's toolkit `accountDialog` rows have none/check until migrated); tool chevron ChevronRight as a stroked path, shown by `transcript_style.tool_chevron` (4).
