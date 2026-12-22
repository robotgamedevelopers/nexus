# Changing the window while nexus runs

The goal: a new programmer changes any part of nexus's window (a view, a word, a layout, a colour, a font, a key, a
timing) by editing Starlark or a setting, and sees it on the next frame. Nothing is rebuilt and nothing is restarted,
neither the server nor the app.

This page grows with the Prax window (roadmap row 4.3). Each view is listed here as it is ported. It says where the
view lives and how to change it while nexus runs.

## The two halves

- **The game** is everything the person sees: what is shown, its order, its words, and every size, colour, font and
  choice. It lives in Starlark under `scripts/views/`, and in the settings layer, which is data.
- **The engine** is C++, in `app/window_prax/`. It draws what the game describes through Prax's kit, takes input and
  carries sync. It holds no word, colour, size or choice of its own. A value the game leaves out is Prax's own
  default.

The game describes the window as a **kit tree**: a JSON-shaped dict whose nodes each name one Prax kit element. Each
`kind` is a `panel`, a `row`, a `column`, a `tab_strip` or a `label`, and each node carries its values. It also
describes a **kit theme**: the kit's palette slots and text roles (size, line height, weight, family).

## Where to change what

| What | Where | Live by |
|---|---|---|
| Any value the settings layer holds (`tab_style`, `ui_colors`, `ui_palette`, `theme_mode`, ...) | your layer (`nexus_ui set`, or the file `~/.nexus/client/ui-layer.json`) | the next frame |
| The defaults of those values | `scripts/views/theme.star` (`FIXED_CHROME`, `TYPOGRAPHY`, `PALETTES`, `V1_LAYER_DEFAULTS`) | editing the file |
| The tab strip: which tabs, their order, their text, which is selected and how it looks | `scripts/views/window_tabs.star` (`tab_view`, `tab_title`) | editing the file |
| The kit's palette and text roles | `scripts/views/window_tabs.star` (`kit_theme`) | editing the file |
| The line shown when a script does not compile | `scripts/views/window_tabs.star` (`SCRIPT_ERROR_PREFIX`, `SCRIPT_ERROR_SUFFIX`) | editing the file |

## What happens on an edit

The window watches `scripts/`. When a `.star` file changes, the window compiles the whole game again (pull request #2224 moves that compile off
the engine's loop).

- If the game compiles, the next frame is drawn from it.
- If it does not compile, the last good game stays in force. The next frame is drawn from the last good game, with
  one line naming the error (`script error: <first line> - showing the last good version`). Fix the file and the
  line goes away on the next frame.

The settings layer is read on every frame. A setting the theme refuses leaves the defaults drawn. For example, a
`tab_style.tab_height` above `tab_style.height` is refused.

## An example: the selected tab green

Ask your AI to set it (the `nexus_ui` tool: action `set`, key `tab_style.selected_fill`, value `"#00ff00"`).

The next frame draws the selected tab green. `app/window_prax/tests/prax_window_test.cpp` does exactly this, and a
Starlark edit as well (the titles in capitals), and a broken edit, on every build.

## Status

Ported so far: the AI tab strip, as v1.0.80 draws it (`src/view.cpp`, `strip`). The engine draws it headless with
Prax's CPU renderer. The window child draws with it once the next part of row 4.3 lands. Until then the window you
see is the hand-drawn one.
