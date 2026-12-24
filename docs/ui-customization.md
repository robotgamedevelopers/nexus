# Changing the window while nexus runs

**The window you see is still mostly the hand-drawn one.** Since part 2 of roadmap row 4.3, the window child draws its
header, the AI tabs' strip, with the Prax window, from the Starlark below. A click on a tab there goes to Prax's kit, and
a drag moves the tab. The header is the hand-drawn one while the window is locked, or while a dialog or question's scrim
covers it. While a menu or popup is open the header stays Prax's but takes no input (the menu has it). Its clicks go
through the lock as any click does. Everything under the header (the transcript, the composer, the menus) is still hand-drawn until the next
parts port it.

The goal: a new programmer changes any part of nexus's window (a view, a word, a layout, a colour, a font, a key, a
timing) by editing Starlark or a setting, and sees it on the next frame. Nothing is rebuilt and nothing is restarted,
neither the server nor the app.

This page grows with the Prax window. Each view is listed here as it is ported. It says where the view lives and how
to change it while nexus runs.

## The two halves

- **The game** is everything the person sees: what is shown, its order, its words, and every size, colour, font and
  choice. It lives in Starlark under `scripts/views/`, and in the settings layer, which is data. That includes the
  kit's own choices: a strip's control size and direction, a label's wrap and tone, the root's overflow and extent, and
  the theme's variant and font families.
- **The engine** is C++, in `app/window_prax/`. It draws what the game describes through Prax's kit, takes input and
  carries sync. It holds no word, colour, size or choice of its own. A value the game leaves out is Prax's own
  default. The engine does not trust the game's tree. It refuses a value it does not know, a size that is not finite
  or is out of range, and a tab id that is empty or repeated. The last good tree then stays drawn.

The game describes the window as a **kit tree**: a JSON-shaped dict whose nodes each name one Prax kit element. Each
`kind` is a `panel`, a `row`, a `column`, a `tab_strip` or a `label`, and each node carries its values. It also
describes a **kit theme**: the variant, the kit's palette slots, the text roles (size, line height, weight, letter
spacing, family) and the families. The window's own state (its tabs, their order, which is selected) comes from the
engine. Synced facts the game reads itself, with `sync_facts(kind, key)` (#2287).

## Where to change what

| What | Where | Live by |
|---|---|---|
| Any value the settings layer holds (`tab_style`, `ui_colors`, `ui_palette`, `ui_style`, `ui_fonts`, `transcript_style`, `tab_labels`, `reorder_tabs`, `theme_mode`, ...) | your layer (`nexus_ui set`, or the file `~/.nexus/client/ui-layer.json`) | the next frame |
| Defaults that `theme.star` carries | `scripts/views/theme.star` (`FIXED_CHROME`, `TYPOGRAPHY`, `PALETTES`, `V1_LAYER_DEFAULTS`) | editing the file |
| The strip's other v1 defaults (body size, line pitch, weights, letter spacing, the selected tab's pulse and flash, control colours, tab labels) | `scripts/views/window_tabs.star` (`V1_UI_STYLE`, `V1_TRANSCRIPT_STYLE`, `V1_UI_COLORS`, `DEFAULT_TAB_LABELS`) | editing the file |
| What the Prax window draws each frame, and which node of it is the band drawn over the window | `scripts/views/window.star` (`frame`, `BAND`): the one module the engine names | editing the file |
| Where Left and Right go at the strip's ends (round to the other end, or stay) | `scripts/views/window.star` (`strip_key`), and the layer's `tab_navigation_wrap` | the next key |
| The tab strip: which tabs, their order, their text, which is selected, and how it looks (pill, pulse, reserved width) | `scripts/views/window_tabs.star` (`tab_view`, `tab_title`) | editing the file |
| The kit's palette and text roles (v1's `windowTheme` mapping) | `scripts/views/window_tabs.star` (`kit_theme`) | editing the file |
| Which key does what, by tab, menu and card | `scripts/views/window_config.star` (`WINDOW_KEYS` and the maps under it) and the layer's key maps; the rules are `scripts/views/window_rules.star` (`key_action`) | the next key, for the session menu's keys and the stop; the window's other keys follow when it asks these rules (below) |
| What a send key and each slash command does | `scripts/views/commands.star` (`prompt_key`, `COMMANDS`); the prompt's table is locked | as above |
| The words of the commands, `/help`, the pickers and the questions | `scripts/views/window_words.star`; the captions of `ui_text` are in `theme.star` | the next time they are shown, once the view that shows them is ported |
| `/help`: its groups, rows, sizes and colours | `scripts/views/window_help.star`, and the layer's `help` | the next time it opens, once its card is ported |
| The line shown when a script fails to compile or to run | `scripts/views/window_tabs.star` (`with_error`, `SCRIPT_ERROR_PREFIX`, `SCRIPT_ERROR_SUFFIX`) | editing the file |

The palette works as in v1. The surface settings set their slots first: `ui_colors`, `tab_style.fill` and opacity,
the transcript, prompt and message-card inks. Then the person's own `ui_palette` overrides any slot, last. To change
one slot whatever the surface settings say, set it in `ui_palette`.

The rules module answers for every key and every card, and is checked against v1.0.80's own recorded answers. The engine
asks it for the session menu's keys and the stop today (`app/engine/window_key_rules.h`); the hand-drawn window still
decides the rest. A key's name is made in one place, `app/engine/window_keys.h`, for macOS, Linux and Windows.

## What happens on an edit

The window watches `scripts/`. When a `.star` file changes, the window compiles the whole game again. Pull request
#2224 moves that compile off the engine's loop; it is not merged yet.

- If the game compiles, the next frame is drawn from it.
- If it does not compile, the last good game stays in force. The next frame is drawn from the last good view, with
  one line naming the error (`script error: <first line> - showing the last good version`). Fix the file and the
  line goes away on the next frame.
- If it compiles but the view fails when it runs, the last good view is drawn with that line too.

The settings layer is read on every frame. If a layer does not resolve, the view refuses it, and the window keeps
drawing with the last good layer, not the defaults. For example, a `tab_style.tab_height` above `tab_style.height`
does not resolve.

The script-error line's words are in `window_tabs.star` for the Prax window. The hand-drawn window's panels still have
their own copy in `app/engine/engine.cpp`. That copy goes when the hand-drawn window does (row 4.3, part 3).

## An example: the selected tab green

Ask your AI to set it (the `nexus_ui` tool: action `set`, key `tab_style.selected_fill`, value `"#00ff00"`).
The next frame draws the selected tab green. `app/window_prax/tests/prax_window_test.cpp` does exactly this. It also
covers a Starlark edit (the titles in capitals), an edit that does not compile, an edit that fails when it runs, and
a broken layer, on every build.

## Status

Ported so far: the AI tab strip, as v1.0.80 draws it (`src/view.cpp`, `strip`). The window child draws it as its
header (part 2: `app/engine/window_band.cpp`, `app/window_prax/prax_painter.cpp`). It covers:
- its titles, order and selection, with a click that selects;
- its keys: once a click gave a tab the keyboard, Left and Right step between tabs, on the press only (a held key's repeats change nothing); at an end, Left or Right goes round to the other end unless
  `tab_navigation_wrap` is false; any other key, or a press outside the header, takes the keyboard from the strip;
- the selected pill: fill, radius, no rule, its pulse and its flash (SDR);
- reserved widths, so the tabs do not move when the selection does;
- reorderable when `reorder_tabs` is on: a drag moves the tab in the window's order;
- no dot for work or unread messages, as v1's strip has none (work shows in the knight rider bar);
- a click on the selected tab opens its session menu, as the hand-drawn strip's does;
- a drag stays within its group (dashboards, AIs, terminals): a move out of it is refused, and Escape cancels a drag;
- its theme: palette and text roles, with letter spacing and the `ui_fonts` families.

The header is drawn on the CPU on Linux and on macOS alike. Metal into the macOS surface is the next part. The Prax window
lives in a module of its own (`application_window`), which only the window role loads, after checking it is the one its
build made.

Not yet ported, from v1's `windowTheme` and the strip:
- the text zoom factor `k` (every size is at zoom 1);
- the overlay's faded `bg0` (`overlay_opacity`);
- the prompt's selection colour (`textSelection` keeps the palette's);
- the selected pill's HDR lift (only SDR);
- the account control under the selected tab;
- tab groups and their strips;
- the keyboard's tab selection look (the focus ring);
