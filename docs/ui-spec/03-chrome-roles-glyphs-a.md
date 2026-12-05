# 03. Window chrome, text roles and glyphs

Line numbers: v1.0.19 (tag `v1.0.19`, commit 8ed00239). Every value below is the shipped default of vanilla nexus. A
fork or a person's customization may change any of it.

This file is in two parts. This one, part A, is the window and its chrome. Part B,
[03-chrome-roles-glyphs-b.md](03-chrome-roles-glyphs-b.md), holds the faces and text roles, the type metrics of
`ui_style`, the glyphs and icons, and the constants of `src/style.h`.

Together the two parts cover the window itself on each platform (the overlay, the normal window, the phone and tablet window), the
canvas, the theme and palette, the tab strip and its tabs, the clock, the faces and text roles, the `ui_style` size and
layout keys no other part owns, every `ui_colors`, `ui_fonts` and `ui_palette` key, the chrome flags of `ui_flags`,
`overlay_opacity`, `tab_style`, `tab_labels`, `clock`, the constants of `src/style.h`, and the glyphs and icons.

Other parts own, and this part only names by key: the transcript (04), the prompt and caret (05), the state cursor and
the scanner (06), cards, menus and bars (07), motion, highlights and scrolling (08), sounds (09), and keys (10).

Table columns: `key` (a config path, `window.star:NAME`, or `const:file:LINE:what`), `value` (as in the source),
`source`, `configurable` ("yes" means a person changes it with the key in the first column; otherwise "not yet
configurable (C++)", at the place in the source column).

## Terms

- **Window**: the one native window nexus draws into. On a desktop it is the overlay (below) or, with `--windowed`, a
  normal window.
- **Overlay**: the desktop window by default: a borderless panel above other apps that covers the whole screen and is
  shown and hidden by a hotkey.
- **Description**: the data `policy/rules/client/window.star` returns for the window (its `describe` answer). The window
  checks it and draws from it.
- **Canvas**: the window's own background, painted under everything.
- **Header**: the band at the top of the window: the tab strip row, then the divider.
- **Tab strip**: the row of tabs in the header. A **tab** is one page: an AI, a dashboard, a terminal or an extension.
- **Divider**: the line under the tab strip row, across the whole width.
- **Pill**: the rounded fill behind the selected tab.
- **Group**: a run of tabs of related kinds (dashboards, AIs, terminals). Each group is its own strip.
- **k (text scale)**: one number, default 1 on a desktop, that multiplies every size, gap and radius marked "times k".
- **Idiom (form factor)**: `"desktop"`, `"pad"` (tablet) or `"phone"`, read by every phone and tablet rule.
- **Role**: a named text style of Prax's kit (Body, Title, Meta...) with a size, line height, weight and family.
- **Tone**: a named ink of the kit (chat, person, notice, status) that a role is drawn in.
- **Prax**: the UI library nexus draws with. Its source is not in the repository.

## How a value reaches the window

1. `policy/rules/config.json` holds the shipped values.
2. `window.star` `handle("describe")` copies the groups into the description unchanged: `ui_style`, `ui_colors`,
   `ui_palette`, `ui_fonts`, `ui_flags`, `clock`, `tab_style`, `show_tabs`, `reorder_tabs` and `overlay_opacity`
   (`window.star:905-931`). It adds `clock_text` (`_clock`, `window.star:5-24`) and `tab_titles` (`_titles`,
   `window.star:740-741`, used at `:950-951`).
3. `src/window_app.cpp` checks each value and stores it.
   - A key of `ui_style`, `ui_colors`, `ui_text`, `ui_keys`, `ui_flags`, `ui_fonts` or `ui_scroll` that this build's
     `config.json` did not ship is refused (`window_app.cpp:721-785`). The one exception is the retired
     `ui_flags.hide_on_blur`, allowed and ignored (`window_app.cpp:764`).
   - Every `ui_style` value is a number from 0 to 4096 (`window_app.cpp:794`), with the narrower ranges at
     `window_app.cpp:822-839`.
   - A refused description keeps the last good one.
4. The C++ fallbacks of the seven `ui_*` groups are generated from `config.json` when the build is configured
   (`cmake/ui_defaults.cmake` writes `nexus_ui_defaults.inc`; `src/ui_settings.h:15-56` includes it). They cannot
   disagree with `config.json`.
5. `tab_style`, `overlay_opacity` and the clock's names have hand-written C++ fallbacks (`TabStyle`,
   `window_app.h:51-58`; `style::kOverlayOpacity`; `UiClockNames`). They are reached only when the policy gives no value.

Read once at launch, before the window is made: `ui_flags.overlay_blur`, `ui_flags.overlay_accessory`,
`ui_style.window_width`, `ui_style.window_height` (`main.cpp:2276-2300`). Everything else here is read again each time
the description changes and shows at the next frame.

## The whole window, per platform

Every sketch shows vanilla at text scale 1 unless it says otherwise. Sizes are points. "k" is the text scale.

### Desktop overlay (macOS, Windows, Linux; the default)

What the person sees after the hotkey: the whole screen, menu bar or taskbar included, is nexus. Nothing behind shows
through. At the top is the header: the tabs from the left, the clock at the right end, and a line under both. Below it,
on an AI's tab, a rounded transcript panel holds the conversation, and under that the rounded prompt.

```
+------------------------------------------------------------------------------------+ screen edge
|  (Sprint)  Rowan   Claude   ~/src            ...            Fri 5 Dec 10:45 AM     | strip row
|=====================================================================================| divider
|                                                                                    | footer_padding
| .--------------------------------------------------------------------------------. |
| | transcript panel (04)                                                          | |
| |   the AI's replies on the left, the person's bubbles on the right              | |
| |                                                                                | |
| '--------------------------------------------------------------------------------' |
|                                                                                    | footer_padding
| .--------------------------------------------------------------------------------. |
| | prompt (05)                                                                    | |
| '--------------------------------------------------------------------------------' |
|                                                                                    | footer_padding
+------------------------------------------------------------------------------------+
```

- `(Sprint)` is the selected tab: a pill behind white bold text. The others have no fill and grey text.
- Tab order: the dashboards group, then the AIs, then the terminals (`window.star:_BUILTINS`, `:687-691`).
- Header height, at k: `tab_style.height` x k + `ui_style.strip_border_height`, then `ui_style.tab_divider_height`:
  80.8 + 1 + 2 = 83.8 at k = 1 (`view.cpp:2116`, `:2124-2126`).
- The transcript panel and the prompt are both `prompt_style.width` percent of the window wide, centred (05 owns the
  value). The panel's top stands `ui_style.footer_padding` x k under the divider while its content fits; once it
  overflows, its top meets the divider (`view.cpp:336-341`, flush top, see Disagreements).
- On a dashboard tab the page fills everything under the header (`boardExtent`, `view.cpp:1962-1964`). On a terminal
  tab the terminal fills it.

### Desktop normal window (`--windowed`)

The same content inside an ordinary window with the system's title bar, opaque, opened centred at
`ui_style.window_width` x `ui_style.window_height` (1000 x 780). The person resizes it like any window. Escape does
nothing to it.

```
.-------------------------------------------------------------. system title bar (Prax Normal role)
|  (Sprint)  Rowan   Claude              Fri 5 Dec 10:45 AM   |
|=============================================================|
|  .-------------------------------------------------------.  |
|  | transcript panel                                      |  |
|  '-------------------------------------------------------'  |
|  .-------------------------------------------------------.  |
|  | prompt                                                |  |
|  '-------------------------------------------------------'  |
'-------------------------------------------------------------'   1000 x 780 at launch
```

### iPad (iPadOS; Android tablets alike, without the "+")

The system's status bar (with its own clock) is at the top. Under it, inside the safe area, the strip starts at
`ui_style.tablet_edge` from the left, the same left edge the transcript and prompt use. No clock in the header. On iPadOS
a "+" after the last tab opens a terminal. Text starts at `ui_style.default_zoom_mobile` (0.8), so the header is
0.8 x 80.8 + 1 + 2 = 67.6 tall.

```
.------------------------------------------------------------.
| 9:41  Fri 5 Dec                                  (system)  | status bar, outside nexus
|  (Sprint)  Rowan   Claude   +                              | strip; first tab at tablet_edge
|============================================================|
|  .------------------------------------------------------.  | tablet_edge each side
|  | transcript panel, replies full width                 |  |
|  '------------------------------------------------------'  |
|  .------------------------------------------------------.  |
|  | prompt                                               |  |
|  '------------------------------------------------------'  |
'------------------------------------------------------------'
```

### iPhone (iOS; Android phones alike)

No tab strip. The app opens on a list of tabs, one large row each, then the policy's rows (`New terminal` while one can
be opened, `Hide mode`), with a microphone at the bottom. Tapping a row opens that tab full screen with a back chevron
and the tab's title centred at the top (07 owns the list and the back bar).

```
.------------------------------.        .------------------------------.
| 9:41               (system)  |        | 9:41               (system)  |
|                              |        |  <          Rowan            | back bar
|   Sprint                     |        |------------------------------|
|   Rowan                      |  tap   | transcript, full width       |
|   Claude                     | -----> |                              |
|   New terminal               |        |                              |
|   Hide mode                  |        | .--------------------------. |
|                              |        | | prompt                   | |
|          ( Talk )            |        | '--------------------------' |
'------------------------------'        '------------------------------'
```

### Edge cases

- **No tabs yet** (before the server sends its AIs): no strip, but the header still draws when there is a clock: an
  empty filler pushes the clock to the right end, and the divider draws under it (`view.cpp:2200-2202`, `:2227`). The
  window's middle says the link's state (02 owns the words).
- **Many tabs, no notch**: each tab keeps its full width (no shortening, no ellipsis). The last strip fills the row and
  the clock is fixed at the right end (`view.cpp:2165-2166`). nexus sets no overflow on the row, so what happens when the
  tabs pass the window's right edge is Prax's layout (Undetermined 4).
- **Many tabs beside a notch** (macOS): the tabs' lane scrolls sideways, and the selected tab is scrolled into view each
  time it changes or the lane's width changes (`view.cpp:2183-2193`).
- **Narrow window or large text beside a notch**: when either lane would be narrower than
  `ui_style.notch_min_lane_width` x k, the header moves below the notch (Notch lanes, below).
- **Long names**: an AI's name is at most 64 characters of letters, digits, `-`, `_` and `.` (`accounts::isName`,
  `src/accounts/registry.cpp:327-335`), so an AI tab is never more than 64 characters wide. A terminal's title is its
  shell's title, of any length nexus does not cap; each tab title over 512 bytes makes the whole description refused
  (`window_app.cpp:916-922`), so the window keeps the last good one. In v1.0.19 an AI with two live sessions or more
  gets its session's name appended, cut at 12 em (Tab labels; Disagreements 1).
- **Untitled terminal**: its tab is blank until its shell sets a title (`view.cpp:2262-2267`).
- **Phone title too long**: cut with an ellipsis to fit between the chevron's room on both sides (`view.cpp:1168-1206`).

## The overlay window

What it is: the window nexus shows on macOS, Windows and Linux unless started with `--windowed`. One window, made
hidden at launch, shown and hidden by the hotkey (10 owns the keys and the show and hide rules).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/main.cpp:2278:window title` | `"nexus"` | `src/main.cpp:2278` | not yet configurable (C++) |
| `const:src/main.cpp:2280:overlay role` | `PrAppWindowRole_Overlay` | `src/main.cpp:2280` | not yet configurable (C++) |
| `const:src/main.cpp:2282:transparent surface` | `a.overlay` | `src/main.cpp:2282` | not yet configurable (C++) |
| `const:src/main.cpp:2283:opens hidden` | `a.overlay` | `src/main.cpp:2283` | not yet configurable (C++) |
| `const:src/main.cpp:2286:surface intent` | `PrGpuSwapChainIntent_Hdr` | `src/main.cpp:2286` | not yet configurable (C++) |
| `ui_flags.overlay_blur` | `false` | `config.json` | yes |
| `ui_flags.overlay_accessory` | `true` | `config.json` | yes |
| `overlay_opacity` | `1` | `config.json` | yes |

How it looks:

- A borderless panel above other apps, on every Space and beside fullscreen apps (Prax's Overlay role;
  `--print-window-config` prints it, `main.cpp:1655-1664`).
- Backdrop: Transparent while `ui_flags.overlay_blur` is false, Blur when true (`main.cpp:300-302`).
- Presence: with `ui_flags.overlay_accessory` true, an Accessory app: on macOS, no Dock icon (`main.cpp:2299-2300`).
- The canvas is `ui_colors.background` at alpha `overlay_opacity` (`view.cpp:527`, and palette slot `bg0` at
  `view.cpp:8837`). At the shipped 1 the canvas is opaque: nothing behind the overlay shows through. The owner's newest
  ruling (Glenn, 2026-12-04: "100% opacity the end. go.") matches the shipped value; the two fallbacks do not
  (Disagreements 3).
- The tab strip's fill is `tab_style.fill` at `tab_style.opacity`, whatever `overlay_opacity` is (`view.cpp:547-548`).
- Each frame asks for an HDR surface; Prax uses the range the display has.
- Corners: the overlay covers the screen, so its corners are the screen's.

Size and place:

- Made hidden at `ui_style.window_width` x `ui_style.window_height`, centred (`main.cpp:2277-2284`).
- At launch, while hidden, and again at each show, it is given the whole screen (`coverScreen`, `main.cpp:1004-1013`,
  `:361`):
  - macOS: the full frame of the screen under the pointer, else the main screen, menu bar included
    (`platform_mac.mm:452-470`). AppKit's own order-in and order-out animation is off (`prepareOverlayPanel`,
    `platform.h:67-77`).
  - Windows: the monitor under the pointer, taskbar included (`platform_win.cpp:191`).
  - Linux (Wayland): the window asks for the Fullscreen state at launch and at each show; where the compositor has
    wlr-layer-shell, Prax makes it a layer surface over the whole output instead (`main.cpp:355-359`, `:1004-1006`;
    `platform_linux.cpp:64`).
  - When the screen cannot be given, it covers the work area only and one line goes to stderr (`main.cpp:361-363`).
- macOS only: the header avoids a display's camera housing (Notch lanes).

Show and hide: in v1.0.19 a show makes the window visible at opacity 0, draws its first frame, then sets opacity 1 in
one step (`main.cpp:368-371`, `:1262-1276`); a hide takes it off at once. There is no zoom or fade of nexus's own. 08
owns the motion; Merged, not yet live 3.

Owner's rule, AGENTS.md:82 (v1.0.19): "nexus is an overlay: a borderless panel above other apps, on every Space and
beside fullscreen apps. [...] It covers the whole screen including the menu bar, and runs as an Accessory app with no
Dock icon."

## The normal window (`--windowed`)

What it is: an ordinary opaque window, given by `--windowed` on a desktop (`main.cpp:1516`).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/main.cpp:2280:windowed role` | `PrAppWindowRole_Normal` | `src/main.cpp:2280` | not yet configurable (C++) |
| `const:src/main.cpp:2281:windowed backdrop` | `PrAppWindowBackdrop_Opaque` | `src/main.cpp:2281` | not yet configurable (C++) |
| `const:src/main.cpp:2284:placement` | `PrAppWindowPlacement_Center` | `src/main.cpp:2284` | not yet configurable (C++) |
| `ui_style.window_width` | `1000` | `config.json` | yes |
| `ui_style.window_height` | `780` | `config.json` | yes |

- Opens visible, centred, at `ui_style.window_width` x `ui_style.window_height` (each at least 100,
  `window_app.cpp:835`), with the system's title bar and the system's window corners.
- The canvas is `ui_colors.background`, opaque; `overlay_opacity` is not applied (`view.cpp:527`).
- Escape does nothing to it: `view.hide` is set only for the overlay (`main.cpp:1883`).
- A Regular app (the Accessory presence is set only for the overlay, `main.cpp:2299`).
- A screenshot (`--screenshot`) with `--windowed` and no size draws a 1000 x 780 frame (`main.cpp:2264`, a literal;
  Disagreements 5).

## The phone and tablet window (iOS, iPadOS, Android)

| key | value | source | configurable |
|---|---|---|---|
| `const:src/main_ios.cpp:851:extent` | `{1000, 780}` | `src/main_ios.cpp:851` | not yet configurable (C++) |
| `const:src/main_android.cpp:876:extent` | `{1000, 780}` | `src/main_android.cpp:876` | not yet configurable (C++) |
| `const:src/main_ios.cpp:852:role` | `PrAppWindowRole_Normal` | `src/main_ios.cpp:852` | not yet configurable (C++) |
| `const:src/main_ios.cpp:853:backdrop` | `PrAppWindowBackdrop_Opaque` | `src/main_ios.cpp:853` | not yet configurable (C++) |
| `const:src/main_ios.cpp:407:new terminal button` | `true` (iOS only) | `src/main_ios.cpp:407` | not yet configurable (C++) |
| `const:src/idiom.h:17:kTabletSmallestWidth` | `600` | `src/idiom.h:17` | not yet configurable (C++) |
| `const:src/device_facts.h:28:systemShowsClock (iOS, Android)` | `true` | `src/device_facts.h:28` | not yet configurable (C++) |
| `const:src/device_facts.h:30:systemShowsClock (desktop)` | `false` | `src/device_facts.h:30` | not yet configurable (C++) |
| `ui_style.tablet_edge` | `20` | `config.json` | yes |
| `ui_flags.mobile_full_width_replies` | `true` | `config.json` | yes |
| `ui_style.default_zoom_mobile` | `0.8` | `config.json` | yes |

- The system sizes the window: a scene's window always fills the scene (`platform.h:46-50`). The extent is only the
  request; `ui_style.window_width` and `window_height` are not read here.
- Opaque; no overlay, no hotkey, no `overlay_opacity`. Content starts inside the safe area (`main_ios.cpp:445`).
- The idiom is `View::idiom` (`idiom.h:1-5`). iOS and iPadOS take UIKit's own (`main_ios.cpp:760`); `--idiom
  phone|pad` overrides it. Android takes `"pad"` when the window's smaller side is at least
  `const:src/idiom.h:17:kTabletSmallestWidth` logical pixels, else `"phone"` (`idiom.h:19-22`, `main_android.cpp:627`).
- No clock in the header (The clock).
- The phone has no tab strip: `window.star` `_phone` sets `show_tabs` and `reorder_tabs` false (`window.star:757-762`).
- Tablet edge: on `"pad"` only, the prompt and the transcript column take the width less `ui_style.tablet_edge` from
  each side: the prompt's width becomes `100 * (width - 2 * edge) / width` percent in place of `prompt_style.width`
  (`view.cpp:9727-9735`), and the first tab's left margin is the same edge (`view.cpp:2054-2055`). Not times k. At most
  200 (`window_app.cpp:836`). Owner's rule, AGENTS.md:277 (owner, 2026-12-03: "it seems excessive on the ipad.
  wasting a lot of space on a smaller screen").
- Full width: each frame on iOS, iPadOS and Android sets `View::fullWidthMessages` from
  `ui_flags.mobile_full_width_replies` (`main_ios.cpp:452`, `main_android.cpp:629`). While set, the AI's replies and
  the person's bubbles take 100 percent of the column in place of `transcript_style.reply_width` and
  `ui_style.person_bubble_max_percent` (`view.cpp:8930-8936`). A desktop never sets it. Owner's words at
  `main_ios.cpp:450-451` (Glenn, 2026-12-02: "Both limits collapse when we are on smaller platforms like ipad and
  phone.").
- The "+" button after the last tab: iPadOS only (Android does not set it). Keyboard: `open_terminal` (Command-T, 10)
  with a hardware keyboard.
- `ui_flags.mobile_top_dialogs` (07) and `ui_flags.mobile_tap_ends_editing` (10) are owned elsewhere.

## Canvas, theme and palette

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:8831:theme variant` | `PrKitThemeVariant_Dark` | `src/view.cpp:8831` | not yet configurable (C++) |
| `const:src/terminals.cpp:221:terminal theme variant` | `PrKitThemeVariant_Dark` | `src/terminals.cpp:221` | not yet configurable (C++) |
| `ui_palette` | `{}` | `config.json` | yes |
| `ui_flags.opaque_history_backdrop` | `false` | `config.json` | yes |

- The theme is always Prax's Studio theme, Dark variant. No key chooses the variant. A terminal's first frame uses the
  same variant.
- `windowTheme` (`view.cpp:8826-8917`) fills Prax's palette slots from named settings. The table names wiring, not
  values; each value is in its own group's table.

  | slot | from | line |
  |---|---|---|
  | `bg0` (canvas) | `ui_colors.background`, at `overlay_opacity` in the overlay | `view.cpp:8837` |
  | `bg1` (tab strip) | `tab_style.fill` at `tab_style.opacity` | `view.cpp:8838` |
  | `bg2` (a tab under the pointer) | `ui_colors.control_hover` | `view.cpp:8839` |
  | `line2` (the strip's rule) | `ui_colors.control_divider` | `view.cpp:8840` |
  | `axisX` (chat tone) | `transcript_style.ink` | `view.cpp:8843` |
  | `axisW` (person tone) | `transcript_style.person_ink` | `view.cpp:8844` |
  | `axisY` (notice tone) | `transcript_style.notice_ink` | `view.cpp:8845` |
  | `axisZ` (status tone) | `transcript_style.status_ink` | `view.cpp:8846` |
  | `textInverse` | `message_card.ink` | `view.cpp:8847` |
  | `text1` | `ui_colors.control_ink` | `view.cpp:8848` |
  | `text3` | `ui_colors.control_muted_ink` | `view.cpp:8849` |
  | `text4` | `ui_colors.control_faint_ink` | `view.cpp:8850` |
  | `text2` | `prompt_style.ink` | `view.cpp:8851` |
  | `textSelection` | `prompt_style.selection` | `view.cpp:8852` |

- `ui_palette`: an object whose keys are Prax slot names and whose values are `#RRGGBB` or `#RRGGBBAA`. Applied last,
  over the slots above, alpha included (`view.cpp:8854-8888`). Allowed slots: `accent`, `accentWeak`, `textSelection`,
  `accentText`, `accentHover`, `accentPress`, `success`, `warning`, `danger`, `bg0`-`bg4`, `bgViewport`,
  `line1`-`line3`, `text1`-`text4`, `textInverse`, `hudFill`, `hudBorder`, `axisX`-`axisW`; any other key refuses the
  description (`window_app.cpp:694-712`). Shipped empty: every other slot is Prax's Dark value (Undetermined 1).
- `ui_flags.opaque_history_backdrop`: when true, the transcript area is painted `ui_colors.background` at full alpha
  even in the overlay (`view.cpp:531-532`).

## The tab strip

What it is: the row at the top of the window holding the tabs, any group captions, the iPadOS "+" and the clock, with
the divider under it. Why: every page (an AI, the dashboard, a terminal) is one tab, and the strip is how the person
sees which pages exist and which one shows. It shows while the description's `show_tabs` is true
(`view.cpp:2110`). The phone has none.

| key | value | source | configurable |
|---|---|---|---|
| `window.star:show_tabs fallback` | `True` | `window.star:922` | yes: `show_tabs` |
| `window.star:reorder_tabs fallback` | `True` | `window.star:923` | yes: `reorder_tabs` |
| `tab_style.fill` | `"#000000"` | `config.json` | yes |
| `tab_style.opacity` | `1` | `config.json` | yes |
| `tab_style.height` | `80.8` | `config.json` | yes |
| `tab_style.ink` | `"#999999"` | `config.json` | yes |
| `tab_style.selected_fill` | `"#86c5ff"` | `config.json` | yes |
| `tab_style.selected_ink` | `"#ffffff"` | `config.json` | yes |
| `tab_style.selected_opacity` | `0.5` | `config.json` | yes |
| `tab_style.selected_radius` | `8` | `config.json` | yes |
| `tab_style.selected_weight` | `700` | `config.json` | yes |
| `tab_style.weight` | `400` | `config.json` | yes |
| `tab_style.reserve_width` | `true` | `config.json` | yes |
| `tab_style.divider` (C++ only) | `0x686868` | `src/window_app.h:52` | yes (read when given, `window_app.cpp:661`; not shipped in `config.json`) |
| `tab_style.tab_height` (C++ only) | `1.75f * style::kTabSize` | `src/window_app.h:55` | yes (10 to 256, `window_app.cpp:670`; not shipped) |
| `tab_style.gap` (C++ only) | `8` | `src/window_app.h:55` | yes (0 to 128, `window_app.cpp:671`; not shipped) |
| `tab_style.leading` (C++ only) | `0.8f * style::kU` | `src/window_app.h:55` | yes (0 to 128, `window_app.cpp:672`; not shipped) |
| `ui_style.strip_border_height` | `1` | `config.json` | yes |
| `ui_style.tab_divider_height` | `2` | `config.json` | yes |

Ranges (`window_app.cpp:657-673`): `opacity` and `selected_opacity` 0 to 1, `selected_radius` 0 to 64, `weight` and
`selected_weight` 100 to 900, `height` 12 to 256.

### Layout, left to right (`strips`, `view.cpp:2101-2246`)

1. **Header height**: `tab_style.height` x k + `ui_style.strip_border_height` + `ui_style.tab_divider_height`;
   taller beside a notch (below). There is a header when the window has a tab, a clock or a notch (`view.cpp:2124`).
2. **Strip row** (`Part::StripRow`): that height less the divider, a rectangle across the whole width filled with
   `tab_style.fill` at `tab_style.opacity` (`view.cpp:470-473`, `:547-548`).
3. **Groups**: each run of tabs in the same group is its own Prax tab strip (`view.cpp:2154-2168`). Built-in groups, in
   order: `dashboards` (kind `dashboard`), `ais` (kind `ai`), `terminals` (kind `terminal`) (`window.star:687-691`). A
   fork orders and assigns them with `tab_groups`.
4. **Group caption**: a group made only of extension tabs gets its group's name before its tabs, when the window holds
   more than one group: role BodySmall, status tone (`view.cpp:2164`). Vanilla has no extension tabs, so none shows.
5. **Each tab** (`strip`, `view.cpp:2009-2098`):
   - Text: the tab's title (Tab labels), on one line, centred vertically. Active tab: role `kSelectedTabRole`, ink
     `tab_style.selected_ink`. Others: role `kTabRole`, ink `tab_style.ink` (`view.cpp:2078-2085`). Both roles are
     `ui_style.body_size` x k in the UI family (part B, Text roles), weights `tab_style.selected_weight` and `tab_style.weight`.
   - Height: the smaller of `tab_style.tab_height` and `tab_style.height`, times k: 45.5 at k = 1
     (`view.cpp:2051`). A tab that carries the account caption takes the full `tab_style.height`; that happens only
     with `centered_account_menu` false, and vanilla ships it true, so every tab is compact.
   - Width: with `tab_style.reserve_width` true, the title's width in the wider of the two tab faces, plus Prax's
     padding and border on both sides, so selecting a tab never changes its width (`view.cpp:1934-1950`,
     `:2066-2075`). With it false, Prax sizes the tab to its current face.
   - Margins: the first tab's left margin is `tab_style.leading` x k (22.4 at k = 1), or `ui_style.tablet_edge` on a
     tablet; each later tab's is `tab_style.gap` x k (`view.cpp:2054-2055`). Groups follow each other with no extra
     gap.
6. **Flex**: when the window has more than one group or a clock, and no notch and no "+", the last strip fills the
   row, which pushes the clock to the right end (`view.cpp:2165-2166`).
7. **The "+" button** (iPadOS only, while a terminal can be opened): after the last tab, a Prax Ghost button, size Lg,
   text `const:src/view.cpp:2171:new terminal button`; pressing it opens a terminal tab (`view.cpp:2169-2174`).
8. **The clock**, at the right end (The clock).
9. **The divider** (`Part::TabDivider`): `ui_style.tab_divider_height` tall, not times k, filled with
   `tab_style.divider`, drawn over the transcript panel's top edge (`view.cpp:464-468`, `:544-545`). When the header has
   a strip row, the divider also draws a top rule `ui_style.strip_border_height` thick in `ui_colors.control_divider`,
   so one line runs under the tabs and the clock alike (`view.cpp:2227-2244`). What the eye sees: a 1-point
   `#373737` line over a 2-point `#686868` band.

### Tab states

| state | what shows | source |
|---|---|---|
| Rest (not selected) | No fill. Text `tab_style.ink`, weight `tab_style.weight`. | `view.cpp:2078-2083` |
| Hover | Prax's own hover fill, palette slot `bg2` = `ui_colors.control_hover`. Its shape and radius are Prax's (Undetermined 3). | `view.cpp:8839` |
| Press | Prax's press: the tab takes the focus, and a click selects it at once (the selection shows on the input event; nothing waits). A press that slides becomes a drag (below). | `view.cpp:1967-1968`, `:2092-2097`, `:2248-2252` |
| Selected | A pill behind the text: `tab_style.selected_fill` at `tab_style.selected_opacity`, every corner `tab_style.selected_radius` x k (8 at k = 1), the pill as tall and wide as the tab, no bottom border. Text `tab_style.selected_ink`, weight `tab_style.selected_weight`. Over the black strip the pill reads about `#43627f` at rest. | `view.cpp:2027-2045` |
| Selected, just changed | The pill flashes and then breathes: its energy, period and decay are 08's (`transcript_style.highlight_energy`, `highlight_seconds`, `flash_seconds`, `ui_style.highlight_*`). It holds steady with idle animations off, under Reduced Motion, or on battery after the idle time. | `view.cpp:1279-1300`, `:2032-2038` |
| Selected by a key | Until the pointer moves or presses, every other tab's fill is cleared, so a resting pointer lights no tab. | `view.cpp:7915`, `frame_host.cpp:2524-2525` |
| Focused | The keyboard focus never rests on a tab other than the active one: a press elsewhere hands it back (`keepFocusOnTheActiveTab`). The focus ring, when the focus is visible, is Prax's (Undetermined 3). | `view.cpp:2248-2262` |
| Dragged | With `reorder_tabs` true, a tab drags within its group; a drop in another group leaves it in place. Escape during a drag cancels the drag and hides nothing. | `view.cpp:2011-2021`, `:7522-7529` |

A tab change plays `sounds.tab` (09 owns the cue; `view.cpp:7546-7551`). A click on the dashboard tab, selected
already or not, takes its page back home (`view.cpp:7541-7544`).

### Keys of the tab strip

Every tab action has a key. 10 owns the chords and their config keys; they are named here so a builder sees the whole
surface.

| action | key (10 owns the chord) |
|---|---|
| Select tab 1 to 10 | `window_keys` actions `tab_1` ... `tab_10` (Command-1 ... Command-0). On the dashboard tab already shown, its own number takes the page home (`view.cpp:1978-1982`). |
| Previous or next tab | `tab_navigation` (Command-Left / Command-Right); a held key repeats (`repeating_keys`). |
| Previous or next within a focused strip | Left or Right on the focused active tab (Prax's tab strip; `view.cpp:2093-2097`). |
| Move the tab left or right | `tab_reorder` (Command-Shift-PageUp / PageDown), the drag's keyboard form. |
| Open a terminal tab | `window_keys` `open_terminal` (Command-T); the iPadOS "+" is its touch form. |
| Close a terminal tab | `window_keys` `close_tab` (Command-W); nothing on an AI or dashboard tab in v1.0.19. |
| New session in the AI tab | `window_keys` `new_session` (Command-N). |
| Session menu under the AI tab | v1.0.19: only a click on the selected AI tab opens it (Disagreements 6). 07 owns the menu. |

On Windows and Linux, Command is Alt (`style.h:98-101`).

### Notch lanes (macOS only)

| key | value | source | configurable |
|---|---|---|---|
| `ui_flags.notch_aware` | `true` | `config.json` | yes |
| `ui_style.notch_margin` | `12` | `config.json` | yes |
| `ui_style.notch_min_lane_width` | `280` | `config.json` | yes |

- Each frame on macOS the window reads the display's camera housing from the screen's safe area and its auxiliary top
  areas (`displayNotch`, `platform_mac.mm:419-442`; `main.cpp:912`) and sends it to the policy as `ui.notch`
  (`view.cpp:7644-7650`).
- With `ui_flags.notch_aware` true and the housing overlapping the strip, the header splits into two lanes: the tabs in
  a left lane that ends `ui_style.notch_margin` x k before the housing and scrolls sideways, and the clock in a right
  lane that starts the same margin after it, right-aligned and clipped. The row is as tall as the strip or the housing,
  whichever is taller (`view.cpp:2116-2152`, `:2194-2199`).

  ```
  | Sprint  Rowan  Claude  zs> |  [ camera housing ]  |  Fri 5 Dec 10:45 AM |
  ```

- When either lane would be narrower than `ui_style.notch_min_lane_width` x k, the whole header moves below the
  housing: an empty band as tall as the housing, then the strip, whose tabs scroll sideways (`view.cpp:2127-2131`).
- Other platforms never measure a notch, so the header never splits there.

### Tab labels

| key | value | source | configurable |
|---|---|---|---|
| `tab_labels` | `{"sprint": "Dashboard"}` | `config.json` | yes |

- The window sends each tab's `kind` (`"ai"`, `"dashboard"`, `"extension"` or `"terminal"`) and `label`
  (`view.cpp:7663-7672`).
- `window.star` `_titles` (`:740-741`) makes each title: an AI tab's label with its first character upper-cased; any
  other tab's `tab_labels[kind]` when present, else its label.
- The titles go out as `tab_titles` when `centered_account_menu` is true or `tab_labels` is set (`window.star:950-951`);
  both hold in vanilla. Without them the window uses the label (`view.cpp:2056-2057`).
- Labels (`view.cpp:2262-2267`, `model.h:104-113`): an AI's shown name (a second AI of a product as "Claude 2"); the
  primary conversation's harness title or product name; a dashboard's name from the server; a terminal's title from its
  shell (blank until set).
- v1.0.19 appends to an AI's title, when that AI has two live sessions or more, `const:src/view.cpp:176:session
  separator` and the shown session's name cut with "…" to `const:src/view.cpp:175:kSessionTitleEm` em of the tab face
  (`view.cpp:2058-2065`, `frame_host.cpp:1495-1507`). The owner's newest ruling says otherwise (Disagreements 1).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/view.cpp:175:kSessionTitleEm` | `12` | `src/view.cpp:175` | not yet configurable (C++) |
| `const:src/view.cpp:176:session separator` | `" \xC2\xB7 "` (" · ") | `src/view.cpp:176` | not yet configurable (C++) |

- `tab_labels.sprint` never applies in vanilla: no tab has the kind `"sprint"`, so the dashboard tab shows the
  server's dashboard name. A person's `tab_labels.dashboard` would rename it.

## The clock

What it is: the local date and time at the right end of the tab strip on a desktop, so the overlay, which covers the
menu bar, does not hide the time.

| key | value | source | configurable |
|---|---|---|---|
| `clock.visible` | `true` | `config.json` | yes |
| `clock.format` | `"{weekday} {day} {month} {hour12}:{minute} {ampm}"` | `config.json` | yes |
| `clock.weekdays` | (value in 02-words-b.md) | `config.json` | yes |
| `clock.months` | (value in 02-words-b.md) | `config.json` | yes |
| `clock.am` | (value in 02-words-b.md) | `config.json` | yes |
| `clock.pm` | (value in 02-words-b.md) | `config.json` | yes |
| `ui_style.clock_size` | `28` | `config.json` | yes |
| `ui_style.clock_margin_left` | `16` | `config.json` | yes |
| `ui_style.clock_margin_right` | `22.4` | `config.json` | yes |
| `ui_style.clock_offset_y` | `0` | `config.json` | yes |
| `ui_colors.clock_ink` | `"#f3f3f3"` | `config.json` | yes |
| `const:src/main.cpp:982:clock tick seconds` | `1` | `src/main.cpp:982` | not yet configurable (C++) |

How the text is made:

1. A timer fires each second (`const:src/main.cpp:982:clock tick seconds`). The window reads the local calendar, in the
   system's time zone and daylight saving; when it changed and the window is visible, it asks for a frame
   (`main.cpp:1084-1087`, `window_clock.h:11-24`). Each frame also reads it (`main.cpp:907`).
2. The window sends `ui.clock` (weekday from Sunday as 0, day, month from 1, year, hour 0-23, minute, second), except
   where `systemShowsClock` is true (`view.cpp:7651-7661`).
3. `window.star` `_clock` (`:5-24`) returns `""` when `ui.clock` is absent or `clock.visible` is false. Otherwise it
   fills `clock.format`, replacing `{weekday}`, `{day}`, `{month}`, `{year}`, `{hour12}` (12 for 0 and 12),
   `{hour24}`, `{minute}` and `{second}` (two digits), and `{ampm}` (`clock.am` before noon, else `clock.pm`).
   Vanilla shows `Fri 5 Dec 10:45 AM`.
4. The result is `clock_text`, at most 256 bytes (`window_app.cpp:864-868`). An empty text draws no clock.

How it looks (`view.cpp:2200-2224`): one line, clipped, never wrapped; role Meta with its size replaced by
`ui_style.clock_size` x k, in the UI family, weight `ui_style.normal_weight`, ink `ui_colors.clock_ink`. Margins: left
`ui_style.clock_margin_left`, right `ui_style.clock_margin_right`, top `ui_style.clock_offset_y`, each times k;
centred vertically in the strip. It sits on the strip's fill. It has no shape of its own and takes no input: it has no
keys, and needs none.

Per platform: macOS, Windows and Linux show it. iOS, iPadOS and Android never do. Owner's rule, AGENTS.md:275 (owner,
2026-12-03: "on ipad there is no reason to show the time/date, because ipad does that already"; "OK please remove the
time from the android too").

`clock.weekdays` takes exactly 7 entries and `clock.months` 12, each at most 64 bytes; `am` and `pm` at most 64 bytes
(`window_app.cpp:841-863`). The same names write the out-of-credits bubble's reset time (02 owns
`ui_text.credits_resets_at`).

## Corner radii in this part

Owner's rule (Glenn, 2026-12-05: "I think this is our design language. No square edges."). Every shape this part
draws, at k = 1:

| shape | corners | source |
|---|---|---|
| Selected tab pill | `tab_style.selected_radius` x k, all four | `view.cpp:2038` |
| Tab hover fill, focus ring, "+" button | Prax's (Undetermined 3) | Prax |
| Strip row | square: a full-width rectangle (Disagreements 7) | `view.cpp:470-473`, `:547-548` |
| Divider and its top rule | square: a full-width band (Disagreements 7) | `view.cpp:464-468`, `:2226-2244` |
| Transcript panel, at rest | `transcript_style.radius` x k, all four (04 owns the value) | `view.cpp:540` |
| Transcript panel, overflowing | upper two corners square where it meets the divider (Disagreements 7) | `view.cpp:541` |
| Overlay | the screen's corners | `platform_mac.mm:469` |
| `--windowed` window | the system's window corners | Prax |

## Text scale

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.zoom_step` | `0.1` | `config.json` | yes |
| `ui_style.zoom_min` | `0.5` | `config.json` | yes |
| `ui_style.zoom_max` | `2` | `config.json` | yes |
| `ui_style.default_zoom_desktop` | `1` | `config.json` | yes |

- One scale for every tab at once. Every size, gap and radius drawn "times k" scales together (`ui_settings.h:17-20`).
  Owner's rule, AGENTS.md: "Everything scales together: text, spacing and radii."
- k = `1 + steps * ui_style.zoom_step`, clamped to `zoom_min`..`zoom_max`. It starts at `default_zoom_desktop` on a
  desktop and `default_zoom_mobile` on a phone or tablet unless a saved scale exists (`main.cpp:1919`,
  `main_ios.cpp:602`); a saved one outside the range is clamped (`tab_order.h:155`).
- Ranges (`window_app.cpp:825-839`): `zoom_step` 0.01 to 1, `zoom_min` 0.1 to 1, `zoom_max` 1 to 8; both defaults
  inside min..max.
- Keys: `window_keys` `zoom_in` and `zoom_out` (Command-=, Command-Shift-+, Command--; 10 owns them).
- Not scaled: `ui_style.tab_divider_height`, `ui_style.strip_border_height`, `ui_style.tablet_edge`.
- A terminal's cells are `ui_style.terminal_size` x k (`view.cpp:9001`).

## ui_style: keys owned here

All from `config.json`; the C++ fallbacks are generated from it. The type and line metrics (`body_size` and the other
role sizes, weights and line heights) are in part B. Keys owned by other parts are listed after.

### Spacing and widths

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.entry_gap` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.bubble_padding_x` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.bubble_padding_y` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.bubble_max_percent` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.person_bubble_max_percent` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.column_inset` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.footer_padding` | `28` | `config.json` | yes |
| `ui_style.action_width` | `80` | `config.json` | yes |
| `ui_style.output_border_width` | `1` | `config.json` | yes |
| `ui_style.transcript_selection_opacity` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.credits_outline_width` | (value in 04-transcript.md) | `config.json` | yes |
| `ui_style.attachment_stamp_offset` | `14` | `config.json` | yes (read by no code in v1.0.19) |

- `entry_gap`: between transcript items. `bubble_padding_x`/`_y`: inside bubbles and cards. `bubble_max_percent` and
  `person_bubble_max_percent` (1 to 100): the widest a bubble grows. `column_inset`: the transcript column's top inset.
  04 describes each in use.
- `footer_padding`: above and below the prompt's footer, and the panel's gap under the divider (`view.cpp:339`, `:453`).
- `action_width`: the action row's width, percent of the window, 1 to 100 (`view.cpp:391-394`).
- `output_border_width`: the transcript panel's outline in `ui_colors.output_border` (`view.cpp:536-539`); 0 hides it.
- `credits_outline_width`: at most 16 (`window_app.cpp:822`).
- `attachment_stamp_offset`: allowed by the validator, read by nothing.

### Window, header, layout

`window_width`, `window_height` (The normal window), `tab_divider_height`, `strip_border_height` (The tab strip),
`clock_size`, `clock_margin_left`, `clock_margin_right`, `clock_offset_y` (The clock), `notch_margin`,
`notch_min_lane_width` (Notch lanes), `tablet_edge`, `default_zoom_mobile` (The phone and tablet window), `zoom_step`,
`zoom_min`, `zoom_max`, `default_zoom_desktop` (Text scale) are tabled above.

| key | value | source | configurable |
|---|---|---|---|
| `ui_style.dashboard_retry_seconds` | `10` | `config.json` | yes |

`dashboard_retry_seconds`: how long the dashboard waits before asking again after a failed load, at least 1
(`view.cpp:8950`, `window_app.cpp:822`).

### ui_style keys owned by other parts (reference only)

- 05-prompt-entry.md: `prompt_border_width`, `insertion_caret_width`, `insertion_caret_min_width`, `caret_floor`,
  `selection_opacity`, `selection_pulse_amplitude`, `prompt_markup_opacity`, `pending_dash_length`,
  `pending_dash_gap`, `attachment_stamp_size`, `attachment_stamp_stack`.
- 06-knight-rider-bar.md: `cursor_gap`, `cursor_glow_radius`, `cursor_glow_strength`, `scanner_dim_gain`,
  `scanner_spread`, `scanner_decay_seconds`, `scanner_glow_radius`, `scanner_glow_strength`, `scanner_core`, and the
  eighteen cursor colour keys `cursor_busy_dim_*`, `cursor_busy_bright_*`, `cursor_working_*`, `cursor_idle_*`,
  `cursor_down_*` and `cursor_lost_*` (each `_lightness`, `_chroma`, `_hue`).
- 07-cards-menus-bars-a.md: `selector_padding_lines`, `account_chevron_scale`, `account_anchor_extra_height`,
  `account_row_extra_height`, `dialog_margin`, `dialog_width`, `dialog_inset`, `focused_outline_width`,
  `focused_outline_inset`.
- 08-indicators-motion-scroll.md: `highlight_sdr_pulse`, `highlight_sdr_flash`, `highlight_hdr_floor`,
  `highlight_hdr_pulse`, `highlight_hdr_flash` (the selected tab's pulse uses them), `glyph_birth_spacing`,
  `scroll_page_fraction`. Also `transcript_style.highlight_seconds` and `flash_seconds`.
- 10-keys-behaviour-b.md: `notification_interval_seconds`.

## ui_colors

| key | value | source | configurable |
|---|---|---|---|
| `ui_colors.background` | `"#0c0f13"` | `config.json` | yes |
| `ui_colors.output_border` | `"#282a2e"` | `config.json` | yes |
| `ui_colors.control_hover` | `"#303030"` | `config.json` | yes |
| `ui_colors.control_divider` | `"#373737"` | `config.json` | yes |
| `ui_colors.control_ink` | `"#f3f3f3"` | `config.json` | yes |
| `ui_colors.control_muted_ink` | `"#9e9e9e"` | `config.json` | yes |
| `ui_colors.control_faint_ink` | `"#8c8c8c"` | `config.json` | yes |
| `ui_colors.connecting_ink` | `"#ffffff"` | `config.json` | yes |
| `ui_colors.find_match` | `"#5c4a12"` | `config.json` | yes |
| `ui_colors.find_current` | `"#c77a1a"` | `config.json` | yes |
| `ui_colors.credits_fill` | `"#831a18"` | `config.json` | yes |
| `ui_colors.credits_outline` | `"#ea3d38"` | `config.json` | yes |
| `ui_colors.credits_ink` | `"#ffffff"` | `config.json` | yes |
| `ui_colors.switch_fill` | `"#1479b0"` | `config.json` | yes |
| `ui_colors.switch_outline` | `"#5cb4ef"` | `config.json` | yes |
| `ui_colors.switch_ink` | `"#ffffff"` | `config.json` | yes |

(`ui_colors.clock_ink` is tabled under The clock.) Each is `#RRGGBB`; any other key is refused.

- `background`: the canvas (`bg0`). `output_border`: the transcript panel's outline. `control_*`: the palette slots
  above; `control_divider` is also the divider's top rule.
- `connecting_ink`: the connecting line (08). `find_match`, `find_current`: find match fills (04, 07).
- `credits_*`, `switch_*`: the out-of-credits and switch bubbles (04; `view.cpp:577-597`).

## ui_flags owned here

`overlay_blur`, `overlay_accessory` (The overlay window), `notch_aware` (Notch lanes), `opaque_history_backdrop`
(Canvas) and `mobile_full_width_replies` (The phone and tablet window) are tabled above. Every other `ui_flags` key is
another part's (07: `mobile_top_dialogs`; 10: the rest).

## Per-platform summary

| | macOS | Windows | Linux | iOS, iPadOS | Android |
|---|---|---|---|---|---|
| Window | overlay (or `--windowed`) | overlay (or `--windowed`) | overlay (or `--windowed`) | normal, opaque | normal, opaque |
| Covers | screen under pointer, menu bar included | monitor under pointer, taskbar included | fullscreen or layer surface | the scene | the activity |
| Made at | `ui_style.window_*` | `ui_style.window_*` | `ui_style.window_*` | literal extent | literal extent |
| Presence | Accessory (no Dock icon) | Accessory flag passed (Undetermined 2) | Accessory flag passed (Undetermined 2) | app | app |
| Clock | yes | yes | yes | no | no |
| Notch lanes | yes | no | no | no | no |
| Tab strip | yes | yes | yes | pad: yes, with "+"; phone: no | pad: yes; phone: no |
| Tablet edge | no | no | no | pad | pad |
| Full-width bubbles | no | no | no | yes | yes |
| Start text scale | `default_zoom_desktop` | `default_zoom_desktop` | `default_zoom_desktop` | `default_zoom_mobile` | `default_zoom_mobile` |
| Command key | Command | Alt | Alt | Command (hardware keyboard) | Alt (hardware keyboard) |
| Theme | Dark | Dark | Dark | Dark | Dark |

## Disagreements

1. AI tab title, newest ruling vs live code. v1.0.19 appends " · " and the shown session's name to an AI tab when the
   AI has two live sessions or more (`src/view.cpp:2058-2065`, `src/frame_host.cpp:1495-1507`) vs the owner's newest
   ruling (Glenn, 2026-12-04: "Please NEVER show any details in the tab bar about the session name", then "Always,
   only the AI name"). Fixed in #985 (Merged, not yet live 2).
2. AI tab capitals. `window.star:741` upper-cases the first character of an AI's label ("rowan" shows "Rowan") vs
   AGENTS.md on main, which writes the same ruling as "the AI's name alone, as the person named it".
3. Overlay opacity copies. `overlay_opacity` `1` at `config.json` (the running value; matches the ruling, Glenn
   2026-12-04: "100% opacity the end. go.") vs fallback `0.60` at `window.star:930` vs `style::kOverlayOpacity` `0.60f`
   at `src/style.h:86` (used at `window_app.cpp:1003`, `view.h:78`, `window_app.h:326`). Fixed on main (Merged, not
   yet live 1).
4. Tab strip fill fallback. `tab_style.fill` `"#000000"` at `config.json` vs `TabStyle.fill` `0x1b1b1b` at
   `src/window_app.h:52`.
5. Window size literals. `{1000, 780}` at `src/main_ios.cpp:851`, `src/main_android.cpp:876`, `board.initialExtent` at
   `src/main.cpp:782`, `src/main_ios.cpp:397`, `src/main_android.cpp:553`, and the screenshot default at
   `src/main.cpp:2264` vs `ui_style.window_width` / `window_height` at `config.json`: equal today, two sources.
6. Keyboard first: the session menu opens only by a click on the selected AI tab (`src/view.cpp:9351-9385`); v1.0.19
   binds no key to open it (Merged, not yet live 3). On the phone, the back chevron (`src/view.cpp:1165`) and the
   list's rows (`src/view.cpp:1045-1048`, `:1067-1070`) are touch only: no key leaves the list or goes back, and with a
   hardware keyboard Command-1 selects a tab but the list stays up (`view.phoneMenu` is cleared only by a tap).
7. No square edges (Glenn, 2026-12-05: "I think this is our design language. No square edges."): the strip row
   (`src/view.cpp:470-473`, `:547-548`) and the divider (`src/view.cpp:464-468`, `:544-545`, `:2227-2244`) are square
   full-width bands; the transcript panel's upper two corners go square while it overflows, at its join with the
   divider (`src/view.cpp:541`).
8. Divider height copy. The terminal's room is the window less `tab_style.height` x k, `strip_border_height` and a
   literal `2` for the divider (`src/view.cpp:7538`) vs `ui_style.tab_divider_height` (`config.json`, 2): equal today.

Part B lists the disagreements of the roles, glyphs and `src/style.h`.

## Merged, not yet live

1. #990 (commit d0aaa0c1, "The overlay is fully opaque: 100%, shipped and as both fallbacks"): `window.star`'s
   `overlay_opacity` fallback 0.60 to 1, and `style::kOverlayOpacity` 0.60f to 1.0f. The `window.star` part: merged
   after v1.0.19; may be live by client hot reload (cannot tell). The C++ part is not live. The shipped value, 1, does
   not change: v1.0.19 already ships a fully opaque overlay.
2. #985 (commit a8e99ce8): a tab shows the AI's name alone; `kSessionTitleEm`, the separator and `View::sessionTitle`
   are removed (`view.cpp`, `frame_host.cpp`). C++: not live.
3. #996 (commit 21ec30c5): the hotkey's zoom and fade, with new `ui_style.overlay_show_seconds`,
   `overlay_hide_seconds` and `overlay_scale_from` (08 owns them); the session menu opens and steps on Command-Up and
   Command-Down (07, 10). The new `ui_style` keys cannot go live on v1.0.19 by hot reload: the v1.0.19 window refuses a
   `ui_style` key its build did not ship (`window_app.cpp:721-729`) and keeps the last good description.
4. `config.json` on main drops `ui_style.attachment_stamp_offset` and adds `ui_style.sessions_kept_per_tab` (04 owns
   it). Merged after v1.0.19; the added key meets the same refusal as item 3 on v1.0.19.
5. #998 (commit 7b8bae13): a refused live client-policy edit is said on screen (02 owns `ui_text.policy_refused`).
6. iOS merges after v1.0.19 change no value of this part: #976 (account dialog email), #979 (Server dialog), #975
   (picker closes on a tap outside), #977 (code blocks), #978 (composers kept), #1000 (one client home keeper,
   storage only). PR #986 (Command-L, Load) is in progress (open, unmerged).

## Not yet configurable

1. Window title "nexus" — `src/main.cpp:2278`
2. Overlay role, transparent surface, opens hidden — `src/main.cpp:2280-2283`
3. HDR surface intent — `src/main.cpp:2286`
4. `--windowed` role, opaque backdrop, centred placement — `src/main.cpp:2280-2284`
5. Mobile window extent, role, backdrop — `src/main_ios.cpp:851-853`, `src/main_android.cpp:876-878`
6. iPadOS "+" button on, Android off — `src/main_ios.cpp:407`
7. Tablet threshold 600 — `src/idiom.h:17`
8. No clock on iOS and Android (`systemShowsClock`) — `src/device_facts.h:26-31`
9. Theme variant Dark (window and terminal) — `src/view.cpp:8831`, `src/terminals.cpp:221`
10. Which palette slot each setting fills — `src/view.cpp:8837-8852`
11. The selected pill has no bottom border; keyboard selection clears other tabs' fills — `src/view.cpp:2027-2045`
12. Header split rules and the band below the notch — `src/view.cpp:2116-2152`
13. The group caption's role and tone — `src/view.cpp:2164`
14. Clock tick 1 second — `src/main.cpp:982`
15. Clock role Meta (its size, family and ink are configurable) — `src/view.cpp:2203`
16. Session title on AI tabs: 12 em and " · " — `src/view.cpp:175-176`
17. Divider height in the terminal's room, literal 2 — `src/view.cpp:7538`
18. Phone list and back-bar geometry (multiples of `kLinePitch`) — `src/view.cpp:1016-1206`
19. Tablet edge applied to the first tab and column on "pad" only — `src/view.cpp:9727-9735`

Part B lists the roles, glyphs, icons and `src/style.h` constants that are not yet configurable.

## Undetermined

1. Prax's Studio Dark palette slots nexus does not set (accent, success, warning, danger, `bg3`, `bg4`, `line1`,
   `line3`, hud). Looked in: `src/view.cpp:8826-8888`; Prax's source is not in the repository.
2. What Prax's Accessory presence and the Transparent and Blur backdrops do on Windows and Linux. Looked in:
   `src/main.cpp:300-302`, `:2281`, `:2299`, `src/platform_win.cpp`, `src/platform_linux.cpp`.
3. Prax's tab: its padding (part of each tab's width), its hover fill's shape and radius, its press look, its focus
   ring, and whether its default decoration draws a bottom border on a tab nexus does not restyle; the "+" Ghost
   button's radius. Looked in: `src/view.cpp:2009-2098` (nexus restyles only the active tab and, during keyboard
   selection, the others; the comment at `view.cpp:8834-8835` says the slots are "read from the kit's source, not
   documented").
4. What the strip row does when its tabs are wider than the window and no notch is present (scroll, clip or overflow):
   nexus sets no overflow on `Part::StripRow` (`src/view.cpp:470-473`); the behaviour is Prax's layout.
5. Whether a phone list row or the back chevron can take keyboard focus by Prax's own focus keys (Tab). Looked in:
   `src/view.cpp:1036-1070`, `:1158-1166`; nexus binds no key there.
6. Whether a terminal title is capped in length by Prax before it reaches `tab_titles`. Looked in:
   `src/terminals.cpp:598-611`.
7. The title bar and window corners of `--windowed` on each desktop (Prax's Normal role). Looked in:
   `src/main.cpp:2276-2300`.
