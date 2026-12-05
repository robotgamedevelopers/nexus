# 02. Window chrome, text roles and glyphs

Catalogue types: T10 Window chrome, T2 Text roles, T8 Glyphs. This part covers the window itself (the overlay, the
normal window, the mobile window), its canvas, theme and palette, the tab strip, the clock, the faces and text roles,
every `ui_style`, `ui_colors`, `ui_fonts` and `ui_palette` key, the chrome flags of `ui_flags`, the constants of
`src/style.h`, and the glyph and icon set.

Not covered here, except by key: transcript bubbles, the prompt, modals and menus, indicators (cursor, scanner),
sounds, keys and the motion of scrolling. Other parts describe those; a key listed in a table below that one of them
describes says so.

Worktree read: `origin/main` at 31317a96. Line numbers are from that commit.

## How a value reaches the window

1. `policy/rules/config.json` holds the shipped values.
2. `window.star` `describe` copies the groups into the window description unchanged: `ui_style`, `ui_colors`,
   `ui_palette`, `ui_fonts`, `ui_flags`, `clock`, `tab_style` and `overlay_opacity` (`window.star:993-1018`). It adds
   `clock_text` (`window.star:5-23`, `_clock`) and `tab_titles` (`window.star:827-828`, `:1038-1039`).
3. `src/window_app.cpp` `readSurface` (`:708-1060`) and `readWindow` (`:1110-1160`) check each value and store it.
   - A key of `ui_style`, `ui_colors`, `ui_text`, `ui_keys`, `ui_flags`, `ui_fonts` or `ui_scroll` that the shipped
     `config.json` does not have is refused (`window_app.cpp:850-918`). The one exception is the retired
     `ui_flags.hide_on_blur`, which is allowed and ignored (`window_app.cpp:892-895`).
   - Every `ui_style` value is a number from 0 to 4096 (`window_app.cpp:925`), with the extra ranges at
     `window_app.cpp:951-973`.
   - A refused description keeps the last good one (docs/ui-configuration.md, "A bad window result").
4. The C++ fallbacks of the seven `ui_*` groups are generated from `config.json` at configure time
   (`cmake/ui_defaults.cmake` writes `nexus_ui_defaults.inc`; `src/ui_settings.h:12-55` includes it). They cannot
   disagree with `config.json`.
5. `tab_style`, `overlay_opacity` and `clock` have hand-written C++ fallbacks (`TabStyle`, `style::kOverlayOpacity`,
   `UiClockNames`). They are reached only when the policy gives no value. Where they differ from `config.json`, the
   Disagreements section lists them.

What changes live and what waits for a launch:

- Read once, when the window is made at launch: `ui_flags.overlay_blur`, `ui_flags.overlay_accessory`,
  `ui_style.window_width`, `ui_style.window_height` (`main.cpp:2374-2398`). The description is asked for before the
  window is made (`main.cpp:1932`), so these are the policy's values.
- Everything else in this part is read again each time the description changes and shows at the next frame
  (`view.cpp:9160-9215`).

## T10 Window chrome

### The overlay window (desktop default)

What it is: the window nexus shows on macOS, Windows and Linux unless started with `--windowed`. One window, titled by
`const:src/main.cpp:2376:window title`, made hidden at launch.

| key | value | source |
|---|---|---|
| `const:src/main.cpp:2376:window title` | `"nexus"` | `src/main.cpp:2376` |
| `const:src/main.cpp:2378:overlay role` | `PrAppWindowRole_Overlay` | `src/main.cpp:2378` |
| `const:src/main.cpp:2380:overlay transparent` | `a.overlay` | `src/main.cpp:2380` |
| `const:src/main.cpp:2381:overlay opens hidden` | `a.overlay` | `src/main.cpp:2381` |
| `const:src/main.cpp:2384:surface intent` | `PrGpuSwapChainIntent_Hdr` | `src/main.cpp:2384` |
| `ui_flags.overlay_blur` | `false` | `config.json` |
| `ui_flags.overlay_accessory` | `true` | `config.json` |
| `ui_flags.protect_overlay_focus` | `true` | `config.json` |
| `ui_flags.foreground_priority` | `true` | `config.json` |
| `overlay_opacity` | `1` | `config.json` |

How it looks:

- A borderless panel above other apps, on every Space and beside fullscreen apps (Prax's Overlay role; the
  description `main.cpp:1745-1752` prints with `--print-window-config`).
- Backdrop: `Transparent` while `ui_flags.overlay_blur` is false, `Blur` when it is true (`main.cpp:303-305`).
- Presence: with `ui_flags.overlay_accessory` true, an Accessory app (on macOS, no Dock icon) (`main.cpp:2397-2398`).
- The canvas is `ui_colors.background` with its alpha set to `overlay_opacity` (`view.cpp:523`, and the kit's `bg0`
  at `view.cpp:9047`). At the shipped `overlay_opacity` the canvas is opaque: nothing behind the overlay shows through.
- The tab strip's fill is `tab_style.fill` at `tab_style.opacity` whatever `overlay_opacity` is (`view.cpp:544`).
- Every frame asks for an HDR surface; Prax uses the range the display has (AGENTS.md:277, "All nexus windows request
  HDR.").

Size and place:

- It opens hidden at `ui_style.window_width` by `ui_style.window_height`, placed centred (`main.cpp:2377-2382`).
- At launch, while hidden, and again at each show, it is given the whole screen (`coverScreen`, `main.cpp:1072-1080`,
  `:414`):
  - macOS: the full frame of the screen that has the pointer, or the main screen, menu bar included
    (`platform_mac.mm:498-516`). AppKit's own order-in and order-out animation is off (`prepareOverlayPanel`,
    `platform.h:64-75`).
  - Windows: the monitor under the pointer, `rcMonitor`, taskbar included (`platform_win.cpp:191-211`).
  - Linux (Wayland): the window asks for the Fullscreen state at launch and at each show; where the compositor has
    wlr-layer-shell, Prax makes it a layer surface over the whole output instead (`main.cpp:400-405`, `:1071-1073`;
    `platform_linux.cpp:64-66`).
  - When the screen cannot be given, the window covers the work area only and one line goes to stderr
    (`main.cpp:414-417`).
- macOS only: the header avoids a display's camera housing (see "Notch lanes" under the tab strip).

When it appears and what closes it: the hotkey, Escape, a yield of the keyboard and the app switcher show and hide it.
Those rules are owned by the keys part and AGENTS.md:82-92; this part states only the look. The show and hide zoom and
fade use `ui_style.overlay_show_seconds`, `ui_style.overlay_hide_seconds` and `ui_style.overlay_scale_from` (table
under "ui_style: window and overlay"). Owner's rule, AGENTS.md:88 (Glenn, 2026-12-04: "get it back, and lock that in.
we don't lose that.").

Owner's rule for the overlay as a whole, AGENTS.md:82: "nexus is an overlay: a borderless panel above other apps, on
every Space and beside fullscreen apps. [...] It covers the whole screen including the menu bar, and runs as an
Accessory app with no Dock icon." Its opacity sentence disagrees with the code (Disagreements 1).

### The normal window (`--windowed`)

What it is: an ordinary opaque window, given by `--windowed` on a desktop (`main.cpp:1608-1609`, `:1971`).

| key | value | source |
|---|---|---|
| `const:src/main.cpp:2378:windowed role` | `PrAppWindowRole_Normal` | `src/main.cpp:2378` |
| `const:src/main.cpp:2379:windowed backdrop` | `PrAppWindowBackdrop_Opaque` | `src/main.cpp:2379` |
| `const:src/main.cpp:2382:placement` | `PrAppWindowPlacement_Center` | `src/main.cpp:2382` |
| `ui_style.window_width` | `1000` | `config.json` |
| `ui_style.window_height` | `780` | `config.json` |

- It opens visible, centred, at `ui_style.window_width` by `ui_style.window_height`, with the system's title bar.
- The canvas is `ui_colors.background`, opaque; `overlay_opacity` is not applied (`view.cpp:523`).
- Escape does nothing to the window (AGENTS.md:82, `view.cpp:7518`).
- The app is a Regular app (the Accessory presence is set only for the overlay, `main.cpp:2397`).
- A screenshot (`--screenshot`) with `--windowed` and no size draws a frame of the same size as this window
  (`main.cpp:2361-2363`; that size is a literal, Disagreements 8).

### The mobile window (iOS, iPadOS, Android)

| key | value | source |
|---|---|---|
| `const:src/main_ios.cpp:851:extent` | `{1000, 780}` | `src/main_ios.cpp:851` |
| `const:src/main_android.cpp:876:extent` | `{1000, 780}` | `src/main_android.cpp:876` |
| `const:src/main_ios.cpp:852:role` | `PrAppWindowRole_Normal` | `src/main_ios.cpp:852` |
| `const:src/main_ios.cpp:853:backdrop` | `PrAppWindowBackdrop_Opaque` | `src/main_ios.cpp:853` |
| `const:src/idiom.h:17:kTabletSmallestWidth` | `600` | `src/idiom.h:17` |
| `const:src/device_facts.h:28:systemShowsClock (iOS, Android)` | `true` | `src/device_facts.h:28` |
| `const:src/device_facts.h:30:systemShowsClock (desktop)` | `false` | `src/device_facts.h:30` |

- The system sizes the window: a scene's window always fills the scene (`platform.h:44-49`). The extent above is
  only the request; `ui_style.window_width` and `ui_style.window_height` are not read on these platforms.
- Opaque; no overlay, no hotkey, no `overlay_opacity`.
- The form factor is `View::idiom`: `"phone"`, `"pad"` or `"desktop"` (`idiom.h:1-5`).
  - iOS and iPadOS take UIKit's own idiom (`main_ios.cpp:760`); `--idiom phone|pad` overrides it.
  - Android takes `"pad"` when the window's smaller side is at least `const:src/idiom.h:17:kTabletSmallestWidth`
    logical pixels, else `"phone"` (`idiom.h:19-22`, `main_android.cpp:627`).
- No clock in the header (see "The clock").
- The phone form has no tab strip: `window.star` `_phone` sets `show_tabs` and `reorder_tabs` false
  (`window.star:844-849`). Its list and back bar are in the menus part.

### Mobile and tablet layout

| key | value | source |
|---|---|---|
| `ui_style.tablet_edge` | `20` | `config.json` |
| `ui_flags.mobile_full_width_replies` | `true` | `config.json` |
| `ui_flags.mobile_top_dialogs` | `true` | `config.json` |
| `ui_flags.mobile_tap_ends_editing` | `true` | `config.json` |
| `ui_style.default_zoom_mobile` | `0.8` | `config.json` |

- Tablet edge: on `"pad"` only, the prompt and the transcript column take the width less `ui_style.tablet_edge`
  from each side: the prompt's width becomes `100 * (width - 2 * edge) / width` percent in place of
  `prompt_style.width` (`view.cpp:10216-10224`). The first tab's left margin is the same edge (`view.cpp:2057`).
  A phone and a desktop are unchanged. The edge is not scaled by the text scale. Owner's rule, AGENTS.md:284
  (owner, 2026-12-03: "it seems excessive on the ipad. wasting a lot of space on a smaller screen").
- Full width: on iOS, iPadOS and Android, each frame sets `View::fullWidthMessages` from
  `ui_flags.mobile_full_width_replies` (`main_ios.cpp:452`, `main_android.cpp:629`). While it is set, the AI's replies
  take `100` percent in place of `transcript_style.reply_width`, and the person's bubbles take `100` percent in place of
  `ui_style.person_bubble_max_percent` (`view.cpp:9135-9148`). A desktop never sets it. Owner's words at
  `main_ios.cpp:450-451` (Glenn, 2026-12-02: "Both limits collapse when we are on smaller platforms like ipad and
  phone.").
- `ui_flags.mobile_top_dialogs` puts a typed-into dialog at the top of the window (`view.cpp:1958-1962`); the modals part
  describes it.
- `ui_flags.mobile_tap_ends_editing` is in the prompt part.
- Text scale: a mobile window starts at `ui_style.default_zoom_mobile` until the person sets one
  (`main_ios.cpp:601-602`, `main_android.cpp:771-772`).

### Canvas, theme and palette

| key | value | source |
|---|---|---|
| `const:src/view.cpp:9041:theme variant` | `PrKitThemeVariant_Dark` | `src/view.cpp:9041` |
| `const:src/terminals.cpp:221:terminal theme variant` | `PrKitThemeVariant_Dark` | `src/terminals.cpp:221` |
| `ui_palette` | `{}` | `config.json` |
| `ui_flags.opaque_history_backdrop` | `false` | `config.json` |

- The theme is always Prax's Studio theme, Dark variant (`view.cpp:9041`). No key chooses the variant. A terminal
  launches its first frame on the same variant (`terminals.cpp:221`).
- `windowTheme` (`view.cpp:9037-9127`) fills Prax's palette slots from named settings:

  | slot | from | line |
  |---|---|---|
  | `bg0` (canvas) | `ui_colors.background`, at `overlay_opacity` in the overlay | `view.cpp:9047` |
  | `bg1` (tab strip) | `tab_style.fill` at `tab_style.opacity` | `view.cpp:9048` |
  | `bg2` (a tab under the pointer) | `ui_colors.control_hover` | `view.cpp:9049` |
  | `line2` (the strip's rule) | `ui_colors.control_divider` | `view.cpp:9050` |
  | `axisX` (chat tone) | `transcript_style.ink` | `view.cpp:9053` |
  | `axisW` (person tone) | `transcript_style.person_ink` | `view.cpp:9054` |
  | `axisY` (notice tone) | `transcript_style.notice_ink` | `view.cpp:9055` |
  | `axisZ` (status tone) | `transcript_style.status_ink` | `view.cpp:9056` |
  | `textInverse` | `message_card.ink` | `view.cpp:9057` |
  | `text1` | `ui_colors.control_ink` | `view.cpp:9058` |
  | `text3` | `ui_colors.control_muted_ink` | `view.cpp:9059` |
  | `text4` | `ui_colors.control_faint_ink` | `view.cpp:9060` |
  | `text2` | `prompt_style.ink` | `view.cpp:9061` |
  | `textSelection` | `prompt_style.selection` | `view.cpp:9062` |

  This table names wiring, not values; each value is in its own group's table.
- `ui_palette`: configurable. An object whose keys are Prax slot names and whose values are `#RRGGBB` or `#RRGGBBAA`.
  It is applied last, over the slots above, alpha included (`view.cpp:9063-9098`). Allowed slots: `accent`,
  `accentWeak`, `textSelection`, `accentText`, `accentHover`, `accentPress`, `success`, `warning`, `danger`, `bg0`-`bg4`,
  `bgViewport`, `line1`-`line3`, `text1`-`text4`, `textInverse`, `hudFill`, `hudBorder`, `axisX`-`axisW`; any other key
  refuses the description (`window_app.cpp:826-842`). Shipped empty: every other slot is Prax's Dark value.
- `ui_flags.opaque_history_backdrop`: when true, the transcript area is painted with `ui_colors.background` at full
  alpha even in the overlay (`view.cpp:526-527`). Off by default.

### The tab strip (header)

What it is: the row at the top of the window holding the tabs, any group captions, the iOS "+" button and the clock,
with a divider under it. It shows whenever the description's `show_tabs` is true (`view.cpp:2106`). It is absent in the
phone form.

| key | value | source |
|---|---|---|
| `window.star:show_tabs fallback` | `True` | `window.star:1009` |
| `window.star:reorder_tabs fallback` | `True` | `window.star:1010` |
| `tab_style.fill` | `"#000000"` | `config.json` |
| `tab_style.opacity` | `1` | `config.json` |
| `tab_style.height` | `80.8` | `config.json` |
| `tab_style.ink` | `"#999999"` | `config.json` |
| `tab_style.selected_fill` | `"#86c5ff"` | `config.json` |
| `tab_style.selected_ink` | `"#ffffff"` | `config.json` |
| `tab_style.selected_opacity` | `0.5` | `config.json` |
| `tab_style.selected_radius` | `8` | `config.json` |
| `tab_style.selected_weight` | `700` | `config.json` |
| `tab_style.weight` | `400` | `config.json` |
| `tab_style.reserve_width` | `true` | `config.json` |
| `tab_style.divider` (C++ only) | `0x686868` | `src/window_app.h:84` |
| `tab_style.tab_height` (C++ only) | `1.75f * style::kTabSize` | `src/window_app.h:87` |
| `tab_style.gap` (C++ only) | `8` | `src/window_app.h:87` |
| `tab_style.leading` (C++ only) | `0.8f * style::kU` | `src/window_app.h:87` |
| `ui_style.strip_border_height` | `1` | `config.json` |
| `ui_style.tab_divider_height` | `2` | `config.json` |
| `transcript_style.highlight_seconds` (C++ only) | `4` | `src/window_app.h:268` |
| `transcript_style.flash_seconds` (C++ only) | `0.22f` | `src/window_app.h:268` |

The four C++-only `tab_style` keys are read when given (`window_app.cpp:790-804`): `divider`, `tab_height` (10 to 256),
`gap` (0 to 128), `leading` (0 to 128). `transcript_style.highlight_seconds` and `flash_seconds` are read at
`window_app.cpp:660-661` and are absent from `config.json`.

Layout, in order (`view.cpp:2097-2245`):

1. Header height: `tab_style.height` times the text scale, plus `ui_style.strip_border_height`, plus
   `ui_style.tab_divider_height`; taller when a notch needs it (below). There is a header when the window has a tab,
   a clock or a notch (`view.cpp:2120-2122`).
2. The strip row (`Part::StripRow`) is that height less the divider, filled with `tab_style.fill` at
   `tab_style.opacity` (`view.cpp:466-469`, `:543-545`).
3. Groups: each run of tabs in the same group is its own Prax tab strip (`view.cpp:2142-2163`). The built-in groups
   are `dashboards`, `ais` and `terminals`, in that order (`window.star:774-778`). A tab is dragged only within its
   group in vanilla; `reorder_tabs` turns dragging on (`view.cpp:2015`).
4. Group captions: a group made only of extension (plugin) tabs gets a caption, its group's name, before its tabs,
   when the window holds more than one group (`view.cpp:2160`). Role BodySmall, status tone. Vanilla has no extension
   tabs, so no caption shows.
5. Each tab (`view.cpp:2028-2091`):
   - Its text is the tab's title (see "Tab labels"), role `kSelectedTabRole` for the active tab and `kTabRole` for the
     others, ink `tab_style.selected_ink` or `tab_style.ink` (`view.cpp:2074-2080`).
   - Height: `tab_style.tab_height`, or `tab_style.height` if smaller, times the text scale: the compact tab. A tab
     that carries the account caption (only with `centered_account_menu` false, on the current AI tab) takes the full
     `tab_style.height` and holds the caption under the name (`view.cpp:2047-2054`). Shipped `centered_account_menu`
     is true, so every tab is compact.
   - Width: with `tab_style.reserve_width` true, the tab is as wide as its title in the wider of the two tab faces,
     plus its padding, so selecting a tab never changes its width (`view.cpp:1937-1953`, `:2062-2071`).
   - Margins: the first tab's left margin is `tab_style.leading` (or the tablet edge on `"pad"`); each later tab's is
     `tab_style.gap`; both times the text scale (`view.cpp:2056-2058`). Centred vertically.
   - Selected look: a rounded fill of `tab_style.selected_fill` at `tab_style.selected_opacity`, radius
     `tab_style.selected_radius` times the text scale, no bottom border (`view.cpp:2034-2047`). The fill breathes and
     flashes when a tab becomes active (`highlight`, `view.cpp:1275-1294`): its strength is
     `transcript_style.highlight_energy`; its period `transcript_style.highlight_seconds`; its flash decays over
     `transcript_style.flash_seconds`; on an SDR display the alpha moves by `ui_style.highlight_sdr_pulse` and
     `ui_style.highlight_sdr_flash`; on an HDR display the fill's linear light is lifted by `ui_style.highlight_hdr_floor`,
     `highlight_hdr_pulse` and `highlight_hdr_flash`. It stays steady when idle animations are off, under Reduced Motion,
     or on battery past `transcript_style.battery_animation_idle_seconds` (`view.cpp:1268-1273`).
   - Unselected look: no fill. While the keyboard is moving the tab selection, other tabs' fills are cleared too.
   - Hover: Prax's own hover, in palette slot `bg2` (`ui_colors.control_hover`).
6. Flex: when the window has more than one group or a clock, and no notch and no "+" button, the last strip fills the
   row, pushing the clock to the right end (`view.cpp:2161-2162`).
7. The "+" button (iOS only): after the last tab, a Ghost, large button with the text `const:src/view.cpp:2167:new
   terminal button`, while a terminal can be opened; pressing it opens a terminal tab (`view.cpp:2131-2133`,
   `:2164-2170`). Set only by `main_ios.cpp:407`.
8. The clock, at the right end (see "The clock").
9. The divider (`Part::TabDivider`): `ui_style.tab_divider_height` tall (not scaled), filled with `tab_style.divider`,
   drawn above the transcript panel's top edge (`view.cpp:460-465`, `:540-541`). When the header has a strip row, the
   divider also draws a top rule `ui_style.strip_border_height` thick in `ui_colors.control_divider`, so one line runs
   under the tabs and the clock alike (`view.cpp:2224-2240`).
10. Focus: the keyboard focus never rests on a tab other than the active one (`view.cpp:2242-2250`).

Notch lanes (macOS only):

| key | value | source |
|---|---|---|
| `ui_flags.notch_aware` | `true` | `config.json` |
| `ui_style.notch_margin` | `12` | `config.json` |
| `ui_style.notch_min_lane_width` | `280` | `config.json` |

- Each frame on macOS the window reads the display's camera housing (`displayNotch`, `main.cpp:963-968`) and sends it to
  the policy as `ui.notch` (`view.cpp:7806-7811`).
- With `ui_flags.notch_aware` true and the housing overlapping the strip, the header splits: the tabs go in a left lane
  that ends `ui_style.notch_margin` (scaled) before the housing and scrolls sideways, and the clock goes in a right lane
  that starts the same margin after it (`view.cpp:2112-2141`, `:2183-2189`). The active tab is revealed in its lane.
- When either lane would be narrower than `ui_style.notch_min_lane_width` (scaled), the whole header moves below the
  housing instead: an empty band as tall as the housing, then the strip (`view.cpp:2123-2127`).
- Other platforms never measure a notch, so the header is never split there.

### Tab labels

| key | value | source |
|---|---|---|
| `tab_labels` | `{"sprint": "Dashboard"}` | `config.json` |

- The window sends each tab's `kind` (`"ai"`, `"dashboard"`, `"extension"` or `"terminal"`) and `label`
  (`view.cpp:7830-7832`).
- `window.star` `_titles` (`:827-828`) makes each tab's title:
  - an AI tab: its label with the first character upper-cased;
  - any other tab: `tab_labels[kind]` when present, else its label.
- The titles are sent as `tab_titles` only when `centered_account_menu` is true or `tab_labels` is set
  (`window.star:1038-1039`); both hold in vanilla. Without them the window uses the label itself (`view.cpp:2060-2061`).
- The labels themselves (`view.cpp:2260-2264`, `model.h:106-115`): an AI's shown name (a second AI of a product as
  "Claude 2"); the primary conversation's harness title or product name; a dashboard's name from the server's config; a
  terminal's title from its shell.
- Owner's rule, AGENTS.md:350 (Glenn, 2026-12-04: "Always, only the AI name"): nothing is appended to an AI's tab.
  The code appends nothing; it does capitalise (Disagreements 7).
- `tab_labels.sprint` never applies in vanilla: no tab has the kind `"sprint"` (Disagreements 6).

### The clock

What it is: the local date and time at the right end of the tab strip on a desktop.

| key | value | source |
|---|---|---|
| `clock.visible` | `true` | `config.json` |
| `clock.format` | `"{weekday} {day} {month} {hour12}:{minute} {ampm}"` | `config.json` |
| `clock.weekdays` | `["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"]` | `config.json` |
| `clock.months` | `["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"]` | `config.json` |
| `clock.am` | `"AM"` | `config.json` |
| `clock.pm` | `"PM"` | `config.json` |
| `ui_style.clock_size` | `28` | `config.json` |
| `ui_style.clock_margin_left` | `16` | `config.json` |
| `ui_style.clock_margin_right` | `22.4` | `config.json` |
| `ui_style.clock_offset_y` | `0` | `config.json` |
| `ui_colors.clock_ink` | `"#f3f3f3"` | `config.json` |
| `const:src/main.cpp:1049:clock tick seconds` | `1` | `src/main.cpp:1049` |

How the text is made:

1. Each second (`const:src/main.cpp:1049:clock tick seconds`) the window reads the local calendar; when it changed and
   the window is visible, it asks for a frame (`main.cpp:1151-1155`, `window_clock.h:11-24`). The calendar follows the
   system's time zone and daylight saving.
2. The window sends `ui.clock` (weekday from Sunday as 0, day, month from 1, year, hour 0-23, minute, second), except
   where `DeviceFacts::systemShowsClock` is true (`view.cpp:7813-7824`).
3. `window.star` `_clock` (`:5-23`) returns `""` when `ui.clock` is absent or `clock.visible` is false. Otherwise it
   fills `clock.format`, replacing each of `{weekday}`, `{day}`, `{month}`, `{year}`, `{hour12}` (12 for 0 and 12),
   `{hour24}` and `{minute}` and `{second}` (two digits), and `{ampm}` (`clock.am` before noon, else `clock.pm`).
4. The result is `clock_text`, at most 256 bytes (`window_app.cpp:998-1002`). An empty text draws no clock.

How it looks (`view.cpp:2196-2222`):

- One line, clipped, never wrapped, role Meta with its size replaced by `ui_style.clock_size` times the text scale, in
  the UI family, ink `ui_colors.clock_ink`.
- Left margin `ui_style.clock_margin_left`, right margin `ui_style.clock_margin_right`, top margin
  `ui_style.clock_offset_y`, each times the text scale; centred vertically in the strip.
- With no tabs and no notch, an empty filler pushes it to the right end.
- It sits on the strip's fill, so it shares `tab_style.fill`.

Per platform: macOS, Windows and Linux show it. iOS, iPadOS and Android never do: `systemShowsClock` keeps `ui.clock`
out of the state, so `_clock` returns `""`. Owner's rule, AGENTS.md:282 (owner, 2026-12-03: "on ipad there is no reason
to show the time/date, because ipad does that already"; "OK please remove the time from the android too").

The same `clock` names also write the out-of-credits bubble's reset time (`ui_text.credits_resets_at`, words part).
`clock.weekdays` must have 7 entries and `clock.months` 12, each at most 64 bytes (`window_app.cpp:974-997`).

## T2 Text roles

### Faces

| key | value | source |
|---|---|---|
| `ui_fonts.ui` | `""` | `config.json` |
| `ui_fonts.mono` | `""` | `config.json` |
| `const:src/main.cpp:2352:default family` | `prFontFamilyGeneric(PrFontGeneric_SystemUi)` | `src/main.cpp:2352` |

- The font set's default family is the system UI family (`main.cpp:2352`; the same at `main_ios.cpp:847`).
- `ui_fonts.ui`: configurable. Empty keeps Prax's UI family; a name replaces it for every non-mono role
  (`view.cpp:9042`).
- `ui_fonts.mono`: configurable. Empty keeps Prax's mono family; a name replaces it for the Mono role
  (`view.cpp:9043`) and for terminal tabs (`view.cpp:9210`).
- Fallback fonts (emoji, CJK) load on a thread of their own at launch (`main.cpp:2353-2357`).

### The role-to-metric table

`windowTheme` (`view.cpp:9100-9126`) defines every role nexus sets. `k` is the text scale. Every role it sets gets
`italic = false`, weight `ui_style.normal_weight`, letter spacing `ui_style.letter_spacing` and a mono flag, then the
overrides below.

| key | value | source |
|---|---|---|
| `const:src/view.cpp:9108:BodyItalic` | `ui.body_size, ui.line_pitch; italic = true` | `src/view.cpp:9108` |
| `const:src/view.cpp:9110:Title` | `ui.title_scale * ui.body_size, ui.title_scale * ui.line_pitch; weight ui.heading_weight` | `src/view.cpp:9110` |
| `const:src/view.cpp:9111:Heading` | `ui.heading_scale * ui.body_size, ui.heading_scale * ui.line_pitch; weight ui.heading_weight` | `src/view.cpp:9111` |
| `const:src/view.cpp:9113:Display` | `card.textSize, ui.display_line_height * card.textSize` | `src/view.cpp:9113` |
| `const:src/view.cpp:9114:Body` | `ui.body_size, ui.line_pitch` | `src/view.cpp:9114` |
| `const:src/view.cpp:9115:kSelectedTabRole (MonoStrong)` | `ui.body_size, ui.line_pitch; weight tabs.selectedWeight` | `src/view.cpp:9115` |
| `const:src/view.cpp:9117:kTabRole (MonoNum)` | `ui.body_size, ui.line_pitch; weight tabs.weight` | `src/view.cpp:9117` |
| `const:src/view.cpp:9119:kAccountRole (Caption)` | `ui.body_size, ui.line_pitch; weight card.unselectedWeight` | `src/view.cpp:9119` |
| `const:src/view.cpp:9121:Strong` | `ui.body_size, ui.line_pitch; weight card.emailWeight` | `src/view.cpp:9121` |
| `const:src/view.cpp:9123:BodySmall` | `ui.label_size, ui.small_line_height * ui.label_size` | `src/view.cpp:9123` |
| `const:src/view.cpp:9124:Meta` | `ui.meta_size, ui.meta_line_height * ui.meta_size` | `src/view.cpp:9124` |
| `const:src/view.cpp:9125:Mono` | `ui.tool_size, ui.tool_pitch, mono = true` | `src/view.cpp:9125` |

Notes:

- `card.textSize` is `message_card.text_size`; `card.unselectedWeight` is `message_card.unselected_weight`;
  `card.emailWeight` is `message_card.email_weight` (modals part). `tabs.*` are `tab_style.weight` and
  `tab_style.selected_weight`.
- The three slots named MonoStrong, MonoNum and Caption are reused for the tab faces and the account rows
  (`view.cpp:169-172`). Despite the names, the two tab slots are not monospaced: they use the UI family.
- Roles nexus does not set keep Prax's Studio Dark values (UNDETERMINED 1).
- Bold in the prompt with `prompt_style.bold`, the goal's text and the help sheet use `ui_style.bold_weight`
  (`view.cpp:6480`, `:6726`); Strong uses `message_card.email_weight` instead (Disagreements 11).

Tones (`view.cpp:892-895`): chat `AxisX`, person `AxisW`, notice `AxisY`, status `AxisZ`; palette wiring above.

### Role per element (fixed in C++)

Each element below names its role in C++; no key chooses it. Elements owned by other parts are listed for completeness
and described there.

| key | value | source |
|---|---|---|
| `const:src/view.cpp:2074:tab title` | `active ? kSelectedTabRole : kTabRole`, tone Primary | `src/view.cpp:2074` |
| `const:src/view.cpp:2160:group caption` | `PrKitTextRole_BodySmall`, status tone | `src/view.cpp:2160` |
| `const:src/view.cpp:2199:clock` | `PrKitTextRole_Meta`, status tone, size `ui.clock_size` | `src/view.cpp:2199` |
| `const:src/view.cpp:1889:account anchor` | `PrKitTextRole_Meta`, status tone | `src/view.cpp:1889` |
| `const:src/view.cpp:1922:account row height` | `PrKitTextRole_Body` line height | `src/view.cpp:1922` |
| `const:src/view.cpp:1521:selector heading` | `PrKitTextRole_Display`, Inverse, centred | `src/view.cpp:1521` |
| `const:src/view.cpp:1534:selector row` | selected `PrKitTextRole_Strong`, else `kAccountRole`; Inverse, centred | `src/view.cpp:1534` |
| `const:src/view.cpp:1589:sign-in card title` | `PrKitTextRole_Display`, Inverse, centred | `src/view.cpp:1589` |
| `const:src/view.cpp:1601:sign-in card hint` | `PrKitTextRole_BodySmall`, Inverse, centred | `src/view.cpp:1601` |
| `const:src/view.cpp:1733:attachment caption` | `PrKitTextRole_Meta`, status tone | `src/view.cpp:1733` |
| `const:src/view.cpp:1736:attachment problem` | `PrKitTextRole_BodySmall`, Danger | `src/view.cpp:1736` |
| `const:src/view.cpp:1040:phone menu row` | `PrKitTextRole_Title`, chat tone | `src/view.cpp:1040` |
| `const:src/view.cpp:1081:phone voice text` | `PrKitTextRole_Body` centred; small lines `PrKitTextRole_BodySmall` | `src/view.cpp:1081` |
| `const:src/view.cpp:1140:phone back-bar title` | `PrKitTextRole_Heading`, centred | `src/view.cpp:1140` |
| `const:src/view.cpp:2370:whole-window line` | `PrKitTextRole_Body`, notice tone, centred | `src/view.cpp:2370` |
| `const:src/view.cpp:2411:dashboard status` | `PrKitTextRole_BodySmall`, status tone, centred | `src/view.cpp:2411` |
| `const:src/view.cpp:6004:connecting line` | `PrKitTextRole_Title`, size `ui.connecting_text_size` | `src/view.cpp:6004` |
| `const:src/chat_markdown.cpp:48:markdown run` | code `Mono`; h1 `Title`; h2+ `Heading`; strong `Strong`; emphasis `BodyItalic`; else `Body` | `src/chat_markdown.cpp:48` |
| `const:src/view.cpp:3563:table header cell` | `Body` to `Strong`, `Mono` to `MonoStrong` | `src/view.cpp:3563` |
| `const:src/view.cpp:4620:quote mark` | `PrKitTextRole_Heading` | `src/view.cpp:4620` |
| `const:src/view.cpp:4946:bus label` | `PrKitTextRole_Meta` | `src/view.cpp:4946` |
| `const:src/view.cpp:4983:switch and compaction bubble` | `PrKitTextRole_Strong` | `src/view.cpp:4983` |
| `const:src/view.cpp:5068:tool line` | `PrKitTextRole_Mono`, status tone | `src/view.cpp:5068` |
| `const:src/view.cpp:5406:credits bubble` | first line `Strong`, rest `Body` | `src/view.cpp:5406` |
| `const:src/view.cpp:5628:scanner overflow` | `PrKitTextRole_Meta`, status tone | `src/view.cpp:5628` |
| `const:src/view.cpp:4056:find count` | `PrKitTextRole_BodySmall` | `src/view.cpp:4056` |
| `const:src/view.cpp:6675:prompt faces` | plain `Body` (`Strong` with `prompt_style.bold`), italic `BodyItalic`, strong `Strong`, code `Mono` | `src/view.cpp:6675` |
| `const:src/view.cpp:6986:vault value` | `PrKitTextRole_Body`, Primary | `src/view.cpp:6986` |
| `const:src/view.cpp:7157:lock title` | `PrKitTextRole_Display` | `src/view.cpp:7157` |
| `const:src/view.cpp:7252:session menu row` | `kTabRole` | `src/view.cpp:7252` |
| `const:src/view.cpp:7445:dialog row` | `kDialogRowRole` (`PrKitTextRole_Body`) | `src/view.cpp:7445` |
| `const:src/view.cpp:7704:generic modal title` | `PrKitTextRole_Display`; lines `PrKitTextRole_Body` | `src/view.cpp:7704` |
| `const:src/view.cpp:8386:disconnected card` | `PrKitTextRole_Display`; second line `PrKitTextRole_Body` | `src/view.cpp:8386` |
| `const:src/view.cpp:9004:status line` | `PrKitTextRole_BodySmall`, status tone | `src/view.cpp:9004` |

### Text scale

| key | value | source |
|---|---|---|
| `ui_style.zoom_step` | `0.1` | `config.json` |
| `ui_style.zoom_min` | `0.5` | `config.json` |
| `ui_style.zoom_max` | `2` | `config.json` |
| `ui_style.default_zoom_desktop` | `1` | `config.json` |

- One scale for every tab at once. It multiplies every size, gap and radius drawn with `k`, so all of them scale
  together (`ui_settings.h:16-20`).
- The scale is `1 + steps * ui_style.zoom_step`, clamped to `ui_style.zoom_min` to `ui_style.zoom_max`.
- It starts at `ui_style.default_zoom_desktop` on a desktop and `ui_style.default_zoom_mobile` on a phone or tablet,
  unless a saved scale exists (`main.cpp:2011-2012`); a saved scale outside the range is clamped
  (`tab_order.h:152-155`).
- The keys that change it belong to the keys part. Owner's rule, AGENTS.md:116: "Everything scales together: text,
  spacing and radii."
- Not scaled: `ui_style.tab_divider_height`, `ui_style.strip_border_height`, `ui_style.tablet_edge`.

## ui_style: every key

All values come from `config.json`; the C++ fallbacks are generated from it. Groups are by use. A key whose behaviour
another part describes is marked with that part.

### Type and line metrics

| key | value | source |
|---|---|---|
| `ui_style.body_size` | `28` | `config.json` |
| `ui_style.label_size` | `24` | `config.json` |
| `ui_style.meta_size` | `21` | `config.json` |
| `ui_style.terminal_size` | `21` | `config.json` |
| `ui_style.connecting_text_size` | `56` | `config.json` |
| `ui_style.tool_size` | `21.84` | `config.json` |
| `ui_style.tool_pitch` | `28.392` | `config.json` |
| `ui_style.line_pitch` | `39.76` | `config.json` |
| `ui_style.title_scale` | `1.35` | `config.json` |
| `ui_style.heading_scale` | `1.15` | `config.json` |
| `ui_style.small_line_height` | `1.2` | `config.json` |
| `ui_style.meta_line_height` | `1.3` | `config.json` |
| `ui_style.display_line_height` | `1.42` | `config.json` |
| `ui_style.normal_weight` | `400` | `config.json` |
| `ui_style.heading_weight` | `700` | `config.json` |
| `ui_style.bold_weight` | `700` | `config.json` |
| `ui_style.letter_spacing` | `0` | `config.json` |
| `ui_style.code_line_height` | `1.3` | `config.json` |
| `ui_style.quote_line_pitch` | `1.2` | `config.json` |
| `ui_style.list_column_em` | `0.7` | `config.json` |

- `body_size`, `label_size`, `meta_size`, `tool_size`, `line_pitch`, `tool_pitch`, `title_scale`, `heading_scale`,
  `small_line_height`, `meta_line_height`, `display_line_height`, `normal_weight`, `heading_weight`,
  `letter_spacing`: the role table above. `body_size` and `line_pitch` must be at least 1, `tool_pitch` at least 1
  (`window_app.cpp:957`).
- `terminal_size`: a terminal tab's cell font size, times the text scale (`view.cpp:9211` with `terminals.cpp:450`).
- `connecting_text_size`: the "connecting" whole-window line's size, with line height `display_line_height`
  (`view.cpp:6006-6017`); indicators part.
- `bold_weight`: the weight of bold set by nexus outside the Strong role (role notes above).
- `code_line_height`, `quote_line_pitch`, `list_column_em`: transcript part.

### Spacing and widths

| key | value | source |
|---|---|---|
| `ui_style.entry_gap` | `44.8` | `config.json` |
| `ui_style.bubble_padding_x` | `29.96` | `config.json` |
| `ui_style.bubble_padding_y` | `21` | `config.json` |
| `ui_style.bubble_max_percent` | `66.666667` | `config.json` |
| `ui_style.person_bubble_max_percent` | `50` | `config.json` |
| `ui_style.column_inset` | `16.8` | `config.json` |
| `ui_style.cursor_gap` | `14` | `config.json` |
| `ui_style.footer_padding` | `28` | `config.json` |
| `ui_style.action_width` | `80` | `config.json` |
| `ui_style.attachment_stamp_size` | `72` | `config.json` |
| `ui_style.attachment_stamp_offset` | `14` | `config.json` |
| `ui_style.attachment_stamp_stack` | `4` | `config.json` |

- `entry_gap`, `bubble_padding_x`, `bubble_padding_y`, `bubble_max_percent`, `person_bubble_max_percent`,
  `column_inset`: transcript part. `bubble_max_percent` and `person_bubble_max_percent` are 1 to 100.
- `cursor_gap`: indicators part. `footer_padding`: transcript and prompt parts.
- `action_width`: the width of the action row, percent of the window, 1 to 100 (`view.cpp:387-391`); prompt part.
- `attachment_stamp_size`, `attachment_stamp_stack`: prompt part. `attachment_stamp_offset` is read by nothing
  (Disagreements 13).

### Window and overlay

| key | value | source |
|---|---|---|
| `ui_style.overlay_show_seconds` | `0.12` | `config.json` |
| `ui_style.overlay_hide_seconds` | `0.12` | `config.json` |
| `ui_style.overlay_scale_from` | `0.98` | `config.json` |

- `window_width`, `window_height` (tabled under "The normal window"): the size a desktop window is made at, each at
  least 100 (`window_app.cpp:968`). The overlay is then given the whole screen; the normal window keeps it.
- `overlay_show_seconds`: the hotkey's show, zooming from `overlay_scale_from` of full size and fading in, at most 1;
  0 shows at once. `overlay_hide_seconds`: the same out. `overlay_scale_from`: 0.5 to 1 (`window_app.cpp:954-955`;
  `main.cpp:312-318`; `toggle_motion.h`). The curve and timing are owned by the motion description in the keys part.

### Header (tabled above)

`tab_divider_height`, `strip_border_height`, `clock_size`, `clock_margin_left`, `clock_margin_right`,
`clock_offset_y`, `notch_margin`, `notch_min_lane_width`, `tablet_edge`, `zoom_step`, `zoom_min`, `zoom_max`,
`default_zoom_desktop`, `default_zoom_mobile`: see the tab strip, the clock, mobile layout and text scale above.
`tablet_edge` is at most 200 (`window_app.cpp:969`).

### Borders, selection and focus

| key | value | source |
|---|---|---|
| `ui_style.prompt_border_width` | `1` | `config.json` |
| `ui_style.output_border_width` | `1` | `config.json` |
| `ui_style.insertion_caret_width` | `2.5` | `config.json` |
| `ui_style.insertion_caret_min_width` | `2` | `config.json` |
| `ui_style.caret_floor` | `0.48` | `config.json` |
| `ui_style.selection_opacity` | `0.42` | `config.json` |
| `ui_style.transcript_selection_opacity` | `0.65` | `config.json` |
| `ui_style.prompt_markup_opacity` | `0.5` | `config.json` |
| `ui_style.selection_pulse_amplitude` | `0.25` | `config.json` |
| `ui_style.focused_outline_width` | `2` | `config.json` |
| `ui_style.focused_outline_inset` | `4` | `config.json` |
| `ui_style.pending_dash_length` | `3` | `config.json` |
| `ui_style.pending_dash_gap` | `2` | `config.json` |
| `ui_style.glyph_birth_spacing` | `0.008` | `config.json` |

- `output_border_width`: the transcript panel's outline in `ui_colors.output_border` (`view.cpp:530-536`); a width of
  0 hides it. Transcript part.
- `prompt_border_width`, `insertion_caret_width`, `insertion_caret_min_width`, `caret_floor`, `selection_opacity`,
  `selection_pulse_amplitude`, `prompt_markup_opacity`: prompt part.
- `transcript_selection_opacity`, `pending_dash_length`, `pending_dash_gap`, `glyph_birth_spacing`: transcript part.
- `focused_outline_width`, `focused_outline_inset`: the focused card's outline (`view.cpp:551-557`); modals part.

### Dialogs, menus and scrolling

| key | value | source |
|---|---|---|
| `ui_style.selector_padding_lines` | `0.18` | `config.json` |
| `ui_style.account_chevron_scale` | `0.7` | `config.json` |
| `ui_style.account_anchor_extra_height` | `4` | `config.json` |
| `ui_style.account_row_extra_height` | `8` | `config.json` |
| `ui_style.dialog_margin` | `60` | `config.json` |
| `ui_style.dialog_width` | `420` | `config.json` |
| `ui_style.dialog_inset` | `120` | `config.json` |
| `ui_style.scroll_page_fraction` | `0.9` | `config.json` |

All of these: modals and menus part (`scroll_page_fraction`: keys part, `view.cpp:8036`, `:10137`).

### Indicators, glow and highlight

| key | value | source |
|---|---|---|
| `ui_style.scanner_dim_gain` | `0.09` | `config.json` |
| `ui_style.scanner_spread` | `0.55` | `config.json` |
| `ui_style.scanner_decay_seconds` | `0.35` | `config.json` |
| `ui_style.scanner_glow_radius` | `9` | `config.json` |
| `ui_style.scanner_glow_strength` | `0.75` | `config.json` |
| `ui_style.scanner_core` | `0.7` | `config.json` |
| `ui_style.cursor_glow_radius` | `6` | `config.json` |
| `ui_style.cursor_glow_strength` | `0.5` | `config.json` |
| `ui_style.highlight_sdr_pulse` | `0.1` | `config.json` |
| `ui_style.highlight_sdr_flash` | `0.19` | `config.json` |
| `ui_style.highlight_hdr_floor` | `0.1` | `config.json` |
| `ui_style.highlight_hdr_pulse` | `0.1` | `config.json` |
| `ui_style.highlight_hdr_flash` | `1.25` | `config.json` |
| `ui_style.cursor_busy_dim_lightness` | `0.66` | `config.json` |
| `ui_style.cursor_busy_dim_chroma` | `0.1` | `config.json` |
| `ui_style.cursor_busy_dim_hue` | `235` | `config.json` |
| `ui_style.cursor_busy_bright_lightness` | `0.86` | `config.json` |
| `ui_style.cursor_busy_bright_chroma` | `0.1` | `config.json` |
| `ui_style.cursor_busy_bright_hue` | `235` | `config.json` |
| `ui_style.cursor_working_lightness` | `0.76` | `config.json` |
| `ui_style.cursor_working_chroma` | `0.16` | `config.json` |
| `ui_style.cursor_working_hue` | `62` | `config.json` |
| `ui_style.cursor_idle_lightness` | `0.5` | `config.json` |
| `ui_style.cursor_idle_chroma` | `0.15` | `config.json` |
| `ui_style.cursor_idle_hue` | `262` | `config.json` |
| `ui_style.cursor_down_lightness` | `0.62` | `config.json` |
| `ui_style.cursor_down_chroma` | `0.21` | `config.json` |
| `ui_style.cursor_down_hue` | `27` | `config.json` |
| `ui_style.cursor_lost_lightness` | `0.42` | `config.json` |
| `ui_style.cursor_lost_chroma` | `0` | `config.json` |
| `ui_style.cursor_lost_hue` | `0` | `config.json` |

- `scanner_*`, `cursor_glow_*`, `cursor_*_lightness/chroma/hue`: indicators part (OKLCH colours of the state cursor,
  `view.cpp:750-767`; lamp glow `view.cpp:795-860`).
- `highlight_*`: the energy of a lit highlight. The selected tab uses them (above); the transcript part describes the
  other highlights.

### Other

| key | value | source |
|---|---|---|
| `ui_style.sessions_kept_per_tab` | `4` | `config.json` |
| `ui_style.notification_interval_seconds` | `60` | `config.json` |
| `ui_style.credits_outline_width` | `1` | `config.json` |
| `ui_style.dashboard_retry_seconds` | `10` | `config.json` |

- `sessions_kept_per_tab`: 0 to 64; how many left sessions an AI tab keeps drawn for an instant switch back
  (`frame_host.cpp:2285`). Transcript part.
- `notification_interval_seconds`: at most one system notification per AI per interval (`frame_host.cpp:2236`).
  Indicators/notifications.
- `credits_outline_width`: at most 16 (`window_app.cpp:953`). Transcript part.
- `dashboard_retry_seconds`: at least 1 (`window_app.cpp:953`). Dashboard.

## ui_colors: every key

| key | value | source |
|---|---|---|
| `ui_colors.background` | `"#0c0f13"` | `config.json` |
| `ui_colors.output_border` | `"#282a2e"` | `config.json` |
| `ui_colors.control_hover` | `"#303030"` | `config.json` |
| `ui_colors.control_divider` | `"#373737"` | `config.json` |
| `ui_colors.control_ink` | `"#f3f3f3"` | `config.json` |
| `ui_colors.control_muted_ink` | `"#9e9e9e"` | `config.json` |
| `ui_colors.control_faint_ink` | `"#8c8c8c"` | `config.json` |
| `ui_colors.connecting_ink` | `"#ffffff"` | `config.json` |
| `ui_colors.find_match` | `"#5c4a12"` | `config.json` |
| `ui_colors.find_current` | `"#c77a1a"` | `config.json` |
| `ui_colors.credits_fill` | `"#831a18"` | `config.json` |
| `ui_colors.credits_outline` | `"#ea3d38"` | `config.json` |
| `ui_colors.credits_ink` | `"#ffffff"` | `config.json` |
| `ui_colors.switch_fill` | `"#1479b0"` | `config.json` |
| `ui_colors.switch_outline` | `"#5cb4ef"` | `config.json` |
| `ui_colors.switch_ink` | `"#ffffff"` | `config.json` |

(`ui_colors.clock_ink` is tabled under "The clock".) Each is `#RRGGBB`; any other key is refused.

- `background`: the canvas (window, palette `bg0`), and under the transcript when `opaque_history_backdrop` is on.
- `output_border`: the transcript panel's outline. `control_hover`, `control_divider`, `control_ink`,
  `control_muted_ink`, `control_faint_ink`: the palette slots above; `control_divider` is also the divider's top rule.
- `connecting_ink`: the connecting line (`view.cpp:6020`); indicators part.
- `find_match`, `find_current`: find-bar match fills (`view.cpp:3976-3977`); transcript part.
- `credits_*`, `switch_*`: the out-of-credits and switch bubbles (`view.cpp:576-590`, `:4988`, `:5404`); transcript
  part. AGENTS.md rules these colours (owner-ruled list).

## ui_flags owned by this part

`overlay_blur`, `overlay_accessory`, `protect_overlay_focus`, `foreground_priority`, `notch_aware`,
`opaque_history_backdrop` and the three `mobile_*` flags are tabled above. `protect_overlay_focus` (block unasked focus
changes, `main.cpp:1033`) and `foreground_priority` (raise the overlay's scheduling priority during a show,
`main.cpp:357`, `:750`, `:966`) belong to the overlay's behaviour, described with its keys. Every other `ui_flags` key
is another part's.

## T8 Glyphs and icons

Every glyph below is a literal in C++. No key chooses it, except where a key is named.

### Markdown glyphs (`src/chat_markdown.cpp`)

| key | value | source |
|---|---|---|
| `const:src/chat_markdown.cpp:45:quote marker` | `"│ "` | `src/chat_markdown.cpp:45` |
| `const:src/chat_markdown.cpp:77:thematic break` | `"────"` | `src/chat_markdown.cpp:77` |
| `const:src/chat_markdown.cpp:95:bullet` | `"•"` | `src/chat_markdown.cpp:95` |
| `const:src/chat_markdown.cpp:95:ordered marker` | `std::to_string(list.next++) + "."` | `src/chat_markdown.cpp:95` |
| `const:src/chat_markdown.cpp:98:task done` | `" ☑"` | `src/chat_markdown.cpp:98` |
| `const:src/chat_markdown.cpp:98:task open` | `" ☐"` | `src/chat_markdown.cpp:98` |
| `const:src/chat_markdown.cpp:152:remote image link` | `put(" ("); put({s.destination.data, s.destination.size}); put(")");` | `src/chat_markdown.cpp:152` |
| `const:src/view.cpp:4604:literal bar stand-in` | `"┃ "` | `src/view.cpp:4604` |

- Quote marker: the parser starts each quoted paragraph with it, as a decoration run in the Body role. The transcript
  removes it again and draws the quote's bar instead (`view.cpp:3134-3136`, `:3919`, `:3948`); copy and quote-into-prompt
  remove it too. To tell a parser marker from a literal "│ " the person or AI typed, the source's literal bars are
  replaced with the stand-in for classification only (`view.cpp:4600-4607`); the stand-in is never drawn.
- Thematic break: drawn as a paragraph of its own text.
- List marker: the bullet for an unordered item, the number and "." for an ordered one, then a task box when the item is
  a task, then one space. Marker columns are counted for the hanging indent (`chat_markdown.cpp:93-101`).
- Remote image: an image whose address is not an absolute path shows as its alt text followed by " (address)"; only a
  local absolute path is drawn as an image (`chat_markdown.cpp:138-153`).
- Only `http://` and `https://` links are clickable (`chat_markdown.cpp:133`).

### Quote marks

| key | value | source |
|---|---|---|
| `const:src/view.cpp:4691:opening quote mark` | `"“"` | `src/view.cpp:4691` |
| `const:src/view.cpp:4867:closing quote mark` | `"”"` | `src/view.cpp:4867` |

Drawn only when `quote_style.show_marks` is true (through `window.star` `handle("quote_marks")`, `:875-876`); shipped
off, so no curly marks show. When on, each is a Heading-role span in the link ink. Transcript part.

### Cut marks and counts

| key | value | source |
|---|---|---|
| `const:src/account_menu.h:177:ellipsize default marker` | `"…"` | `src/account_menu.h:177` |
| `const:src/view.cpp:5115:tool line cut mark` | `""` | `src/view.cpp:5115` |
| `const:src/view.cpp:6597:goal cut` | `out + "…"` | `src/view.cpp:6597` |
| `const:src/view.cpp:1200:phone title cut` | `cut + "…"` | `src/view.cpp:1200` |
| `const:src/view.cpp:1095:voice tail cut` | `"…" + tail.substr(cut)` | `src/view.cpp:1095` |
| `const:src/view.cpp:1107:voice ask word` | `"Allow…"` | `src/view.cpp:1107` |
| `const:src/view.cpp:4050:find count capped` | `"+"` | `src/view.cpp:4050` |
| `const:src/view.cpp:5628:scanner overflow` | `"+" + std::to_string(count - lamps)` | `src/view.cpp:5628` |
| `const:src/view.cpp:2167:new terminal button` | `"+"` | `src/view.cpp:2167` |
| `const:src/view.cpp:6985:secret mask` | `"••••••••"` | `src/view.cpp:6985` |

- Ellipsis: a menu row, a dialog row and a field cut to fit end in the ellipsis (`ellipsize`, `account_menu.h:174-190`,
  used at `view.cpp:7238`, `:7335`, `:7442`, `:7773`). A cut falls between whole characters. When even the ellipsis does
  not fit, the text is empty.
- Tool line: cut at the last whole character that fits, with no mark (`view.cpp:5115`; owner wording in
  docs/ui-configuration.md: "with no ellipsis").
- Goal: the last line that fits ends with the ellipsis, trailing spaces removed; the ellipsis alone when nothing fits
  (`view.cpp:6572-6608`).
- Phone title: as many characters as fit, then the ellipsis (`view.cpp:1164-1202`). Voice tail: a long spoken tail is
  shown from its end with a leading ellipsis (`view.cpp:1091-1096`).
- Find count: the total gets "+" after it when the match list is capped (`view.cpp:4050`); the count's wording is
  `ui_text.find_count`.
- Scanner overflow: "+N" beside the lamps when more agents run than lamps show; indicators part.
- New terminal: "+" after the last tab on iOS (tab strip above).
- Secret mask: eight bullets in place of a stored secret, until its reveal button is held; modals part.
- Strings built from glyphs elsewhere: the account menu's current mark is `account_menu.mark` (menus part); the
  attachment overflow is `ui_text.attachment_more` (prompt part); the "Account · " caption and the "  ·  " separator of
  `/usage` are built in C++ (words part, `frame_host.cpp:1761-1775`, `view.cpp:107`).

### Icons per control

Icons are Prax Studio icon kinds.

| key | value | source |
|---|---|---|
| `const:src/view.cpp:1101:phone open-AI button` | `PrStudioIconKind_ChevronRight` (Ghost, Sm) | `src/view.cpp:1101` |
| `const:src/view.cpp:1109:phone microphone` | `voice.listening ? PrStudioIconKind_Stop : PrStudioIconKind_Audio` (Primary, Lg) | `src/view.cpp:1109` |
| `const:src/view.cpp:1158:phone back button` | `PrStudioIconKind_ChevronLeft` (Ghost, Lg, icon only) | `src/view.cpp:1158` |
| `const:src/view.cpp:1695:attachment stamp` | `PrStudioIconKind_Script`; loading `PrStudioIconKind_More`; failed `PrStudioIconKind_Alert` | `src/view.cpp:1695` |
| `const:src/view.cpp:1753:prompt microphone` | `voice.listening ? PrStudioIconKind_Stop : PrStudioIconKind_Audio` (Ghost, Md) | `src/view.cpp:1753` |
| `const:src/view.cpp:1890:account anchor chevron` | `PrStudioIconKind_ChevronDown`, size `meta_size * k * account_chevron_scale` | `src/view.cpp:1890` |
| `const:src/view.cpp:1919:account row preview` | `preview ? PrStudioIconKind_ChevronRight : PrStudioIconKind_None`, kit check on the current row | `src/view.cpp:1919` |
| `const:src/view.cpp:5057:tool chevron` | `PrStudioIconKind_ChevronRight`, stroked path | `src/view.cpp:5057` |
| `const:src/view.cpp:7452:dialog row` | `PrStudioIconKind_None`, kit check on the current row | `src/view.cpp:7452` |

- Attachment stamp tones: Secondary for a file, Faint while loading, Danger when failed; a loaded picture shows itself
  with no icon (`view.cpp:1695-1729`). Prompt part.
- The tool chevron shows when `transcript_style.tool_chevron` is on, in `transcript_style.tool_chevron_ink`
  (transcript part).
- The account row's chevron marks the highlighted row; the kit's check marks the current account (menus part). The
  account menu draws `account_menu.mark` as text instead (menus part); these are two different current marks.
- Key-cap symbols in the help sheet come from `window.star` `_help_config` (keys part).

## src/style.h constants

State: live = read by drawing code; dup = live, but repeats a key's value; dead = read by nothing but comments or other
constants of this file.

| key | value | source |
|---|---|---|
| `const:src/style.h:18:kBodySize` | `28` | `src/style.h:18` |
| `const:src/style.h:19:kTabSize` | `26` | `src/style.h:19` |
| `const:src/style.h:20:kTerminalSize` | `21` | `src/style.h:20` |
| `const:src/style.h:24:kU` | `kBodySize` | `src/style.h:24` |
| `const:src/style.h:25:kLinePitch` | `1.42f * kU` | `src/style.h:25` |
| `const:src/style.h:26:kStripHeight` | `3.1f * kU - 6` | `src/style.h:26` |
| `const:src/style.h:28:kBubblePadX` | `1.07f * kU` | `src/style.h:28` |
| `const:src/style.h:29:kBubblePadY` | `0.75f * kU` | `src/style.h:29` |
| `const:src/style.h:30:kBubbleRadius` | `0.9f * kU` | `src/style.h:30` |
| `const:src/style.h:31:kPromptHeight` | `2.9f * kU` | `src/style.h:31` |
| `const:src/style.h:32:kPromptRadius` | `0.72f * kU` | `src/style.h:32` |
| `const:src/style.h:33:kPromptPadX` | `0.8f * kU` | `src/style.h:33` |
| `const:src/style.h:34:kPromptGap` | `0.72f * kU` | `src/style.h:34` |
| `const:src/style.h:35:kPromptMaxLines` | `8` | `src/style.h:35` |
| `const:src/style.h:39:kToolSize` | `0.78f * kBodySize` | `src/style.h:39` |
| `const:src/style.h:40:kToolPitch` | `1.3f * kToolSize` | `src/style.h:40` |
| `const:src/style.h:41:kToolGap` | `0.3f * kU` | `src/style.h:41` |
| `const:src/style.h:44:kCursorHeight` | `1.0f * kU` | `src/style.h:44` |
| `const:src/style.h:45:kCursorRadius` | `0.12f * kU` | `src/style.h:45` |
| `const:src/style.h:50:kTextScaleStep` | `0.1f` | `src/style.h:50` |
| `const:src/style.h:51:kTextScaleMin` | `0.5f` | `src/style.h:51` |
| `const:src/style.h:52:kTextScaleMax` | `2.0f` | `src/style.h:52` |
| `const:src/style.h:66:kDefaultTextSteps (desktop)` | `0` | `src/style.h:66` |
| `const:src/style.h:68:kDefaultTextSteps (mobile)` | `-2` | `src/style.h:68` |
| `const:src/style.h:74:kPromptPercent` | `82` | `src/style.h:74` |
| `const:src/style.h:81:kBackground` | `rgb(0x181818)` | `src/style.h:81` |
| `const:src/style.h:86:kOverlayOpacity` | `0.60f` | `src/style.h:86` |
| `const:src/style.h:87:kOverlayStripFill` | `1.0f` | `src/style.h:87` |
| `const:src/style.h:115:kOverlayHotkey` | `{.code = PrAppKeyCode_Backquote, .modifiers = kCommand}` | `src/style.h:115` |

| constant | state | where it is read |
|---|---|---|
| `kBodySize` | live | via `kU` and `kToolSize`; also caps `prompt_style.caret_height` (`window_app.cpp:1017`) |
| `kTabSize` | live | `TabStyle.tabHeight` fallback (`window_app.h:87`) |
| `kTerminalSize` | live, cancels out | `terminals.cpp:450`, `remote_terminals.cpp:59`, divided out at `view.cpp:9211`; the drawn size is `ui_style.terminal_size` |
| `kU` | live | `TabStyle.leading` (`window_app.h:87`), scanner gap (`window_app.h:272`), voice mic margin (`view.cpp:1758`) |
| `kLinePitch` | dup of `ui_style.line_pitch` | phone menu and back bar geometry (`view.cpp:1012-1183`), not the live key |
| `kStripHeight` | dup of `tab_style.height` | `TabStyle.height` fallback (`window_app.h:86`) |
| `kBubblePadX`, `kToolGap` | live fallback | `TranscriptStyle` caption padding and tool gap (`window_app.h:217`) |
| `kBubbleRadius` | live fallback | `TranscriptStyle.radius` (`window_app.h:202`) |
| `kPromptHeight`, `kPromptRadius`, `kPromptPadX`, `kPromptGap`, `kPromptMaxLines`, `kCursorHeight`, `kCursorRadius` | live fallback | `PromptStyle` (`window_app.h:97-102`) |
| `kPromptPercent` | live fallback, disagrees | `PromptStyle.width` (`window_app.h:97`) |
| `kOverlayOpacity` | live fallback, disagrees | `window_app.cpp:1147`, `view.h:79`, `window_app.h:363` |
| `kOverlayHotkey` | live fallback | `window_app.cpp:1294`, `:1309` (keys part) |
| `kCommand`, `kOption`, `kCommandName`, `kKeyboardPlatform` | live | key mapping by key position (keys part) |
| `kBubblePadY`, `kToolSize`, `kToolPitch` | dead | only inside `style.h` |
| `kTextScaleStep`, `kTextScaleMin`, `kTextScaleMax`, `kTextStepsDown`, `kTextStepsUp`, `textScale`, `kDefaultTextSteps` | dead | comments only; the live scale is `ui_style.zoom_*` and `default_zoom_*` (`ui_settings.h:16-20`) |
| `kBackground` | dead | a comment in `terminals.h:6` only |
| `kOverlayStripFill` | dead | nowhere |

## Per-platform summary

| | macOS | Windows | Linux | iOS, iPadOS | Android |
|---|---|---|---|---|---|
| Window | overlay (or `--windowed`) | overlay (or `--windowed`) | overlay (or `--windowed`) | normal, opaque | normal, opaque |
| Covers | screen under pointer, menu bar included | monitor under pointer, taskbar included | fullscreen or layer surface | the scene | the activity |
| Made at size | `ui_style.window_*` | `ui_style.window_*` | `ui_style.window_*` | literal extent | literal extent |
| Presence | Accessory (no Dock icon) | Accessory flag passed (UNDETERMINED 2) | Accessory flag passed (UNDETERMINED 2) | app | app |
| Clock | yes | yes | yes | no | no |
| Notch lanes | yes | no | no | no | no |
| Tab strip | yes | yes | yes | pad: yes, with "+"; phone: no | pad: yes; phone: no |
| Tablet edge | no | no | no | pad | pad |
| Full-width bubbles | no | no | no | yes | yes |
| Start text scale | `default_zoom_desktop` | `default_zoom_desktop` | `default_zoom_desktop` | `default_zoom_mobile` | `default_zoom_mobile` |
| Theme | Dark | Dark | Dark | Dark | Dark |

## Disagreements

1. Overlay opacity. `overlay_opacity` `1` at `config.json` (the running value) vs fallback `0.60` at `window.star:1018`
   vs `style::kOverlayOpacity` `0.60f` at `src/style.h:86` (used by `window_app.cpp:1147`) vs AGENTS.md:82 "Its dark
   background defaults to 90% opacity" vs AGENTS.md:256 "The default overlay darkens the desktop at 60% opacity" vs
   docs/ui-configuration.md:92 "`overlay_opacity: 0.9`".
2. Canvas colour. `ui_colors.background` `"#0c0f13"` at `config.json` vs `style::kBackground` `0x181818` at
   `src/style.h:81` (dead) vs docs/ui-configuration.md:92 "sRGB `#202020`".
3. Tab strip fill. `tab_style.fill` `"#000000"` at `config.json` vs `TabStyle.fill` `0x1b1b1b` at
   `src/window_app.h:84`.
4. `tab_style.divider`, `tab_height`, `gap` and `leading` exist only in C++ (`src/window_app.h:84-87`); docs
   ui-configuration.md:89 names `tab_style.tab_height` as a shipped setting, but `config.json` has no such key.
5. The divider is drawn in two colours: its fill `tab_style.divider` (`view.cpp:541`) and its top rule
   `ui_colors.control_divider` (`view.cpp:2235`). Code does both; no rule says which is the line's colour.
6. `tab_labels` `{"sprint": "Dashboard"}` at `config.json` vs the kinds the window sends, `"ai"`, `"dashboard"`,
   `"extension"`, `"terminal"` at `src/view.cpp:7830-7831`: no tab has kind `"sprint"`, so the key never applies and
   the dashboard tab shows the server's dashboard name. docs/policy.md:287-289 says other kinds go "through
   `tab_labels`".
7. AI tab title. `window.star:828` upper-cases the first character of an AI's label vs AGENTS.md:350 "the AI's name
   alone, as the person named it".
8. Mobile and screenshot window size. Literal `{1000, 780}` at `src/main_ios.cpp:851`, `src/main_android.cpp:876`
   (and `board.initialExtent` at `main_ios.cpp:397`, `main_android.cpp:553`, the screenshot default at
   `main.cpp:2362`) vs `ui_style.window_width` / `window_height` at `config.json`: same values today, two sources.
9. Prompt width fallback. `style::kPromptPercent` `82` at `src/style.h:74` vs `prompt_style.width` `98` at
   `config.json`.
10. Table header code cells use `PrKitTextRole_MonoStrong` (`src/view.cpp:3564`, `:3855-3856`, comment "code strong
    mono"), but `windowTheme` defines that slot as the selected tab's face: the UI family, not mono, body size, weight
    `tab_style.selected_weight` (`src/view.cpp:9115-9116`). Header code therefore draws in the UI font.
11. Bold weight has two sources: Strong uses `message_card.email_weight` (`src/view.cpp:9122`), other bold uses
    `ui_style.bold_weight` (`src/view.cpp:6480`, `:6726`). Same value today.
12. `ui_style.bubble_max_percent` `66.666667` at `config.json` vs docs/ui-configuration.md:246 "`83`".
13. `ui_style.attachment_stamp_offset` `14` at `config.json` is read by no code (docs/ui-configuration.md:249 says
    "no longer drawn"), yet the validator keeps it allowed.
14. `src/terminals.h:6` says a terminal's background is `style::kBackground`; the code takes the window palette
    (`terminals.cpp:221-222`), and `kBackground` is read nowhere.
15. `kLinePitch` (`src/style.h:25`) drives the phone menu geometry in place of the live `ui_style.line_pitch`
    (`src/view.cpp:1012-1183`): a changed `line_pitch` does not move the phone menu.

## Undetermined

1. Prax's Studio Dark defaults: the UI and mono family names behind empty `ui_fonts`, the palette slots nexus does not
   set (accent, success, warning, danger, `bg3`, `bg4`, `line1`, `line3`, hud), and the metrics of roles `windowTheme`
   does not set. Looked in: `src/view.cpp:9037-9127`, `src/terminals.cpp:221`; Prax's source is not in the worktree.
2. What Prax's Accessory presence, Transparent and Blur backdrops do on Windows and Linux. Looked in: `src/main.cpp:303`,
   `:2379`, `:2397`, `src/platform_win.cpp`, `src/platform_linux.cpp`; the behaviour is inside Prax.
3. Which palette slot each Prax widget draws with beyond the four the code comment names (`view.cpp:9044-9045` says it
   is "read from the kit's source, not documented").
4. Whether a change of `ui.clock` re-runs `describe` on every second or only on the next state change: the timer asks
   for a frame (`main.cpp:1151-1155`), but the re-ask path from a frame to `window.star` was not traced.
5. The title bar and chrome of the `--windowed` window on each desktop (Prax's Normal role). Looked in: `main.cpp:2374-2398`.
