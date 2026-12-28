# Changing the window while nexus runs

**What is not ported yet is still drawn by hand.** The Prax window draws the whole window (roadmap row 4.3): the AI tabs'
strip and its line, and an AI tab's conversation and prompt, from the Starlark below; and under them the hand-drawn
picture of what is not ported yet (the menus, which have the whole page while one is open; the other tabs' pages), which
one node, `legacy`, shows. A click there is the hand-drawn window's, as it was. The lock screen, the secret dialog and
the archive question are hand-drawn over the whole window. Each part that is ported takes its room from `legacy`, until
nothing is left of it.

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
  or is out of range, a colour that is not `#rrggbb`, `#rrggbbaa` or `oklch(L C H)`, and a tab id that is empty or repeated. The last good tree then stays drawn.

The game describes the window as a **tree**: JSON-shaped dicts, each with a `kind`, a `key`, its own fields and, for a
box, its `children`. Each kind is one C++ class, an *element* (`app/window_prax/elements/element.h`), and the header of
each lists its fields. The game also describes a **kit theme**: the variant, the kit's palette slots, the text roles
(size, line height, weight, letter spacing, family) and the families.

| Kind | What it is | Its fields |
|---|---|---|
| `panel`, `row`, `column`, `scroll`, `layer` | boxes; the root is a `panel`, and a `layer` lies over the whole window | `elements/box.h` |
| `label` | a line or a paragraph of text | `elements/label.h` |
| `button`, `image`, `spacer` | the small generic nodes | `elements/controls.h` |
| `tab_row` | the header's row: the strips in one place that scrolls, and the clock at its end | `elements/tab_row.h` |
| `text_field` | a line of text the person edits | `elements/text_field.h` |
| `tab_strip` | a strip of tabs | `elements/tab_strip.h` |
| `reply` | the text of one message: Markdown, code, tables, quotes, links and images | `elements/reply.h`, and its look's in `elements/reply_look.h` |
| `transcript` | a session's conversation, whole: it reads and lays out the entries itself | `elements/transcript.h` |
| `bubble` | one box of text as a conversation's, for what stands under it | `elements/bubble.h` |
| `prompt` | the box the person types in: it edits and draws the session's draft itself | `elements/prompt.h` |
| `stamp` | an image that goes with the next message, small | `elements/stamp.h` |
| `drop_menu` | the menu that drops from the selected tab, one shape with it | `elements/drop_menu.h` |
| `selector` | the rows of a picker, one lit; it stands in a `card` | `elements/selector.h` |
| `html_page` | a dashboard's web page | `elements/html_page.h` |
| `legacy` | the hand-drawn window, where the node's box is | `elements/legacy.h` |

Where any node sits in its parent (sizes, margins, `flex`, `self`) is the same for all of them: `elements/place.h`.

## The game's two calls

The engine names one module, `scripts/views/window.star`, and calls it only when it must:

- `frame(state, layer)` returns `{"theme", "view"}`. It is called when the window's state, the settings layer or a script
  changed, and not otherwise: a still window makes no Starlark call, and neither do the frames of an animation. So what it
  shows comes from `state` and `layer`; a fact read inside it with `sync_facts` would not have it called again.
- `event(state, event, layer)` returns a list of actions, `[]` for none. It is called for what an element says happened
  (`{"kind": "tab_chosen", "strip", "id"}`) and for a key press that no element took
  (`{"kind": "key", "chord", "repeat"}`).

`state` has one section for each part of the window (`app/engine/window_state.h` lists them): `window`, `lock`, `link`,
`clock` (the date and time, which change once a second and so call `frame` once a second), `tabs`, `dashboard` (how often
the page was asked to go home and to reload), `text` (the text scale's `steps`), `session`, `prompt`, `menu`, `picker`, `modal`, `find`, `terminal`. While the window is locked only the first three and `text` are
there. Long data (a transcript's text, an image's bytes) is not in it: the element that shows it reads it from the
window's sync.

An action is `{"do": name, ...}`; the table is `app/engine/window_actions.cpp`: `select_tab` (`id`), `move_tab` (`id`,
`to`, `strip`, `select`), `arrange_tabs` (`tabs`, every tab as `[id, group]` in order), `menu_shown`, `menu_hidden`, `select_session` (`id`), `archive_lit` (`id`), `reload_dashboard`, `open_link` (`url`, a web address, in the system's browser), `zoom` (`steps`, the text scale), `sound` (`cue`), and the prompt's: `nudge`, `hold`, `release`
(`interrupt`), `send_draft`, `take_queue`, `clear_prompt`, `prompt_notice` (`text`); and the pickers': `picker_open` (`kind`), `picker_point` (`value`), `picker_close`, `enter_command` (`text`), `command_ran` (`remember`), `close_session`, `load_session` (`id`), `set_account` (`name`). One the engine does not know is refused with a line in the log, and the rest go on.

Each part of the window is a module of its own, `scripts/views/window_<name>.star`, with `view(state, layer)`, its nodes,
and `event(state, event, layer)`; `window.star` puts them together.

What an element must keep while its node is out of the tree goes in `Frame::kept` (nothing of the conversation: it outlives
the lock). An element copies through `Frame::edits()` (`copy_text`, or `copy` with HTML or an image) and tells the game it did.
Long text or an image for the draft goes through `WindowEdits::hand_over`, never through Starlark: the event and the action
name it (`"clip"`).

To add a kind of node: one file pair in `app/window_prax/elements/`, its line in `elements/registry.cpp`, and its files in
`app/window_prax/CMakeLists.txt`. To add an action or a section of the state: one function and its line in the table.

## Where to change what

| What | Where | Live by |
|---|---|---|
| Any value the settings layer holds (`tab_style`, `ui_colors`, `ui_palette`, `ui_style`, `transcript_style`, `tab_labels`, `theme_mode`, `clock`, `show_tabs`, ...; `nexus_ui set` says why when it refuses one) | your layer (`nexus_ui set`, or the file `~/.nexus/client/ui-layer.json`) | the next frame |
| Defaults that `theme.star` carries | `scripts/views/theme.star` (`FIXED_CHROME`, `TYPOGRAPHY`, `PALETTES`, `V1_LAYER_DEFAULTS`) | editing the file |
| The strip's other v1 defaults (body size, line pitch, weights, letter spacing, the selected tab's pulse and flash, control colours, tab labels) | `scripts/views/window_tabs.star` (`V1_UI_STYLE`, `V1_TRANSCRIPT_STYLE`, `V1_UI_COLORS`, `DEFAULT_TAB_LABELS`) | editing the file |
| What the window is made of, and in what order | `scripts/views/window.star` (`frame`) | editing the file |
| What a click, a drag or a key does | the part's `event` (`scripts/views/window_tabs.star` for the strip), and `window.star` (`event`) | the next input |
| Where Left and Right go at the strip's ends (round to the other end, or stay) | `scripts/views/window_tabs.star` (`event`), and the layer's `tab_navigation_wrap` | the next key |
| The tab strip: which tabs, their order, their text, which is selected, and how it looks (pill, pulse, reserved width) | `scripts/views/window_tabs.star` (`header`, `tab_title`) | editing the file |
| The clock: its form, its words, its size and place, or none | the layer's `clock` (`format`, `weekdays`, `months`, `am`, `pm`, `visible`), `ui_style.clock_*`, `ui_colors.clock_ink`; how it is filled in is `clock_text` in `scripts/views/window_rules.star` | the next frame |
| The order of the groups of tabs (dashboards, AIs, terminals), and which kinds stand together | `_BUILTINS` in `scripts/views/window_rules.star` (`tab_groups` is a locked rule of the layer: only a fork's own settings change it); `in_groups` in `scripts/views/window_tabs.star` | the next frame |
| The header beside a Mac's camera housing | `_notch_lanes` in `scripts/views/window_tabs.star`; `ui_flags.notch_aware`, `ui_style.notch_margin`, `ui_style.notch_min_lane_width` | the next frame |
| The session menu: its rows, their words, lights and mark, its look and its sounds | `scripts/views/window_menus.star`, and the layer's `account_menu` | the next time it opens; an open one's look at once |
| The pickers (models, efforts, archived sessions, accounts): their rows, words, keys, look and sounds, and what a pick does | `scripts/views/window_pickers.star`, `window_rules.star` `_choice_picker`, `window_words.star`, and the layer's `message_card`, `model_effort_keys`, `ui_keys` | the next frame, an open one too |
| The session menu's keys: which open it, step it, pick, close it, carry it to another tab or go past it | `scripts/views/window_rules.star` (`session_menu_chords`), and the layer's `window_keys`, `session_menu_passes` and `ui_flags` | the next key |
| What nexus adds to a dashboard's page (a sheet, a script, a panel that fills the first screen), and what it is when its server does not answer | `dashboards` in `scripts/views/window_config.star`, by the dashboard's id (locked for the layer: a script runs in the page); the profile shipped for nova-sprint, and all the rest, is `scripts/views/window_dashboard.star` | the next frame; a changed profile loads the page again |
| The kit's palette and text roles (v1's `windowTheme` mapping) | `scripts/views/window_tabs.star` (`kit_theme`) | editing the file |
| Which key does what, by tab, menu and card | `scripts/views/window_config.star` (`WINDOW_KEYS` and the maps under it) and the layer's key maps; the rules are `scripts/views/window_rules.star` (`key_action`) | the next key, for the keys that go through these rules (below) |
| What a send key and each slash command does | `scripts/views/commands.star` (`prompt_key`, `COMMANDS`); the prompt's table is locked | the next press |
| The prompt's keys, the sound of each press and its order, and when a send is refused | the layer's `ui_keys` and `clear_draft_keys`; `scripts/views/window_prompt.star` (`prompt_chords`, `prompt_actions`) | the next press |
| The prompt's box, its caret, selection and faces; the held, sending and unread bubbles above it; the images over it | your layer (`prompt_style`, `ui_style`, `transcript_style.pending_*`); `scripts/views/window_prompt.star` (`prompt_node`, `bubbles`, `tray`) | the next frame |
| The words of the commands, `/help`, the pickers and the questions | `scripts/views/window_words.star`; the captions of `ui_text` are in `theme.star` | the next time they are shown, once the view that shows them is ported |
| `/help`: its groups, rows, sizes and colours | `scripts/views/window_help.star`, and the layer's `help` | the next time it opens, once its card is ported |
| The overlay: its hotkey, how long it zooms and fades and from what size, which apps opening over it hide it, how long a show may be without the keyboard | `scripts/views/window_overlay.star` (`settings`), and the layer's `ui_style.overlay_*` and `hide_when_apps_open`; the layer cannot change the hotkey, which is locked | the next press; a changed hotkey is taken at once |
| When Escape hides the overlay | `scripts/views/window_rules.star` (`event`), and `window_overlay.star` (`lock_key`) on the lock screen | the next key |
| The knight rider bar and the state cursor: its colours, sizes, motion, timings, how wide it grows, the badge's word | the layer's `transcript_style.scanner_*`, `ui_style.scanner_*` and `cursor_*`, `prompt_style.caret_*`; their defaults and what they do in `scripts/views/window_scanner.star` | the next frame |
| Which sound plays when: every event of the window and the cue it plays, or none | `scripts/views/window_sounds.star` (`EVENT_CUES`) | the next press |
| What each sound is: its pitches, length, level, notes and shape | the layer's `sounds` (`nexus_ui set sounds.tab.gain 0.03`), over the shipped ones in `scripts/views/theme.star` (`V1_LAYER_DEFAULTS`, `V1_COPY_CUE`) | the next press |
| What `/quiet` and `/loud` answer to words after them | `scripts/views/window_sounds.star` (`QUIET_USAGE`) | the next press |
| Moving in the transcript: its scroll and find keys, the find bar's layout, what a copy sounds like, what a double-click does, the menu on an image | `scripts/views/window_find.star`; its colours, words, sizes and chords are the layer's (`ui_colors.find_match`, `ui_text.find_*`, `ui_style.scroll_page_fraction`, `find_keys`, `transcript_scroll_keys`, ...). The wheel and the trackpad are never the game's: nothing here can hold the person's scroll | the next frame, once the transcript is ported |
| How the text of a message looks: its colours, widths, the space between blocks, code, tables, quotes, lists, images | `scripts/views/window_reply.star` (`reply_look`, one look a kind of bubble; `reply_types`, its text roles) and the layer's `transcript_style`, `quote_style`, `ui_style`, `ui_colors` | the next frame |
| What the place of an image says while it is not shown | the layer's `ui_text` (`image_*`), and `scripts/views/reply_images.star` (`REFUSALS`) for the server's reasons | the next frame |
| The conversation: its panel, each kind of bubble, tool lines, which entries show, /usage and /info cards | your layer (`transcript_style`, `ui_style`, `ui_colors`, `ui_text`), or `scripts/views/window_transcript.star` (`entry_look`, `transcript_node`) | the next frame |
| What stands under the entries (a prompt not sent, a paste cut, "Out of credits") | `scripts/views/window_transcript.star` (`foot`) | the next frame |
| Where the state's lights stand in the conversation: under the last text, or beside what the person said | `scripts/views/window_transcript.star` (`bar`) | the next frame |
| The active goal over the conversation: its text's colour, its room, its outline and its light | the layer's `transcript_style.goal_*`, `prompt_style.caret_ink` and `transcript_style.scanner_*` (its pulse), or `scripts/views/window_transcript.star` (`goal`) | the next frame |
| The line shown when a script fails to compile or to run | `scripts/views/window_tabs.star` (`with_error`, `SCRIPT_ERROR_PREFIX`, `SCRIPT_ERROR_SUFFIX`) | editing the file |

The palette works as in v1. The surface settings set their slots first: `ui_colors`, `tab_style.fill` and opacity,
the transcript, prompt and message-card inks. Then the person's own `ui_palette` overrides any slot, last. To change
one slot whatever the surface settings say, set it in `ui_palette`.

The rules module answers for every key and every card, and is checked against v1.0.80's own recorded answers. Today the
window's keys that go through it are the tab keys, hide mode, the session menu's keys and the stop; the hand-drawn window
still decides the rest. A piece that adds an action to `app/engine/window_actions.cpp` adds its name to `_CARRIED_OUT`
there, and its keys follow the rules from then on. A key's name is made in one place, `app/engine/window_keys.h`, for macOS, Linux and Windows.

## The text scale

Command-plus and Command-minus make the whole window's text larger or smaller, by `ui_style` `zoom_step` between `zoom_min` and
`zoom_max`. A part knows nothing of it: `window.star` gives each its settings with every length that goes with the text already
multiplied, by the table in `scripts/views/window_zoom.star`. Add a new such setting there, or it stays as it is at every scale.
A length that is no setting is multiplied where it is used, by `ui_style.text_scale` (1 when it is not there).

## Tabs moved between groups

`tab_groups` says which kinds of tab each group holds and, in `accepts_from`, from which other groups it takes one:
`{"id": "ais", "types": ["ai"], "accepts_from": ["terminals"]}` lets a terminal's tab be dragged, or moved with the
`tab_reorder` keys, in among the AIs. Shipped, no group takes any. Where the person left the tabs is kept across launches in
the window's home (`tab-layout.json`), but for a terminal's. Of the tabs only one moved out of its kind's group stays where
it is when `tab_groups` is edited, and a group that no longer accepts it gives it back.
`scripts/views/window_layout.star` has the rules.

## What happens on an edit

The window watches `scripts/`. When a `.star` file changes, the window compiles the whole game again. Pull request
#2224 moves that compile off the engine's loop; it is not merged yet.

- If the game compiles, the next frame is drawn from it.
- If it does not compile, the last good game stays in force. The next frame is drawn from the last good view, with
  one line naming the error (`script error: <first line> - showing the last good version`). Fix the file and the
  line goes away on the next frame.
- If it compiles but the view fails when it runs, or the engine refuses the tree it returns, or `event` fails, the last
  good view is drawn with that line too.

A change to the settings layer is drawn on the next frame, and its keys and sounds act at the next press. One check
decides, `check_layer` in `scripts/views/window_settings.star`: `nexus_ui` asks it before it keeps a change, and the window
before it goes by a layer it has not met.

- What v1.0.80's window refused is refused, in its words, setting by setting
  (`tests/fixtures/v1-parity/window-settings` is what it said). A layer with such a value, a record that is damaged or of
  another version, or one that brings a dashboard's script, is not taken: the last good layer stands, or v1's own settings
  if there was none, and the client's log says why.
- What v1 took and then went on without is refused when it is set, and put aside alone when it is in the layer already, so
  that a layer from v1 loads: a value of the wrong kind for `help`, `command_help`, `tab_labels`, `quote_style`,
  `clock.format`, `account_menu` and the maps of a card's keys; `overlay_opacity` given as `true`; `lock_idle_minutes`
  outside 1 to 240. So is a `ui_style` size, weight or light that v1 drew and Prax cannot (`_DRAWN`), and text sizes that
  come to more than Prax takes together (a `body_size` of 800 with the shipped `title_scale`).
- `nexus_ui set` refuses, by name, what nothing in the window reads or no press runs yet: `NOT_YET` in the same file has
  each setting by the part that will read it, and `window_keys` is refused by the action. `show`, `unset` and `undo` work
  on all of them. `app_window_settings_apply_test` asks the scripts for what the window asks them for, with and without
  each setting, and fails when that list is wrong either way: a script that starts to read a setting takes it off the list
  in the same change.

If a layer passes and a view still fails with it, the picture alone goes on with the last layer that drew, and the log
says so.

The script-error line's words are in `window_tabs.star` for the Prax window. The hand-drawn window's panels still have
their own copy in `app/engine/engine.cpp`. That copy goes when the hand-drawn window does (row 4.3, part 3).

## An example: the selected tab green

Ask your AI to set it (the `nexus_ui` tool: action `set`, key `tab_style.selected_fill`, value `"#00ff00"`).
The next frame draws the selected tab green. `app/window_prax/tests/prax_window_test.cpp` does exactly this. It also
covers a Starlark edit (the titles in capitals), an edit that does not compile, an edit that fails when it runs, and
a broken layer, on every build.

## Status

Ported so far: the AI tab strip, as v1.0.80 draws it (`src/view.cpp`, `strip`). The window child draws it over the
hand-drawn page (`app/engine/window_host.cpp`, `app/window_prax/prax_painter.cpp`). It covers:
- its titles, order and selection, with a click that selects;
- its keys, on a dashboard's tab alone (an AI's tab has a prompt and a terminal's a shell, which hold the keyboard): once
  a click gave the tab the keyboard, Left and Right step between tabs, on the press only (a held key's repeats change
  nothing); at an end, Left or Right goes round to the other end unless `tab_navigation_wrap` is false; any other key goes
  on and leaves the strip the keyboard, and a press outside the header takes it;
- the selected pill: fill, radius, no rule, its pulse and its flash (SDR);
- reserved widths, so the tabs do not move when the selection does;
- reorderable when `reorder_tabs` is on: a drag moves the tab in the window's order, which is kept across launches
  (`tab-order.txt` beside the window's other kept files, in the form of v1's; an order kept by v1 is not
  carried over yet);
- a strip for each group of tabs; more tabs than fit scroll sideways, the selected one kept in sight;
- the clock at the row's end, which gives a wide selected tab its room in a narrow window;
- no dot for work or unread messages, as v1's strip has none (work shows in the knight rider bar);
- the session menu, which a click on the selected tab or Command-Up and Down opens, one shape with its tab;
- a drag stays within its group (shipped: dashboards, AIs, terminals) but for a group that accepts it (below), and Escape
  cancels a drag;
- the line under it, across the window (v1's `TabDivider`);
- its theme: palette and text roles, with letter spacing and the `ui_fonts` families.

The window is drawn on the CPU on Linux and on macOS alike. Metal into the macOS surface is the next part. The Prax window
lives in a module of its own (`application_window`), which only the window role loads, after checking it is the one its
build made.

Not yet ported, from v1's `windowTheme` and the strip:
- the text scale in what is still drawn by hand (the prompt; a page of its own, a terminal's, whose top the taller header
  covers), and in the few lengths that are no setting (the find bar's gaps, an image's
  greatest height, the stroke of a lamp that is out, a table's rules);
- the overlay's faded `bg0` (`overlay_opacity`);
- the selected pill's HDR lift (only SDR);
- the camera housing's place, which the Mac window does not measure yet: the header draws it;
- a link opens in the browser with the overlay left as it is: hiding it first, and showing it again when nothing opened, comes
  with the overlay's own piece;
- of a dashboard's page: its fields have no clipboard (core owns the window), as on v1's Mac, where Command stays with the
  window; staying as it was drawn while the window says it is disconnected;
  the link's own line under a page that failed; suspending it behind a hidden overlay when
  `ui_flags.dashboard_background_updates` is off; the order of the dashboards' tabs across launches, kept only once a
  tab was moved between groups;
- the account under the selected tab (`centered_account_menu` false) is named, but a click on it opens no picker yet (the
  action `account_picker` is refused, with a line in the log), and an account the session picks by itself is not said to
  be ("Account · auto (name)"): the state has no such mark;
- tabs of a fork's own types (v1's
  `src/native_tabs.*`);
- a closed terminal kept for a while and brought back (v1's `src/terminal_undo.h`), and a terminal's title through an ssh
  session: with the terminals (row 4.19);
