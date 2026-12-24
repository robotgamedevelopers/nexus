# Customizing nexus in your fork

The window and server each run Starlark locally. Edit the files under `policy/rules/` in your fork, preview
an event, apply the revision on the machine running that side, and commit the files. The server uses the new revision on its next event. The window picks it up at a frame boundary after its background reader compiles it. Client decisions work when the server is offline.

| File | Used for |
|---|---|
| `client.star` | Local UI decisions |
| `server.star` | Decisions about server state |
| `config.json` | JSON object passed to both scripts |
| `client/`, `server/` and shared modules | Application code. Imports such as `load("client/window.star", "handle")` resolve from the rules directory. Apply includes the transitive imports for that side. |

Each entry point can export `handle(event, state, config)` for application events and `decide(event, context, config)` for scalar decisions. An entry point from an earlier fork that exports only one function inherits the other from the bundled defaults. The host supplies the event name and a JSON object
describing its current state. Starlark returns a JSON-compatible value. Each hook documents which values the
engine can apply. Modules can load other files from the same bundle. Scripts receive their inputs through the
function arguments and have no host filesystem, environment, network or process API. Keep credentials out of the fork.

## Edit, preview and apply

Build the window or server once with Cargo available. CMake also produces `build/nexus-policy`.
From the fork, preview the shipped choices with sample state:

```sh
echo '{"current":0,"delta":1,"min":-3,"max":4}' |
  build/nexus-policy preview client policy/rules text_zoom
echo '{"current":"one","linked":["one","two"],"eligible":["two"]}' |
  build/nexus-policy preview server policy/rules account_after_limit
```

The first command prints `1` and the second prints `"two"`. Change the source or config and repeat.
Then apply on the machine running the corresponding host:

```sh
build/nexus-policy apply client policy/rules
build/nexus-policy apply server policy/rules
git add policy/rules
git commit -m "Customize nexus policy"
```

Each apply compiles that side's entry point and imports. It atomically replaces
`~/.nexus/client/policy.bundle.json` or `~/.nexus/server/policy.bundle.json` only on success. Pass a host
directory as the last argument for a server started with `--dir`. Windows uses the native user's client
directory and the WSL user's server directory. On separate machines, check out the same commit on each and
apply locally. To roll back, revert the policy commit and apply again. Without an applied bundle, each host
uses the rules packaged with its binary.

An applied bundle runs in place of the packaged rules, including after a new build is deployed. When the client or
the server starts, and on `nexus-server status`, each compares its `policy.bundle.json` by content with what
`nexus-policy apply <side> policy/rules` writes from its own build's commit: the entry point, every module it loads
and `config.json`. If they differ, the server prints one line beginning `WARNING:` that names the file, the
first difference, and the fix: apply again from the build's commit, or remove the file to use the packaged rules. The
client takes a differing bundle as what it is, the person's customization: it writes one plain line to the client log
naming the file and the first difference, and nothing to the transcript. A bundle the client cannot use is said in the
client log too (the policy reader's line), and the client keeps the packaged or the last good rules. Either host still
starts with the applied bundle.

### After deploying a build

After placing and handing over a new server build, or installing a new client, apply each side again from the same
commit's `policy/rules`, but only on a host that already has a `policy.bundle.json`. The client side is applied on the
server's machine: the server sends that bundle to every window linked to it, on any machine, which takes it live
([ui-configuration.md](ui-configuration.md#the-ui-comes-from-the-server)), so a window elsewhere needs no apply of its
own:

```sh
test -f ~/.nexus/server/policy.bundle.json && build/nexus-policy apply server policy/rules
test -f ~/.nexus/client/policy.bundle.json && build/nexus-policy apply client policy/rules
```

A host without a bundle already uses the new build's packaged rules. Then check that `nexus-server status` and the
client's start print no `WARNING:` line.

### Changing policy imports

Starlark reuses heap chunks between modules on the same compiler thread. Reordering
`load` statements can change the largest allocation counted during a compile, even
when the policy answers stay the same. The native tests check the shipped import
order and measure the peak for the complete client and server bundles.

1. Combine the pending policy edits, including any new modules, before measuring.
2. Run the memory test first. Read both byte counts and confirm that repeated
   compiles stay below 512 KiB. The evaluator's heap limit remains 2 MiB.
3. Review any changed imports in `shipped_policy_load_order` in
   `policy/native/src/lib.rs`. Update its expected order only after measuring
   the exact order you intend to ship. Run the full native suite.

```sh
cargo test --release --locked --lib --manifest-path policy/native/Cargo.toml a_compile_counts_its_own_memory -- --nocapture
cargo test --release --locked --lib --manifest-path policy/native/Cargo.toml
```

The import check runs only on sources packaged at build time. It neither restricts
the order in an applied bundle nor guarantees memory headroom for a custom fork.
Measure a fork with its own rules in the source tree before applying them.

## Start with the keyboard-driven client

Copy `policy/rules/` into your own profile directory. Use
[`keyboard-client.json`](../policy/examples/keyboard-client.json) as that copy's
`config.json` to start with the dark tab strip, fixed-width sign-in dialog, keyboard
account picker and matching prompt. The example contains no account or AI identities.
Edit the JSON for visual changes. Edit `client/window.star` for tab titles, panels, prompt
commands and shortcuts, and `client/accounts.star` for sign-in visibility, selection
and dismissal. Apply only the client profile with the installed tool.

```sh
nexus-policy apply client /path/to/my-profile
```

## Overlay opacity

The shipped value is 1, fully opaque (Glenn, 2026-12-04: "100% opacity the end. go."), and a profile that omits the
field gets 1 too. To see through it, set `"overlay_opacity"` lower in the client’s `config.json` and apply the client
profile: the shipped `client/window.star` returns it as a number from 0 (clear) through 1 (opaque). The overlay and terminal use the same dark background. Text and the ordinary window stay opaque.


## Tab and account navigation

The client window event supplies `active_tab` (zero-based) and `tab_count` in current strip order. Stock
`client/window.star` binds Command-Left and Command-Right to the previous and next positions, wrapping around the
ends by default (Command-Left on the first tab selects the last, Command-Right on the last the first), with the session
menu open too, and plain Left and Right on a focused tab step the same way. Set `tab_navigation_wrap` to `false` in
client `config.json` to stop at each end. Numbered shortcuts still select positions directly. In client `config.json`, `tab_navigation` maps chords
to signed offsets.

On an AI tab, Command-Option-Up and Command-Option-Down scroll to the transcript edges; Command-Up and Command-Down open the session menu (AGENTS.md "Sessions"). Plain Up and Down are the prompt's and switch no account (Glenn, 2026-12-02: "I want to remove the fast up/down switching. It's too easy for a casual user to accidentally do it, unintended."): the shipped `account_switch_keys` map is empty. A person's own map (chord to -1 or 1) binds keys that cycle through signed-in accounts in roster order for the current session, on an empty prompt only: with any text in the draft they are not bound, whatever has the focus. Use `/login` to enroll a configured slot and `/logout` to log out of the active account.

When the server offers automatic selection for an AI with multiple linked accounts, the first menu row is
**auto**. The tab caption also shows the concrete account currently in use. The sign-in card always identifies
that concrete account. Set `account_auto_label` in the client configuration or return it from the Starlark
`app.window` event to customize the mode’s display name.

The stock Starlark window program reads two optional maps from the fork’s client `config.json`:

```json
{
  "account_picker_shortcuts": {},
  "account_picker_keys": {"ArrowUp": "previous", "ArrowDown": "next", "Command+ArrowUp": "previous", "Command+ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}
}
```

A fork can emit `["Command+K", "account_picker", "open"]` to open on the current account. The window context
field `account_picker_open` lets the program scope other shortcuts to the open menu. Opening, navigating and
cancelling are local actions. After confirmation the server reports the selected account. For an account that
needs sign-in, a separate Enter or click on the sign-in card starts the provider flow.

With `centered_account_menu` enabled, AI tabs show only the AI’s name. An opening arrow
highlights the current account in server order. When sign-in is required, the white sign-in card already
contains the selector. Arrows move immediately and Enter selects the highlighted account. Escape dismisses
the reminder and focuses the draft. Pressing Enter on the draft while signed out brings the reminder back
and keeps the text for later.

The live Nova Tools directory supplies provider display names. On Studio a login service runs
`nova-config friend watch --output ~/.nexus/client/nova-friends.json` with the fleet’s read-only
database connection. It publishes the current AIs and provider labels on connection and on committed
registry edits. The client policy receives the snapshot as `config["nova_ais"]`. Set a shared
label with `nova-config harness set codex --display_name ChatGPT`. The account’s provider identifies
the service the user will authenticate with. Each row shows the configured email, falling back to
the account label if the roster has no email. Bind `ArrowUp` and `ArrowDown` in
`account_picker_shortcuts` to use unmodified arrows from the prompt. Enable `sign_in_on_select`
to start sign-in when the server acknowledges a different account that needs authentication.

### The account menu

`account_menu` in client `config.json` sets the look of the menu that drops from the active AI's tab and of
its gesture ([accounts.md](accounts.md#switching-accounts)). The row text always uses the tab label's text
style, never bigger; a long email is cut with "…", never wrapped.

| Key | Default | Meaning |
| --- | --- | --- |
| `row_height` | 44 | points per row; never less than 44 |
| `gap` | 4 | points between the bottom of the tab's highlight and the menu |
| `padding_x` | 14 | points either side of a row's text |
| `radius` | 10 | the menu's corner radius |
| `join` | true | the menu and the tab it drops from are one shape: the tab's highlight takes the menu's `fill`, the gap between them is filled, and there is no seam ([Two shapes that meet](#two-shapes-that-meet)); false draws the menu as its own box under the tab |
| `join_radius` | 10 | points: the concave fillet where the tab's edge meets the menu's edge; it shrinks, with the corner beside it, when the step between the edges is narrower than both |
| `max_width_em` | 22 | the widest the menu grows, in the tab label's em |
| `dialog_text_em` | 16 | the widest a row's text is in the signed-in accounts dialog and the `/account` card, in their text's em; longer is cut with "…" |
| `tab_move_threshold` | 12 | distance in points on either axis before choosing between menu selection and tab movement (4–128) |
| `tab_move_bias` | 1 | multiplier on vertical distance when deciding whether horizontal movement wins (0.25–4) |
| `fill`, `ink` | `#2a2a2a`, `#ffffff` | the menu and its text |
| `hover_fill`, `hover_opacity` | `#86c5ff`, 0.5 | the row under the finger |
| `mark`, `mark_ink` | `✓`, `#86c5ff` | the current account's mark |

`/account` is bound in stock `client/window.star` to the `account_menu` shortcut op with the argument `select` (the
op also takes `account`, the signed-in accounts dialog, and `logout`), with or without words after it; they fire with the sign-in card up
too. The window's `ui` carries `login_accounts`, the `/account` card's rows as shown (emails), which Tab completes
after `/account `.

#### Two shapes that meet

Two shapes that meet are one shape, the window's design language (Glenn, 2026-12-05: "all inner and outer edges rounded
as the two join." and "I think this is our design language. No square edges."). A menu that drops from a tab is drawn
with the tab's highlight as one filled outline (`src/joined_shape.h` `joinedOutline`, drawn by `view.cpp`
`joinedPanel`, the one builder every anchored surface uses): the tab's top corners at `tab_style.selected_radius`, the
menu's outer corners at `radius`, and each inner corner a fillet of `join_radius`. Each side is decided on its own:
where the menu stands out past the tab, the tab's edge curves out along the menu's top; where the tab stands out past
the menu, the tab's bottom corner is rounded and its bottom edge curves down into the menu's side; edges within a point
of each other are one straight edge. The tab's label stays over the shape; nothing about keys or the gesture changes.
`window.star` `_JOIN_DEFAULTS` holds the defaults a profile's `account_menu` overrides.

### Editing sign-in and tabs in Starlark

The window calls `app.window` with the active tab, sign-in state, limit offer and `ui`.
The latter includes ordered `tabs` (kind, label, type and group), linked `accounts` (name and label),
`current`, `highlighted`, `dismissed` and the local `draft`. `client/accounts.star` uses those facts
to compose the personal account surface. Returning `account_items` gives the fork control over
prompt and sign-in gestures. Use an empty list to hide the surface or omit the account panel.
Order text and buttons freely. A text item has `text`. A button also has an `action` and may
set `selected`. Both buttons and shortcuts can request the same host operations.

| Operation | Effect |
| --- | --- |
| `focus:ID` | Preview a linked account locally. |
| `select:ID` | Select a linked account for the session. |
| `sign_in:ID` | Select the account, wait for server confirmation, and request sign-in if needed. |
| `dismiss` | Clear the preview and remember dismissal for the active tab and account. |
| `reveal` | Clear dismissal so the policy can show the reminder again. |

For example, a fork can show a single “Continue” button and bind its action to Command-K.

```python
action = "sign_in:" + state["ui"]["current"]
window["panels"] = ["account", "prompt"]
window["account_items"] = [{"text": "Continue", "action": action}]
window["shortcuts"].append(["Command+K", "account_action", action])
```

The account, model and effort selectors take focus within the active tab. The default
`message_card.backdrop_opacity` is 0.5. Opening a selector clears the output selection
and hides the prompt caret. Up and Down move the highlight, Enter confirms and Escape
returns to the draft. The tab strip stays available while a selector is open.

The returned `message_card` controls heading size, card fill, radius, `selected_fill`, `selected_ink`
and `email_weight`. Set `row_height`, `row_gap` and `heading_gap` in multiples of the active body
line height. `selector_width_em` fixes the selector width in body-font units (default 16).
`ask_width_em` fixes the ask card's width (the sign-in code, a secret) the same way (default 40: a whole
75-character code, masked, on one line), never wider than the window less `dialog_margin` each side.
`vertical_extension` adds a percentage of the content height above and below the card (default 10).
`selected_opacity` sets the highlight alpha (default 0.5). `selected_radius` sets its corner radius.
`unselected_weight` sets the ordinary account font weight.
`side_extension` adds a percentage of the content card’s width on each side, from 0 to 50.
Only the background grows.

The client Starlark window may return a `tab_style` object. Set `fill`, `opacity`, `ink` and
`weight` for the strip and its ordinary titles. `divider` sets the color of the full-width, two-point
rule below the tabs (default `#686868`). Set `selected_fill`, `selected_opacity`,
`selected_radius`, `selected_ink` and `selected_weight` for the active tab. Colors use
`#RRGGBB`, opacity ranges from 0 to 1, radii from 0 to 64, and font weights from 100 to 900.
Set `height`, `tab_height`, `leading` and `gap` for strip height, pill height, leading space and space between tabs.
With `reserve_width` enabled, the renderer measures both weights and reserves the wider title.

Return `prompt_style` from the window event to set `fill`, `border`, `ink`, `selection`, `width`
(percent), `radius`, `height`, `padding_x`, `gap`, and `max_lines`.
The prompt selection follows the caret color and pulse. The `selection` color applies to transcript selection and other text controls. Inside the draft the caret has a fixed, pixel-aligned width at each zoom level. At the end it uses the configured block width.
Point sizes follow the user's zoom. The stock client reads these objects from its config.
For the global overlay shortcut, the client handles an independent `overlay` event even
while hidden. Return a physical key code and modifiers, for example
`{"code":"KeyJ","modifiers":"Command+Shift"}`. The stock rule reads `overlay_hotkey`.
Use UI Events physical codes such as `Backquote`, `KeyJ` and `F8`. In-window shortcuts
continue to use logical key names. Applying a client profile updates the global binding.

The `lock` event and its `lock_idle_minutes` value set the iOS client's idle relock, whose lock is live
(`src/main_ios.cpp`, [iOS](ios.md)). The live desktop client does not read them: the signed-in OS session is
sufficient, and nexus adds no unlock prompt or idle relock there ([security](security.md)); only the `--locked`
screenshot fixture builds the desktop lock.

Type `/help` in an AI tab to open the help sheet; no key opens it (Glenn, 2026-12-05: "I don't believe the help hotkey works. or at least, I can't get it to work. I don't think we need a hotkey for help anyway so please remove it."). The sheet, which names keys as the platform's keyboard prints them (a PC keyboard's on Linux and Windows), is a compact popup card in the window's middle, the whole window behind it (tabs included) darkened by `help.dim`, fully modal, that only Escape closes, with the draft untouched. It works while signed out. It shows the slash commands and the keys in groups by function, flowing down balanced columns (one when the window is narrow), one short row per command or key: the keys drawn as keys, then what it does. While it is open it takes every key, click and scroll; the arrows, Page Up and Page Down, Space, Home and End and a trackpad scroll it. The prompt handler answers `/help` with the client-only operation `help`; the window then asks the client policy's `help` event (`app.help`, `_help_sheet` in `client/window.star`) for the sheet as data, made from the live command table (`_COMMAND_HELP`, `_COMMANDS`) and the config's key bindings, so a rebound key shows as rebound. Its groups, words, colours and layout numbers are config (`docs/ui-configuration.md`, "The help sheet"), changed live by asking an AI (`nexus_ui`, docs/ui-configuration.md). A fork can reword or add command rows with the client config's `command_help` map.

`/restart` quits the window and starts it again (`src/client_restart.h`, `models/ClientRestart.tla`): the stock prompt
handler returns `{"op": "restart"}`, alone. It restarts the client only, never the server or any AI's session. The
window keeps what a quit would lose: every AI tab's unsent draft and held message (through the kept drafts), the
selected tab, the layout and the terminals, whether the overlay showed, and a normal window's place. The old window
ends only once the new one is up; if the new one cannot start, the old one stays and says why. An applied bundle from
before `/restart` sends it as a message: the window takes it as the command anyway, never sending it to an AI. On
Windows the handover is the same, over an inherited pipe and the old window's process handle in place of the socket
pair. Not supported on iOS yet, where it says so.

The fork can return `prompt_command` for a draft that should bypass the account reminder.

`repeating_keys` lists the chords whose bindings run again at each repeat of a held key (by default none: tab switching
included, every binding runs once per press; `docs/ui-configuration.md`).

`session_menu_passes` lists the window actions whose bindings still run while the session menu is open, closing it (by
default `new_session`, `archive_session` and `select_tab`); the open menu takes every other key and does nothing with it.

`draft_commands_only: true` says the answer reads a `draft` whose first character is neither `/` nor whitespace
only as "not empty": the window then asks `app.window` again for a keystroke into such a draft only when the draft
starts or stops being one, so typing plain text runs no Starlark and never waits on the rules (Glenn, 2026-12-02:
"every effect and sound should be triggered *immediately*"). A draft that starts with `/` or whitespace is asked
about on every keystroke. The stock rules return it unless a `prompt_commands` entry does not start with `/`; a fork
that reads more of the draft leaves it out, and every keystroke is asked about as before (`keystroke_rules_unit`).
Enter, Command-Enter and Command-Shift-Enter are decided on the press by `app.prompt_key`, as ever.
A slash command runs the same on all three (Glenn, 2026-12-08: "please make sure any slash command can do enter,
cmd-enter, cmd-shift-enter"): a command is local, with no queue to send nor AI to interrupt for it, so the stock
`prompt_key` treats Command-Enter and Command-Shift-Enter on one as Enter, once at its top (`_slash_command`: a Nexus
command, a window command or a removed one), and a command added later gets all three with nothing more. The bindings a
typed command makes (`/account`, `/model` and `/effort` alone) take the three chords (`ui_keys` `submit`, `queue` and
`force_send`), and the window's own ops that needed Enter itself (`sign_out`, `close_session`) take any of the three
(`policy_unit_slash_send_keys`). A `/` line that is no command is a prompt and keeps every row of the LOCKED table.
The prompt handler receives `signed_out` and can return `clear_local` to clear the active
AI's visible history and draft. The window can bind a key to `["replace_draft", text]`.
The stock Tab binding derives its completions from `ui.catalog.models` and `ui.model`.

Return `tab_titles` in current tab order to label tabs, `show_tabs` to show the strip and
`reorder_tabs` to allow dragging. The same window description selects tab groups, plugin types,
panels and shortcuts. Apply the edited rules with `nexus-policy apply client RULES`. The running
window adopts the new program at a frame boundary.

An existing `account_shortcuts` map still sends its configured `account_command` actions immediately. For example,
`"account_shortcuts": {"Command+ArrowDown": "advance"}` asks the server’s
`decide("account_command", context, config)` to choose an account. Server config
`"account_navigation": {"steps": {"advance": 1}, "wrap": false}` stops at the final account. If a profile specifies
both maps for the same chord, `account_picker_shortcuts` takes precedence.

The stock server profile sets `"auto_accounts": true`. Fresh conversations with at least two linked
subscriptions start in Auto. The first signed-in subscription pays, or the first linked subscription supplies
the sign-in card. A same-AI copy inherits the source selection mode. Named defaults follow
`account_default`, either `"first"` (stock) or `"preferred"`. Forks can set `auto_accounts` to false to use
named defaults for every new session.

## The iPhone's form

The client's `window` event receives `ui.idiom` (`phone`, `pad` or `desktop`), `ui.menu` (true while the phone shows
its menu), `ui.tabs` (each tab's `kind`, `label`, `group` and `type`, in the strip's order) and, when the build has
voice, `ui.voice` (`listening` and `speaking`, booleans). On a phone the stock `client/window.star` (`_phone`) returns:

- `panels`: `["menu"]` on the menu. In a tab, `["back"]` followed by the tab's own panels: for an AI tab `transcript`,
  `account` and `prompt`, then `status` when the window has a link status. Up to six panels; `menu` and `back` are
  taken only on the phone's form, and `back` never on an empty window. There is no `voice` panel: an answer naming one
  is refused.
- `show_tabs`, `reorder_tabs` and `focus_prompt` false: no strip, and the prompt takes the focus only when tapped.
  `focus_prompt` is true by default on the iPad and the desktop.
- `voice_mic`: boolean, default false; the menu's microphone and the prompt's dictation microphone are shown only when
  it is true.
- `voice_names`: an object of at most 256 AI names (1 to 64 bytes each), each a list of at most 16 more spoken forms
  of that name (1 to 128 bytes each).
- `tab_titles`: a list of at most 1024 strings of up to 512 bytes, one per tab in the strip's order: the row titles
  and the title of an AI's page. The stock policy gives the Mac's labels (an AI's name capitalized, other kinds through
  `tab_labels`).
- `menu_tabs`: a list of at most 1024 tab indexes (whole numbers from 0 to 1023), the menu's rows in order. An index
  past the last tab is skipped. Absent, every tab is listed in the strip's order. The stock policy sorts by kind in the
  order of `menu_kinds`, each kind in the strip's order, with kinds not listed last.
- `menu_rows` (the stock policy sets a New terminal row while `ui.terminals` holds, then a Hide mode row): rows after
  the tabs, each running a window command as its keyboard shortcut does. A `hide_mode` row is a setting: it shows the
  account menu's `mark` while hide mode is on, and the list stays after a tap; every other row leaves the list. Absent means none. The shape is
  `"menu_rows": [{"title": "New terminal", "command": "open_terminal"}]`, and a malformed list is refused with its
  reason:
  - not a list, or more than 8 rows;
  - a row that is not an object with exactly the two string fields `title` and `command`;
  - a `title` that is empty, longer than 128 bytes, or holds a control character (one line only);
  - a `command` that is not a window command taking no argument: `open_terminal`, `reopen_terminal`, `close_terminal`,
    `close_tab`, `invoke_service`, `clear_composer`, `stop`, `copy_message`, `hide_mode`, `reload_dashboard` or `help`.

  `open_terminal` is Command-T's command: on iOS it opens a terminal on the server (docs/terminals.md).

An AI's name at the top of its page is where the phone's account menu drops from, as the active tab is elsewhere: the
second press of a double tap on it opens the menu (Touch forms of the keys, below).

## Touch forms of the keys

On a touch screen with no keyboard, the keys that open or change something have a touch form that runs exactly what the
key runs: the binding the policy gives the key, through the same path (`src/touch_keys.h`). A touch form shows only
while its key is bound, so a fork that unbinds a key takes its touch form away too.

| Key | Touch form | Runs |
| --- | --- | --- |
| Command-H | the account menu's "Hide mode" row, checked while hide mode is on; on the phone also its list's Hide mode row | `hide_mode` |
| Command-M | the account menu's "Model: <model>" row | `account_action` `picker:model` |
| Command-E | the account menu's "Effort: <effort>" row | `account_action` `picker:effort` |

The rows follow the accounts and the sign-in row, in that order; lifting on one runs its key's binding in the next
round, as the key's press is run. The words are `hide_mode_item`, `model_item`, `model_item_unknown`, `effort_item`
and `effort_item_unknown` (docs/ui-configuration.md). The account menu shows the same rows on macOS, under the mouse.
`touch_keys_unit` checks that each row runs the binding of its key.

A refused window answer is logged with its reason (`nexus: window application: ...`) and the window falls back to the
stock policy's answer. A refused live edit (a bundle or a person's layer) is never drawn in the window: its reason, the
setting named and why, goes to the client log and back only to whoever applied it (AGENTS.md; docs/ui-configuration.md,
"Changing the UI live"). The client config's `phone` object sets the stock policy's choices:

```json
"phone": {"voice": true, "voice_names": {"zhi": ["zhi ya wen"]}}
```

`voice` (default true) sets `voice_mic`; `"voice": false` leaves both microphones out. How replies come back is
no setting: spoken on the menu, text in an AI's page. `menu_kinds`, a list of tab kinds, orders the menu's rows; by default the dashboard
(`sprint`), then AI tabs, then `terminal`. `voice_names` passes through as `voice_names`. How the menu and voice work is in [voice.md](voice.md).

## Fable limit choices

When the provider reports a Fable-specific limit, the AI tab keeps the transcript visible and holds its draft while you choose how to continue. Press Command-Shift-A to switch to the offered account or Command-Shift-O to use the offered model on the current account. Each button also responds to a click. The server supplies the available choices and validates the choice against the interrupted turn.

In the client's `window` event, `limit_offer` is present for an interrupted turn. It contains the proposed `account` and `model` (empty when unavailable), plus `connected` and `waiting` (a choice made and not yet applied by the server: the stock policy then shows no card, and the prompt is back). The stock policy renders the `limit_choice` panel using `label` for the question and `limit_account_label` and `limit_model_label` for the buttons. Change the wording in the fork's `client/window.star`. Set `limit_choice_keys` in the client configuration to customize the bindings, for example:

```json
{"limit_choice_keys": {"account": "Command+Shift+A", "model": "Command+Shift+O"}}
```

## GitHub for an AI

nexus_github moves from the rpc driver's broker, which ran bare `gh` on the server's login, into nexus-server.
`policy/rules/server/github.star` decides each call (the `github_call`, `github_release` and `github_git` events
above): the commands, subcommands, API endpoints and GraphQL mutations an AI may use, every argument check the broker
made, the repository each call reaches and whether it writes. The server checks that against the credential's grant,
then runs gh through `nova-secrets exec --only <name>` with GH_TOKEN taken from that name, an empty GH_CONFIG_DIR of the
call's own (and XDG_DATA_HOME and XDG_STATE_HOME with it, so no extension of the login's runs), GH_PROMPT_DISABLED=1 and
none of the login's GH_* or GITHUB_* variables (`src/server/github_call.h`). Whatever the policy says, gh's auth, config,
extension and alias commands never run, and no `--jq` naming the environment does. A release goes through the
repository's own release tool (`tools/release.py` today), never a bare tag.

## The process wall

Glenn, 2026-11-30: "by default it accesses the one work directory where the AIs are under, and tmp dirs and that's
it". macOS charges every file a process under nexus-server opens to nexus-server, so a command an AI runs that walks
the home directory puts up "nexus-server would like to access your Music / Photos / Desktop" on the person's screen.
Nothing nexus starts may read or write the home directory beyond this list:

| Grant | Directories |
|---|---|
| nexus-server's own wall | the AIs' work root (`process_wall.work_roots` in `config.json`, `~/NexusWorkspaces` by default), each AI's own directory on this machine (the drivers file's `ai` rows and `ais.json` instances), the temporary directories (TMPDIR as given and resolved, its parent `/private/var/folders/<a>/<b>`, `/tmp`, `/private/tmp`) |
| what one AI writes | its own directory (`--cwd`), its own temporary directory (`policy::aiTemp`, below), and the extra directories `ais.json` names for that AI (`--write-dir`, each named and justified there); never another AI's directory or the work root, limited or not (`policy::limitedWall`, owner, 2026-11-30: "writes are the AI's own work dir plus tmp, for every AI"). An AI configured admin in `ais.json` (sandbox disabled; any AI may be set so) is unlimited by design, and a `--no-sandbox` a drivers line gives any other AI is taken off: it starts walled |
| read only | an allow-list of the system's roots (`/usr`, `/bin`, `/sbin`, `/opt/homebrew`, `/opt/local`, `/System/Library`, `/System/Cryptexes`, `/System/Volumes/Preboot/Cryptexes`, `/System/iOSSupport`, `/System/DriverKit`, `/Library/Developer`, `/Library/Frameworks`, `/Library/Apple`, `/Library/Java`, `/Library/Preferences/com.apple.dt.Xcode.plist`, `/private/etc`, `/private/var/select`, `/private/var/db/timezone`, `/dev`, and `/private/var/run/com.apple.security.cryptexd/mnt`, where cryptexd mounts the Metal Toolchain `xcrun metal` runs), never `/System`, `/Library` or `/Applications` whole (`/System/Volumes/Data` is every home directory by firmlink; `/Library` holds the privacy database), this build's own directory (`~/.nexus/server/builds/<hash>`), and `process_wall.reads` |
| the harness only | each harness's own state, where its sign-in lives (`~/.nexus/server/harness/<harness>/<account>`, the HOME every RPC harness and Claude run with); never given to a command an AI runs |

Not Music, Pictures, Movies, Documents, Desktop, Downloads, `~/Library` (Mail, Messages), `~/.ssh`, the rest of
`~/.nexus`, another user's folder or the rest of a volume. `policy/rules/server/wall.star` computes the lists from
the context the server gives (the `process_wall` event); `src/policy/host.cpp` `wallFloor` then drops, whatever the
policy says, a path that is not absolute and plain, holds a colon, is the root, the home directory or above it, is in
`~/.ssh`, or is in `~/.nexus` other than its builds and harness state. A failing policy gives empty lists: nothing
is granted, never more.

The server computes the wall each time it starts a driver and puts it in the driver's environment as
`NEXUS_WALL_READ` and `NEXUS_WALL_WRITE` (colon-joined). Each walled launch holds to it:

- `nexus_sandbox` (`tools/nova` `wall.go`): every `read` must be inside `NEXUS_WALL_READ` and every `write` inside
  `NEXUS_WALL_WRITE`, as given and as the file system resolves it (a link out is refused). A grant outside is
  refused before nova-sandbox runs, with exit 2 and the allowed list. Without the variables no grant is made. A `run`
  that names no `read` and no `write` is given one: the AI's work directory, read only, which the driver passes to
  nexus-nova after the sandbox (never the AI), checked as any grant, and the command runs there; a probe such as
  `uname -a`, `ls` or a one-line python runs cold. With no work directory from the driver the run is refused in one
  line naming `read`. A wall
  root that is, or has since become a link to, the root, the home directory or a directory above it holds nothing.
  nexus-nova passes each grant resolved and the wall itself to nova-sandbox, which checks every grant again on the
  resolution it builds the wall from (on Linux, on the descriptor each rule is added by): a directory a link replaced
  after the first check is refused, never granted.
  For every AI not configured admin, limited or not, the server narrows both variables to that session's own wall (`policy::limitedWall`): its
  own directory, its `--write-dir`s and the temporary directories to write, those, its `--read-dir`s and the read-only
  roots to read, so its nexus_sandbox grants never reach another AI's directory. Its `--keep-out`s go in `NEXUS_WALL_DENY`:
  a grant inside one is refused, and nova-sandbox gets each as `--deny`, so a grant of the AI's own directory never
  reaches a keep-out inside it (macOS denies it in the profile; Linux, which cannot take a directory back out of a grant,
  refuses to start and the AI grants the directories beside it). A run starts in its first granted
  directory, a write before a read: the driver's own working directory is the server's, which no grant may name.
  Its command reaches no unix socket, even inside a `write` (on macOS as on Linux): another session's sockets, the ssh
  agent's and tmux's are in the temporary directories it may write. It never gets the login's `SSH_AUTH_SOCK` or the
  fleet's `NOVA_*` settings to pass on. The network outside stays open unless `netDeny` closes it.

The drivers keep their own sockets (the GitHub grant's, the work routes', the bus listener's and the project tools'
MCP socket) in `/var/tmp`, never in `/tmp` or TMPDIR, which every sandbox may write: no AI's command can remove another
session's socket or reach it through a grant, and each sandbox is allowed its own sockets by name.
The RPC drivers' project shell writes the project and its private scratch (its TMPDIR, inside the AI's own temporary
directory), and no shared temporary directory: not `/tmp` or `/private/tmp` (nova-reserve's one directory in `/var/tmp`, below, is the only other), as in every other harness's
wall (`drivers/rpc/nexus_rpc/project_tools.py` `shell_command`; before 2026-12-04 it also wrote `/tmp`, which put every
AI's scripts in the one directory a stale scratchpad once held the person's keys in). It also writes the
AI's own memory directory (`docs/accounts.md`, "Where an AI's memory lives"), that one directory and never another AI's
or the rest of `~/.nexus`; Codex's profile writes it too.
The one other place in `/var/tmp` an AI's command writes is nova-reserve's machine directory, `/var/tmp/nova-reserve`
(by its real path, `/private/var/tmp/nova-reserve` on macOS, and only when it is a directory, never a link): a
reservation taken inside the wall opens its `gate`, `all` and slot locks there to write. The RPC drivers' project shell
grants it (`drivers/rpc/nexus_rpc/account_runtime.py` `nova_reserve_dir`), and Claude's sandbox
(`drivers/claude/src/wall.ts` `novaReserveDir`); a machine without one gets nothing more, since making it would need
`/var/tmp` itself. Codex's profile does not grant it (2026-12-03): a Codex AI's own commands write its work dir and
nothing of `/var/tmp`, and it reserves through its project shell. The nova-reserve stand-in steers only `set` to nexus_reserve (`policy/nova_steer.py`): `run` and
`status`, from the AI or from a test or a Makefile it runs, reach the real nova-reserve, so a build inside nexus takes a
slot in the host's one ledger, counted with every other build on the machine, and runs inside the same wall.

- Codex, for an AI that is not limited (`drivers/rpc/nexus_rpc/codex_account.py`): its permission profile reads
  `:minimal` and the wall's read list, the nova stand-ins and the person's git and shell settings files, never `:root`
  (the whole disk). A limited AI keeps `:minimal` and its own directory. Both read the system perl runtime
  (`/System/Library/Perl`, read only), which `:minimal` leaves out and `/usr/bin/shasum` and the other `/usr/bin` perl
  scripts need to start.
- Claude, for an AI that is not limited (`drivers/claude/src/wall.ts` `processWallDirs`): its sandbox and file tools
  get a limited AI's reads and writes, widened to its own wall's directories, never all of the home directory; with
  no wall named it is walled all the same, to its own directory and the temporary ones. On macOS its sandbox's reads
  are an allow-list: `denyRead: ['/']` and `allowRead` the system roots above, every PATH directory, the Xcode the
  developer tools name, its own directories and the temporary ones (on Linux, where bubblewrap cannot deny `/` and
  grant inside it, the data roots are denied). A wall directory that holds or is inside a path the driver protects
  (the session's own `.claude` settings, `~/.nexus`, a keep-out) is left out.
- Every AI not configured admin has a temporary directory of its own, and no other (owner's security sweep,
  2026-11-30: tmp in every wall is a per-AI tmp, never `/tmp`, `/private/tmp` or the whole TMPDIR parent, where a
  stale scratchpad held the person's keys, readable by every AI): `nexus-ai-<its directory's name>-<8 hex of its
  directory>` inside the server's TMPDIR as resolved (`policy::aiTemp`), made 0700 by the server and refused unless it
  is the login's own directory, not a link, that no one else can enter (`ownTemp` in `src/server/drivers.cpp`). The
  server passes it as the driver's `TMPDIR` and `TMPPREFIX` and as the wall's only temporary directory, so
  `NEXUS_WALL_READ` and `NEXUS_WALL_WRITE` hold no shared one. The Claude driver grants `TMPDIR` and Claude's own
  short directory beside it (never `/tmp` or `/private/tmp`): `nx-<8 hex of TMPDIR>` in `/tmp` by its real path, made
  0700 by the driver and given as `CLAUDE_CODE_TMPDIR` (`env.ts` `claudeTmpOf`). Claude keeps each command's
  directory file and output there, and with none it falls back to `/tmp/claude-<uid>`, shared by every AI of the
  login; a path through the `/tmp` link is refused by the allow-list even where its folder is granted, so every
  command of a walled AI on macOS exited 1 (nightly 47096329650). The Codex driver makes the AI's temporary directory
  for each start (owner only, removed at the end) inside the temporary directory the server made for that AI and named
  as its `TMPDIR` (`codex_account.temp_parent`): its parent is then a directory no command in Codex's profile writes
  (the profile writes the new directory, not the one around it), in the server's own temporary directory. Where the
  server names none, or names one inside `/tmp` or `/var/tmp` (Codex's `:minimal` writes those whatever the profile says), it is made inside the AI's work dir as before
  (in its `.git` when that is a directory, so git never shows it: `codex_account.work_temp_parent`); the work dir is
  the AI's to write, so there the check at each start is all that keeps it at its name. One the server made that is
  not the directory itself refuses the start; the work dir never stands in for it. Its profile writes the work dir and nothing of the shared temporary
  directories (owner, 2026-12-03: sandboxes write only their own work dir). Codex's `:minimal` grants `/tmp`,
  `/private/tmp`, `/var/tmp` and `/private/var/tmp` read and write whatever a plain `none` says (codex 0.153.4,
  measured on mini-m5 and the studio), so each real root is denied by two globs Codex does enforce, `/private/tm[p]`
  for the directory and `/private/tmp/**` for what is in it (`codex_account.SHARED_TMP_ROOTS`, `shared_glob`); a root
  that holds a directory the AI is given (a test's tree when TMPDIR is unset) keeps the plain `none` instead. The
  login's temporary directory and its parent are `none`, and no file of `~/.ssh` is read. The admin keeps the server's
  temporary directories.
- A conformance check holds this for every harness: `drivers/rpc/test_parity_tmp.py` names each harness the RPC driver
  serves (Codex, Grok, Antigravity, Muse) and fails for one with no check, a profile that writes a shared temporary
  directory or a shell that does; `drivers/claude/test/unit/parity-tmp.test.ts` does the same for Claude.
- Every walled AI's temporary files and caches are in its own temporary directory: `TMPDIR`, `TMPPREFIX`,
  `PYTHONPYCACHEPREFIX`, `XDG_CACHE_HOME`, and `GOCACHE` and `npm_config_cache` where none is set (`env.ts`
  `cacheEnv`, `account_runtime.cache_env`), so no tool reaches for a cache outside the list (Apple's `python3` writes
  its bytecode under HOME's `Library/Caches` otherwise).
- Grok and Antigravity run whole inside their own walls (their account and room only): sandbox-exec profiles on
  macOS, and on Linux nexus-sandbox with the same grants as Linux can say them (`grok_account._command`,
  `antigravity_account._command`): only the harness runs (`--exec`), it reads its account and writes its own data and
  temporary directory, and it connects by TCP to port 443 only (`--net-tcp`); Antigravity's language server also
  listens on an ephemeral port of its own, which it connects to. Its project tools are reached through
  `nexus-sandbox dial` over a descriptor the driver passes in (`--dial-fd`, `dial.py`), since no unix socket is
  reachable in the wall. Where Linux says less than macOS: Landlock filters TCP by port, not host, so port 443 (and
  for Antigravity the ephemeral range) is reachable on any host, where macOS allows the ephemeral ports on localhost
  only; DNS goes over UDP, which stays open, where macOS allows the system resolver only; and a fork is not refused
  (macOS refuses Grok's fork without project tools). Muse has its shell, writes and file reads off. Each RPC driver's login-shell probe for PATH (`project_tools.login_path`) starts
  in `/`, not the home directory.
- `ais.json` `admin` (`--no-sandbox`) is the one exception: that AI runs with no sandbox, as the person. So no other
  AI's wall writes the admin's directories on this machine (`policy::adminKeptOut`): what another AI left there would
  run as the person. A write directory that holds one (the work root, when the admin works under it) becomes read
  only for the other AIs, whose own directories in it stay writable as their own entries; the temporary directories
  stay writable. A launcher reads an AI's standing instructions from the commit it checked, never the working tree.

- An AI's configured directories (`ais.json` `writable_dirs` and `readable_dirs`, the driver's `--write-dir` and
  `--read-dir`) are named by the server and opened by every layer under it as the file system resolves them, so a
  link put in one's place would make the wall grant the link's target (`~/.ssh`, `~/Documents`, another AI's
  directory). Each is granted only as an existing directory that is its own real path (no link in any component),
  never the home directory or above it, never `~/.ssh`, `~/.nexus`, `~/.config/nova-bus` or a credential store (nor
  one holding them), and never strictly inside a directory an AI writes, whose writer could rename it. The floor is
  one list, `policy/wall_floor.txt`, which `policy/wall_floor_gen.py` writes into every layer (a test fails while a
  copy differs). Who writes what is one list too, `NEXUS_AI_WRITERS`: the server names each AI's `ais.json` directory,
  its instances', each AI's memory directory and the temporary directories, and the launcher adds the registry's homes and `writable_dirs` and
  hands the whole on to the driver. `policy/ai_identity.py` refuses the driver's start on a bad registry directory;
  the server starts a driver without a refused `ais.json` read directory (`policy::withoutRefusedDirs`) and says so in
  the session; the Claude and RPC drivers check each one again before they grant it. On macOS a real path is taken in
  its case on disk and the floor and the writers are compared in one case, so `~/.SSH` is `~/.ssh`. nexus-nova and
  nova-sandbox hold a wall root that is a link, or has one in its path, to nothing, judge each grant as it resolves,
  and never grant the floor; on Linux nova-sandbox opens a granted directory with `openat2(RESOLVE_NO_SYMLINKS)` where
  the kernel has it. `models/ConfiguredDirs.tla` holds that a granted path is its own name, off the floor and inside
  the wall's roots; its reversed witnesses (the name alone checked, the real path alone, which a swap between the
  check and the open defeats, or the registry's writers alone) are caught.
- A directory the wall grants an AI to write is its own real path at every start. This holds of each one: the AI's own directory (`--cwd`), its memory directory
  (`--memory-dir`), its own temporary directory, each configured write directory, and the project shell's workspace.
  Each is granted by its name, so at each start it must be the directory itself: no link at its name or in its path,
  a directory, owned by the person nexus runs as. Each layer looks at it once per start and grants the path that look
  found, never the name resolved again, so a name another process changes in between is refused or granted as the
  directory that was checked, never as what stands there later. One that is not the directory itself is never resolved
  and granted as what it names: the AI is not started, and the session says which directory and why (`policy::grantRootsRefusal` and `ownTemp` in the
  server; `grant-root.ts` in the Claude driver, at the start, the memory, the wall and the check; `wall_dirs.root_refusal`
  in the RPC drivers, for the start, the project shell's workspace and memory, and Codex's profile; `writeRootRefusal`
  in nova-sandbox for every `--write`). An AI whose own temporary directory is refused is not started either: it is
  never left to the login's temporary directory. On macOS the system's own links at the root (`/tmp`, `/var`, `/etc`)
  and the case of a name are the same directory, and what is granted is the real path. While the AI runs, what keeps a
  granted directory at its name differs by wall. nova-sandbox's macOS profile denies removing or renaming each
  `--write` directory, and each directory between a `--write` and a path the wall names inside it (another `--write`,
  a `--deny-write`, a `--deny`), after every grant; files and directories inside stay the command's to create, rename
  and delete. On Linux Landlock grants a `--write` directory's contents and nothing on its parent, so a `--write`
  directory that is inside no other `--write` of the same wall keeps its name; one inside another `--write` (`--write A
  --write A/x/y`) does not, since the outer grant writes the directories that hold it, and there the check at the next
  start is what holds. Claude and Codex write their own sandbox profiles, which nexus cannot edit: for them the check
  at each start is the guard. A directory whose parent another wall writes (an AI's directory inside one that a second
  AI is granted) can be moved by that wall's commands; the check at each start refuses it then. A configured
  directory is kept out of such a place for the writers `NEXUS_AI_WRITERS` names (each AI's directory, its instances',
  its memory directory and its configured write directories, the registry's homes, the temporary directories), and
  `ConfiguredDirs.tla` checks that rule for those lists; a directory some wall writes that is on none of them is
  outside it. The process wall's read list (`NEXUS_WALL_READ`) is read as each name is found once, and one found on the
  floor is not read, whatever its name. `models/ConfiguredDirs.tla` adds the AI that moves a directory it is granted and
  leaves a link at its name (`MoveOwn`), while another session of the same AI starts, and holds that every grant is
  still of the name itself because a start grants the name its check found; its reversed witnesses (the start, or a
  wall built while the AI runs, resolving the name and granting the result, or a start that looks the name up again
  after its check) are caught.

To widen it for your machine, add a directory to `process_wall.work_roots` (read and write) or `process_wall.reads`
(read only) in your fork's `config.json` and apply the server side again. The floor above still holds.

The same directories are where nexus cleans up after the AIs: build output, caches, its temporary directories and
finished ssh jobs, on a timer and when a disk runs low. The `housekeeping` keys in `config.json` set what goes and
when (docs/housekeeping.md).

`models/ProcessWall.tla` models a walk (`find /`, `find ~`, `find ../../..`) against the allow-list: no read of a
private folder reaches the OS, every read that does is on the list as the file system resolves it (the firmlink
folded), and the home directory and the directories above the AI's are never listed. Its reversed witnesses
(`models/witnesses/WProcessWall*.cfg`) add `~`, `/System` and `/Library` whole, or the work root, and each is caught.
The four code lists of system roots are checked equal to the model's by their own unit tests.

## No command acts on a root

Owner, 2026-11-30, after an AI's `find / -name tla2tools.jar` walked the disk and put up macOS's Apple Music, Photos
and network volume prompts: "find / is explicitly forbidden" and "also anything that acts on the root dir is
forbidden". No command an AI runs acts on `/`, the home directory, `/Users`, `/Volumes`, `/Library`, `/System`, or a
directory above the AI's own, whether named as an argument, as a glob's fixed part (`/*`), or as where it runs (`cd /`,
`cd ..` above its own); `mdfind` is refused anywhere. Paths are decided as they land: `~`, `$HOME`, `..`, links and the
`/System/Volumes/Data` firmlink resolved first. The rule is refused before the command runs, with its words, in each
place nexus sees an AI's command: the Claude driver's PreToolUse hook for Bash and the file tools (`roots.ts`, for the
admin with no sandbox too), `project_shell` (`roots.py`) and `nexus_sandbox` (`tools/nova/roots.go`). The three answer
one shared corpus, `tests/wall/root-commands.txt`. Every AI's standing instructions carry the rule
(`drivers/rpc/nexus_rpc/file-access-rule.txt`): locate a program with `command -v` or a known path.

Codex, Grok and Antigravity run their own shells, with no hook nexus can refuse a command in; for them the
allow-list wall is what holds (a walk is denied at `/Users`, `/Volumes`, `/Library` and `/System`, before macOS is
asked). `tests/wall/privacy_scan.cmake` (ctest `privacy_unit_scan`) fails when the macOS client declares a privacy
usage description, a target links a privacy framework, or nexus's own sources name a privacy API or a guarded folder.

## No kill by pattern reaches nexus's own processes

2026-12-18: an admin AI cleaned up its own hung clones with `pkill -f "git-mas.tailbd3740.ts.net"`. Every walled AI's
driver carries that host on its command line (`--git-host`, `--ssh-login`), so the pattern matched them too, and four
AIs' drivers were ended by SIGTERM mid-turn, three minutes before a deploy that was then blamed for it. A walled AI's
shell cannot signal a driver (its sandbox signals only its own children); an admin AI's can. So the Claude driver's
PreToolUse hook (`nexus-kill.ts`, for the admin with no sandbox and the walled alike) refuses a `pkill`, `killall`,
`kill -1`, a `kill` of a listed pid, or a `kill` fed by `pgrep`, when what it selects includes one of nexus's own
processes: the server, everything it started (each AI's driver, bus hook, service) and below, except what this AI's own
harness started (its shells and their children), which stays the AI's to end. The refusal names the pids it would have
hit and says to list with `pgrep -fl` and kill those pids. A command run on another machine (`ssh host pkill ...`) is
that machine's. The process table is read only for a command that kills.

When a driver is ended by a signal nexus did not send (nexus signals a driver only while it ends it), the server says
so: the failure line reads `<ai>'s driver was ended by signal 15 (Terminated: 15), a signal nexus did not send: a
process outside nexus ended it (...)`, and `nexus_bus_status who` gives that as the why, never "by itself".

## An AI never offers the person's own SSH keys

AI sessions on the person's Mac run as the person's login, whose `~/.ssh` holds the person's own keys (`id_*`).
2026-12-18: a rule in a brief said never to use them, and an admin AI's `ssh -v -F /dev/null root@138.199.242.142` (no
`-i`, no IdentitiesOnly) offered every `~/.ssh/id_*` to a new host all the same. So the Claude driver's PreToolUse hook
(`ssh-identity.ts`) refuses a shell command that runs ssh, scp, sftp, rsync to `host:path`, or a git push, fetch, pull,
clone, ls-remote, `archive --remote`, `remote update` or `submodule update` that is not plainly local or https, unless
every ssh it starts says `-F /dev/null`, `-i <key>` (or `-o IdentityFile=`) and `-o IdentitiesOnly=yes`, and each key is
an allowed one. `-F /dev/null` is required because IdentitiesOnly still offers every IdentityFile a matching Host block
of `~/.ssh/config` names, beside `-i` (the person's config names `~/.ssh/id_ed25519` under `Host *.tailbd3740.ts.net`).
A key named `id_*` is refused wherever it is and whatever the list says; under `~/.ssh` only the keys on the allow list
go: `rowan-pq`, `rowan`, `fleet-recovery`, `nova-localhost` and the per-AI keys nexus issues (`nexus-ai-login/*`,
`nexus-git-mas/*`, `nexus-git-robot/*`), or, when the server has it, `~/.nexus/server/ssh-identities.json`
(`{"allow": [...]}`, paths under `~/.ssh`, `*` within one segment), which replaces that list; a file that does not read
refuses every ssh. Agent forwarding (`-A`, ForwardAgent other than no) and jumps (`-J`, ProxyJump) are refused outright.

git's ssh comes from `GIT_SSH_COMMAND` (a prefix, `env`, or an `export` earlier in the line) or
`git -c core.sshCommand=...`, and must be such an ssh. A remote given by name (`git fetch origin`, a bare `git push`)
is refused without one: its URL, and so whether it is ssh and which `~/.ssh/config` alias it goes through, is not in the
command. Fetch with the URL itself (`git@github.com:org/repo.git`), since `-F /dev/null` drops the config's aliases.
rsync's ssh comes from `-e`/`--rsh` or `RSYNC_RSH`. Variables and zsh arrays the line sets (`S=(ssh -F /dev/null ...)`,
`"${S[@]}" host`) are read; an ssh whose program or options are a variable the line does not set is refused, saying so.

The hook is the unwalled AI's (`rootHooks`: the admin mark, `--no-sandbox`), whose shell reads `~/.ssh`. A walled AI's
shell cannot read `~/.ssh` at all (the wall's floor), and its git and bench ssh go through nexus's own routes, so the
hook is not on it. It reads text, as the kill and root rules do: what a script file or a here-document runs is not seen.

## Server timers and limits

Glenn, 2026-11-30: "Ideally we make Nexus.app as small as possible, with everything in starlark and data". The server
binary keeps the primitives (a deadline, a count); how long and how many are policy. Every one is a named key of
`server_limits` in `policy/rules/config.json`, which ships with today's value, so a fork that names none behaves as the
build always did. Leave a key out to keep its default; the stock `server.star` answers the `server_limits` event with
the object as written.

The server reads the policy's answer again each second, so an applied edit (`nexus-policy apply server policy/rules`)
takes effect with no restart: a deadline already running keeps the value it was set with, and the next one uses the
new. `nexus-server config reload` reads it at once. Each value has a range. A value outside it, a key this build does
not know, or a value that is not a whole number is refused whole, never clamped: the values in use stay, the server logs
`policy: server_limits ... outside ...` once, and `config reload` answers `refused: server_limits: ...` and applies
nothing. A command that runs apart from the server (`nexus-server new`, `config sign-in`, the check after a reload) reads
the same keys once and, on a refusal, says so and uses the built-in values. Times are milliseconds.

| Key | Default | Range | What it is |
|---|---|---|---|
| `new_limit_ms` | 30000 | 1000 to 3600000 | `nexus-server new`'s last-resort wait for a server to start and answer |
| `probe_ms` | 20000 | 1000 to 600000 | the longest an AI's health check (a driver started with `--check`) may take before it is stopped and the AI shows unknown (a timeout is no verdict) |
| `probes_at_once` | 3 | 1 to 32 | how many health checks run at once |
| `not_ready_recheck_ms` | 30000 | 1000 to 86400000 | how often an AI shown not ready is checked again |
| `ready_recheck_ms` | 900000 | 1000 to 86400000 | how often an AI shown ready is checked again |
| `login_check_ms` | 3600000 | 60000 to 86400000 | how often the stored logins' ends are checked |
| `signin_deadline_ms` | 600000 | 10000 to 3600000 | how long a claimed browser sign-in has before it is ended |
| `signin_kill_grace_ms` | 2000 | 100 to 60000 | a sign-in process ended: the wait between SIGTERM and SIGKILL |
| `signin_helper_ms` | 2000 | 100 to 60000 | the sign-in helper's wait to say its line |
| `signin_replay_ms` | 5000 | 100 to 60000 | a sign-in replay's wait for an answer |
| `bus_delivery_timeout_ms` | 8000 | 1000 to 120000 | nova-bus's `--exec` deadline for one delivery |
| `bus_retry_ms` | 2000 | 100 to 60000 | the wait before a bus hook that exited is started again |
| `bus_refused_retry_cap_ms` | 30000 | 1000 to 600000 | the cap of the doubling restart wait while an inbox keeps refusing (it starts at 1 s) |
| `bus_release_wait_ms` | 5000 | 4000 to 60000 | how long a hook asked to release its inbox is waited for before it is killed (nova-bus's own clean exit takes up to 4 s) |
| `max_recoveries` | 3 | 0 to 100 | recoveries of a broken session within one window before it shows red (0 turns recovery off) |
| `recovery_window_ms` | 600000 | 1000 to 86400000 | the window `max_recoveries` is counted in |
| `recovery_backoff_ms` | `[5000, 30000, 120000]` | 1 to 16 entries, each 0 to 3600000 | the wait before each recovery, by the number already run in the window (the last repeats) |
| `max_failed_starts` | 3 | 1 to 100 | failed driver starts in a row after which none starts until the person's next prompt |
| `hello_ms` | 10000 | 1000 to 300000 | a driver's start to its hello |
| `stop_ms` | 10000 | 1000 to 300000 | a stop to its turn's done |
| `end_grace_ms` | 2000 | 0 to 60000 | closing a driver's input to SIGTERM |
| `term_grace_ms` | 2000 | 0 to 60000 | SIGTERM to SIGKILL |
| `limit_refusal_grace_ms` | 1000 | 0 to 60000 | a limited start whose hello lacks `limit`: the wait for the line that says why |
| `tool_answer_bytes` | 65536 | 4096 to 98304 | the largest `nexus_*` tool answer given whole; a larger one is given as its head, the path of a file holding all of it, and how to read it (below, "A tool answer too large for one turn") |
| `tool_head_bytes` | 8192 | 512 to 98304, at most `tool_answer_bytes` | the head of a larger answer shown in the turn |
| `tool_spill_file_bytes` | 67108864 | 65536 to 1073741824 | the most of one answer a spill file holds (its start; the answer says when it was cut) |
| `tool_spill_keep` | 32 | 1 to 1000 | spill files a driver keeps; it removes its oldest past this |
| `child_stall_ms` | 900000 | 60000 to 86400000 | a sub-agent that shows no step for this long is shown stalled: left out of the child-agents count (no pip) and named stalled in `nexus_health`, never ended; a step brings it back (Antigravity's driver, the one whose harness reports a sub-agent running while it does nothing; Muse's, for a sub-agent whose status has stayed accepted or starting that long, which may be a spawn Muse admitted and could not start or a healthy child slow to start, and is no pip until its status changes; Muse's `nexus_health` readout is its slot readout, which names no child stalled) |
| `turn_stall_ms` | 1200000 | 60000 to 86400000 | a turn open this long with no output of any kind from its driver (no text, no tool call, no child agent's change, no end), while `turn_stall_messages` or more messages delivered into it since wait unanswered, is shown stalled: `nexus_bus_status who` says `stalled` with since when and how many, and each admin AI is told (friend-status kind `stalled`); nothing is ended for it (`src/server/turn_stall.h`, `models/Supervisor.tla` `StallTruthful`) |
| `turn_stall_messages` | 2 | 1 to 1000 | the messages delivered into a quiet turn, after the one that opened it, that make it stalled (with `turn_stall_ms`) |

The four `tool_*` keys reach each driver as `NEXUS_TOOL_ANSWER`, and `child_stall_ms` as `NEXUS_CHILD_STALL_MS`, when it
starts, so a change applies to drivers started after it.

### A tool answer too large for one turn

Every harness's driver gives a `nexus_*` tool's answer the same way (`drivers/claude/src/result-cap.ts`,
`drivers/rpc/nexus_rpc/result_cap.py`). An answer up to `tool_answer_bytes` is given whole. A larger one is given as its
first `tool_head_bytes`, then one note: the full size, the path of a file holding the whole answer, a line saying how
to read it (the AI's file tool, or `sed -n` and `grep` in its shell), and how to ask the tool for less. The file is in
the AI's own work dir, which every harness's wall reads (its TMPDIR is not inside Codex's wall), in a folder
`.nexus-spill-*` of that driver's own, private to the login, holding a `.gitignore` of `*` so git never shows it. The
wall is not widened for it. A nexus tool helper's output reaches the driver whole up to `tool_spill_file_bytes`'s
default (nexus-sprint no longer cuts at 64 KiB itself). A driver keeps its newest `tool_spill_keep` files; housekeeping removes a quiet spill folder
(`docs/housekeeping.md`). When the file cannot be written, the answer is cut at `tool_answer_bytes` and the note says
why the whole answer could not be kept: never silently.

The driver's `long_turn_seconds` (above) and the text of the interrupted prompt are separate policy. What stays in the
binary is not a policy choice: the lock and handover waits of `nexus-server`'s own start, stop and swap (they bound
each other: `models/` and `src/server/handover.h` keep their sums), the control socket's per-request timeouts, and the
unit-test seams.
## Credentials

Glenn, 2026-11-30: one central configuration chooses every key and login an AI's work runs on, a default for all
AIs and an optional entry per AI; no driver or harness chooses one, and nothing falls back to the person's own gh
login or ssh keys. The file is `nexus-config/credentials.json` in the server directory, read at every call of
nexus_github, nexus_ssh and git-connect (whose hosts are a closed list: "Git hosts" below); an entry names a
nova-secrets key, never a value:

```json
{
  "logins": {"rowan-claude": {"account": "rowan-claude", "secret": "ROWAN_GH_TOKEN"}},
  "identities": {"fleet": {"secret": "NEXUS_FLEET_SSH_KEY", "user": "nova", "hosts": ["*.tailbd3740.ts.net", "hetzner2"]}},
  "default": {"github": "rowan-claude", "ssh": ["fleet"], "repos": {"robotgamedevelopers/*": "read"}, "hosts": ["hetzner2"]},
  "ais": {"stella": {"github": "stella-bot", "repos": {"robotgamedevelopers/nexus": "write"}}}
}
```

Two levels and no third: an AI's own `github` (or `ssh`) before the default's, else the call is refused, naming what
to add. An ssh identity is the first of the AI's own whose `hosts` match the host (exact names, or `*`, `?` and `[a-z]`
patterns), else the first of the default's. An AI's own `repos` (owner/name, owner/* or *, each `read` or `write`) or
`hosts` replace the default's; present and empty grants nothing. The admin AI (`ais.json` `admin`) may reach every
repository and host, on the credential the file resolves. The grant is checked before the credential, so an AI with
no grant learns nothing of the logins. Every refusal starts `CREDENTIALS REFUSED`, and says whether it is for want of
a grant or of a credential.

The file is read strictly: an unknown field, a login or identity an entry names that the file does not define, a
malformed name or level, a null, or a key named twice in one object refuses every call, naming the place. The server
reads it only as a regular file of its own login that no one else can write, never through a link
(`src/server/credentials.cpp` `readCredentialsFile`); no file is nothing configured.

The choice is the server policy's: `policy/rules/server/credentials.star`, the `credentials` event. The server
(`src/server/credentials.h` `decideCredential`) passes the call and the file, and checks the answer before it acts:
a call that runs names its credential by names only (the key a nova-secrets key's name); anything else is refused. It
logs the policy's one line, names only. `models/Credentials.tla` is the model; `tests/server/credentials_walk.cpp`
binds it to this module through the server's own call.

## Git hosts

An AI's git reaches its repositories' remote through git-connect, and git-connect reaches only the hosts of a closed
list: `github.com`, always (user `git`, port 22, its key known as `github.com`; it cannot be redefined), and the hosts
the person names under `git_hosts`. With no `git_hosts` there is one host, github.com, reached exactly as it was
before there was a list.

```json
{"git_hosts": {"git-mas.tailbd3740.ts.net": {"user": "git", "port": 22, "host_key": "git-mas.tailbd3740.ts.net",
                                              "aliases": {"rowan": "git-mas-rowan"},
                                              "repos": {"rowan": ["mas-bandwidth/ideas", "robotgamedevelopers/*"]}}}}
```

`user` is the login git's ssh uses on the host, `port` its ssh port, and `host_key` the name its key is pinned under
in the known_hosts file: the key is never learned at a call (`StrictHostKeyChecking=yes`), and a host whose key is not
there is not reached. `aliases` gives each AI its own ssh alias for the host, an entry of the server login's ssh
configuration whose key is that AI's alone; no two AIs of a host may hold the same one. `repos` (optional) gives an AI
repositories on the host beyond its home: a list of 1 to 256 entries, each `"owner/name"` (exactly that repository) or
`"owner/*"` (every repository of that owner and no other). Owners and names are as a remote spells them (letters,
digits, `.`, `_` and `-`; no `..`, no `%`, one `/`, no `.git` at the end, no entry twice), and matching is exact, case
and all: `owner/*` never takes `owner-x/...` or `Owner/...`.

The rules, each with a test and a model behind it (`models/Credentials.tla`):

- **The list is closed.** A host that is not on it is refused, whoever asks, the admin too, and whatever asks for it
  (`GitHostClosed`). Host names are lower case and exact: no patterns, no addresses in place of a name.
- **The server names the host.** It is read from the remote the server holds for the repository (the AI's registry
  row, `startup.repository`), spelled `git@host:owner/name.git`, `ssh://git@host/owner/name.git` or, for github.com,
  `https://github.com/owner/name`, each with or without `.git`; a user or port in the remote must be the list's.
  Nothing the walled side says adds a host: what it names is only matched against the hosts the server chose.
- **The identity is the AI's own.** Toward a second host an AI's git runs on its own identity for that host and no
  other: never a default, never the person's login, never another AI's, never one two entries share (`GitOwnOnly`); an
  AI with none of its own is refused and told what to add. An identity for one host is never used toward another
  (`GitIdentForHost`). The AI's session never sees a key.
- **The same gate per repository.** `github_git` decides clone, fetch and push per repository on every host the same
  way (a push writes), and the credential's `repos` grant is the one a GitHub call needs.
- **An extra route reaches exactly its list.** An AI with an alias of its own and a `repos` list on a host gets one
  more route there, beside its home's, whatever host its home is on; each connection's repository is decided by the
  driver against the AI's routes before any ssh (`RouteListed` in `models/GitRoutes.tla`), on that AI's own alias
  (`RouteOwnAlias`). A list for an AI with no alias of its own gives nothing (never another AI's alias), and a `repos`
  that does not read refuses the whole list, the home's route with it (`RouteNeedsReadableList`). The home's route
  is what it was: its one repository (`HomeUnchanged`).

Two readers take the list, in the same form, and answer the same cases (`tests/policy/git_host_cases.json`):

- **The drivers' grant, which carries every AI's git today.** The launcher (`policy/nexus_policy.py` `git_route`)
  reads `git_hosts` from its profile's `config.json` (the directory the `drivers` file names after `ai-driver`, beside
  `identities.json`). For an AI whose home is on a listed host and who has an alias of its own there, it gives the
  driver one route (`--git-host`: the host's address, user, port and pinned key name, the alias, the repository);
  then, for each listed host where the AI has an alias of its own and a `repos` list, one more `--git-host` with
  `repositories` (the list) in place of `repository` (`git_host_flags`: the home's first, then the extra routes in
  the order of the hosts' names). The driver runs `ssh -oHostname=<host> -oHostKeyAlias=<host_key> -p <port>
  <user>@<alias>` outside the wall for Git's two services. An RPC driver's grant then takes over those hosts' ssh URLs
  beside GitHub's, and refuses by name any repository there that no route takes; the Claude driver's takes over the
  home's own URLs on its home socket and, for the extra routes, every ssh URL of their hosts on a third pair of
  sockets, where the helper names the host and repository first (`@<host>/<owner>/<name>`) and the driver decides it
  (`gitRouteRequest`). Either way a connection reaches the home or a listed repository and no other repository the
  alias's key could read; the line the AI's side sends is only matched against the routes, never trusted. A home's
  route on the same host keeps its own URLs, which are longer than the host's and so win git's longest match. Each
  driver takes the routes whole or refuses to start: at most one home route, and the routes to one host agree on its
  address, user, port, key name and alias. A refusal, or an ssh that ends before the host said
  anything, is answered with one Git error packet (`ERR nexus: <why>`), so the AI's git says "remote error" and ends
  rather than waiting. No alias, an unknown host or a list that does not read: no grant, one line in the server
  log saying why (`nexus_policy: no git grant for <ai>'s home: ...`, `nexus_policy: no extra git route for <ai>:
  ...`), and the AI's driver still starts. A home on github.com is granted as before (`github_ssh_alias`), flag for
  flag, with any extra routes after it.
- **The server rules, for git-connect inside nexus-server** (`src/server/ssh_call.h`; roadmap `t-fn-ssh-gh-mcp`). They
  read `git_hosts` from the server policy's `config.json` (`policy/rules/server/git_hosts.star`; `aliases` and `repos`
  are not theirs, and they read `repos` as strictly as the launcher, so one list is refused by both or by neither). `github_git` asked by `host` or by `remote` answers the target; `credentials` with op `git` resolves the
  identity from `nexus-config/credentials.json`: toward github.com the first of the AI's own that is for it, else the
  default's; toward any other host the AI's own alone, and one the default or another AI's entry also names is
  refused. An identity is for a git host when its `hosts` match and its `user` is the host's. The plan
  (`gitConnectPlan`) runs ssh with no ssh configuration, the one key loaded by name from nova-secrets into the call's
  own agent, and `HostKeyAlias` the pinned name.

The list is read strictly: an unknown field, a malformed name, port or `repos` entry, `github.com` named, or one alias
given to two AIs refuses every configured host, naming the place; github.com still answers.

## Deploy logins

`nexus_ssh` `action login` reaches a deploy login: an account whose `authorized_keys` forces a gate
(`command="<gate>",restrict`) that runs only its own verbs. The AI sends one command line, which reaches the gate
exactly as written, on the AI's own key, and the call waits for the gate's answer.

**Name only forced-command logins here.** That no AI gets a shell there is the far side's doing, not nexus's: the
login's every key line must force the gate (`command="...",restrict`). nexus narrows what it sends (below), but an
entry for a login whose `authorized_keys` runs what it is sent gives each AI listed a command on that machine. The logins are a closed list in the
server profile's `config.json`, beside `git_hosts`:

```json
"ssh_logins": {
  "web": {"host": "web.example.ts.net", "host_key": "web.example.ts.net", "user": "web-deploy", "port": 22,
          "enabled": true, "ais": ["stella"]}
}
```

| Field | Meaning |
|---|---|
| name (the key) | What the AI calls the login's `host`: lower case letters, digits and `-` |
| `host` | The machine's ssh name, connected to as it is (no ssh config is read) |
| `host_key` | The name its host key is pinned under in the server login's `~/.ssh/known_hosts` (`StrictHostKeyChecking=yes`) |
| `user` | The deploy login; never `root`, `nova` or the login nexus-server runs as |
| `port` | Its ssh port, 22 when not given |
| `enabled` | `true` to give the routes; off when not given |
| `ais` | The AIs that may use it, each once |

The key is never configuration's. An AI's key for its deploy logins is `~/.ssh/nexus-git-mas/<ai>` under the server
login's home (taken from its uid, never `HOME`), the per-AI key nexus already keeps; the far side's `authorized_keys`
holds its public half.

How a call is made, and what is refused:

- **The identity comes from the launcher.** `policy/nexus_policy.py` `ssh_login_flags` reads the list outside every
  wall and gives a walled AI's driver one `--ssh-login` per enabled entry that lists that AI, tagged with the AI's
  name as the server started it, with its key and known_hosts path derived from that name. The admin, unwalled, gets
  none. A `--ssh-login` on the drivers file's line is refused in every spelling the driver's parser would take
  (`--ssh-login=...`, `--ssh-log ...`).
- **A driver keeps only its own AI's routes** (`broker_tools.own_logins`; a route for another AI is dropped and
  logged), refuses a route whose key or known_hosts is not exactly the derivation for its AI (`parse_logins`), and
  answers each call only from the calling AI's routes (`login_route`): `host` is the login's name (or its `host`) and
  `login` its `user`. Anything else is refused, naming the AI's own logins.
- **No ssh configuration takes part.** ssh runs as `ssh -F /dev/null -i <key>` with no agent, PKCS#11 provider, proxy,
  shared connection, forwarding, sent environment, canonicalisation or local command, the known hosts the server
  login's alone (`LOGIN_SSH_OPTIONS`). Before it runs, the key and known_hosts must be regular files of the server
  login's own with no link anywhere in their paths, the key readable by it alone (`check_files`): ssh given a key
  that is not there would fall back to its default keys, the person's own. A host that is this machine is refused.
- **One line, as written.** `command` is at most 1024 characters of words one space apart. Each word is either a bare
  long flag, `--` then a lower case letter and lower case letters, digits and `-` (as `--staging`, in vg-deploy's
  grammar), or a letter or digit followed by letters, digits and `._:/@=+,-`; and no word has a `..` path segment
  (`LOGIN_WORD`, `login_command`). So no newline, control or non-ASCII character, quote, shell syntax, short
  option, flag with a value, or word starting with `/`, `@`, `+`, `=` or `.`. No job script wraps it.
- **Standard input from the file that was checked.** `path`, when given, is a file in the AI's work directory or tmp,
  opened by walking from the place's own descriptor with no link, `.` or `..` (`open_in_places`), and that open
  descriptor is the command's standard input, through a pipe the driver fills with at most the size the file had when
  it was checked, from its start (`feed_stdin`): the path is never opened again, and a file that grows sends no
  more. A file over 512 MiB is refused unread (`LOGIN_STDIN_MOST`). `timeoutSeconds` is the AI's own, of any length.
  With none given there is no deadline: a login runs until the gate answers (a deploy has no time limit). Every broker call's own folder (a
  copy scp sends or receives, a login's working directory) is under the server login's `~/.nexus/server/broker-tmp`
  (0700), and a call is refused if it would be in any place the AI writes.
- **The list is read strictly.** An unknown field (a `key` or `aliases` among them), a malformed value or a reserved
  user refuses every entry, and the server's log says why (`nexus_policy: no deploy login for <ai>: ...`); the AI's
  driver still starts.
- A deploy login is no fleet machine, so `nexus_ssh` `run` and the copies refuse it, and a `run` or copy that names
  `login` is refused.

The call is one `nexus broker:` line in the server log (`command=login`, the target `<user>@<name>`), never the
command's text. Example: `{"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}`.

## Events available in the native hosts

| Host and event | Context | Result |
|---|---|---|
| Client `text_zoom` | Integer `current` text scale step, signed key `delta`, inclusive `min` and `max` supported by the renderer | An integer in range. On an invalid answer the window keeps the current scale and reports the error. |
| Server `account_after_limit` | `current` account name, `linked` names in configuration order, and `eligible` names of other signed-in linked subscriptions that have not exhausted this request | An eligible name, or `None` to stay. An invalid answer keeps the session on its current account and adds a notice. |
| Server `credentials` | `op` (`github`, `ssh`, `git` or `show`), `file` (`credentials.json` parsed, or `None` when there is none); for a call `ai`, `admin`, `target` (owner/name, or a host) and `write`, and for `git` also `host` (the git host); for show `ais` (`{name: admin}`) | For a call `{outcome, line}` and, when it runs, `kind`, `name`, `account`, `secret` (a nova-secrets key's name), `from` (`ai` or `default`), else `why` starting `CREDENTIALS REFUSED`; for show `{text}`. A `git` call names an ssh identity (`kind` `ssh`), toward any host but github.com only `from` `ai`, and is `refused-host` toward a host that is not on the closed list (see "Git hosts" above). The server refuses any other answer (see "Credentials" above). |
| Server `long_turn_seconds` | none | A whole number of seconds from 0 to 86400: a turn that ran at least this long marks its session "needs you" when it ends (`src/sync/attention.h`); 0 turns it off. Stock policy reads `attention.long_turn_seconds`, 120 by default. Any other answer reads 120. |
| Server `credits_reuse_seconds` | none | A whole number of seconds from 0 to 86400: how long what the server knows of an account's credits is used again without asking, so that switching back to an account shows its state at once (`src/sync/credit_checks.h`, "Credits at a switch" below); 0 uses nothing again. It never makes a usage lookup more often than once per account per five minutes: that is the rule, not a setting. Stock policy reads `credits.reuse_seconds`, 300 by default. Any other answer reads 300. |
| Server `harness_updates` | none | `{every_seconds, pins}`: how often, in whole seconds from 0 to 31622400 (366 days), the server checks each harness an AI uses for a newer version and installs it at a moment no AI on that harness works (0: never on a timer; a start refused for a version too old still checks once a version), and `pins`, a dictionary of harness name to version: a harness named there is never updated (`docs/harness-updates.md`). Stock policy reads `harness_updates`, a day and no pins by default. A failing or invalid answer checks and installs nothing until the policy answers, and is logged once. |
| Server `app.notice` kind `driver_error` | `id` (a message id, `src/server/driver_messages.h`), `ai`, `harness` (its display name), `harness_id`, `cause` (the error's cause as a sentence) | The plain sentence the transcript shows for a driver's or the server's error, ahead of its technical text (shown one click away). Stock policy words each id in `driver_messages` (`{AI}` the AI's name capitalised, `{ai}` as it is, `{harness}`, `{cause}`) and maps a harness id to a name through `harness_names` when given. A sentence over the transcript's limit, or a failing policy, leaves the technical text alone. |
| Server `process_wall` | `home`, `ai_dirs` (each AI's directory on this machine), `temp` (TMPDIR as given and resolved, the login's temporary directory, `/tmp`, `/private/tmp`), `install` (this build's directory), `harness_state` (`~/.nexus/server/harness`) | `{read, write, harness}`, each a list of absolute directories: what every process the server starts may read and write (see "The process wall" below). The server drops what no policy may grant; a failing policy grants nothing. |
| Server `model_after_limit` | `ai`, concrete `account`, current `model` after a Claude Fable limit | The model to switch to, or offer, on the same account, or `None` to omit this choice. Stock policy reads `fable_fallback_model`, defaulting to the Claude `opus` alias. |
| Server `switch_model_after_limit` | the same | `True`: the server switches the session to `model_after_limit`'s model by itself, at the same effort, and the interrupted work goes on there, with a transcript notice and a notification (Glenn, 2026-12-02). `False`: the person is offered the choice, and the server resumes only when they select an available option or `/model` another model. Stock policy reads `fable_fallback_auto`, default `True`. Anything but a bool reads `False`. |
| Server `take_queue` | `turn_open` (a turn of the session is open) and `queued` (how many prompts its queue holds), as the server holds them when it applies an empty Enter | `{"join": text}` (at most 64 bytes) to give the AI every queued prompt, in order, joined by that text, as one message: into the open turn when its driver takes one there, else as the next turn's one prompt (the turn stopped first only when no child agent runs), or `None` to leave the AI as it is. Stock policy answers `None` unless a turn is open and something is queued, and joins with `take_queue.join`, a blank line by default. A failing or invalid answer takes nothing and is logged. |
| Server `server_limits` | none | An object of the keys of `config.json` `server_limits` (see "Server timers and limits" below), each a whole number in its range. A value outside its range, an unknown key or a value that is not a whole number refuses the whole answer: the limits in use stay, the refusal is logged once, and `nexus-server config reload` reports it as `refused:`. |
| Server `github_call` | `args` (an AI's nexus_github arguments, without `gh`), `home` (the conversation has a home) | `{"refused": why}`, or `{args, operation, access, files}`: gh's arguments, the log's name for the call, each repository it reaches with whether it writes (`""` for an account-wide call), and a release's files for the server to copy out of the home. See "GitHub for an AI" above. |
| Server `github_release` | `repository`, `version`, `commit` (its full hash), `files` (the release checkout's files) | `{"refused": why}`, or `{argv, operation, access}`: the repository's own release tool, run in that checkout; never a bare tag. |
| Server `github_git` | `operation` (`clone`, `fetch` or `push`), `repository`; or with `host` (a git host) beside them, or `remote` (the repository's configured remote) in place of both | `{"refused": why}`, or `{operation, access}`: what git-connect checks the credential's grant against; a push writes. Asked with neither `host` nor `remote` it is github.com's answer, as it always was. With one, the answer also names `host`, `repository` and `target` (`{host, address, user, port, host_key}`) from the closed list, and a host that is not on it is refused (see "Git hosts" above). |

The shipped client advances a tab by the key's delta. A server-side relative account command uses the linked accounts in order.
The server reads a bundle at the decision and reuses the compiled module while its contents are the same. The window reads and compiles updates off its frame thread. The
server still owns account eligibility and the durable session move. The client owns rendering and saving its scale.

## The window and conversation applications

The person’s messages align right and the AI’s replies align left, including while streaming. Set
`transcript_style` in the client’s `config.json`, or return it from the Starlark `window` event to vary the
appearance by tab. The shipped profile uses these defaults:

```json
{
  "transcript_style": {
    "fill": "#252525",
    "ink": "#f3f3f3",
    "notice_ink": "#ffb4b4",
    "status_ink": "#d8d8d8",
    "switch_email_ink": "#86c5ff",
    "radius": 25.2,
    "show_notices": true,
    "show_tools": true
  }
}
```

`fill` colors the sender’s bubble and `ink` colors the reply text. The conversation panel uses the tab strip fill and the prompt width. Set `reply_width` to a percentage from 1 to 100 (default two thirds). Set `reply_measure` to the line length of an AI reply in characters, from 1 to 400 (default 160 when unset, long enough that `reply_width` binds first on a desktop up to a 6K display's full screen). Paragraphs and bullets both wrap at that measure, never wider than `reply_width`. `reply_width` still sizes code blocks, tables, images, tool lines and notice bubbles. Set `conversation_panel` or `markdown` to false to disable the panel or Markdown rendering. Set `person_ink` to give sent and queued
messages their own text color. Omitting it uses `ink` for both speakers. `notice_ink` sets the notice color and
`status_ink` sets the status text color, including the words around the address in an account-switch notice.
`switch_email_ink` set the address color in that notice; the shipped window now draws an account switch as a light blue bubble in bold white (docs/accounts.md), so it no longer applies. Colors accept six hexadecimal digits after `#`. The corner radius
accepts 0–64 logical points before keyboard zoom. All fields are optional. Set `show_notices` or `show_tools`
to `false` to hide those transcript entries in the client. Their history stays available when you enable them
again. `hidden_notice_fragments` hides only notices containing one of its case-sensitive strings (at most 32
nonempty strings of at most 256 bytes). It never hides user messages, AI replies or tools. The shipped profile hides
routine authentication and account-switch history, including expired sign-in attempts, and the delivery notices
builds 1.0.54 and before wrote (docs/formats.md, "The removed delivery notice"). Visible app responses use
left-aligned dark bubbles with white text and the shared Markdown renderer, including `/info`; `/help` opens its
own full-window sheet.
Other failures and command responses remain visible; `/help` remains available. Setting the list to `[]` restores the
hidden history. In `transcript_style`, `"tool_prompts": {"Bash": "$ "}` displays Bash activity as a selectable monospace command. Each key matches the tool name exactly. With both `tool_previews` and `tool_prompts` empty, entries use their original tool labels. Apply the client policy to see the changes in a running window.

#### One left edge, one right edge

The transcript has two edges, and nothing in it is indented from its own edge (Glenn, 2026-11-29: "All stuff from AI
aligns left." and "All stuff from the human aligns right!").

- **Everything from the AI starts on the left edge:** the edge of the column, where a command block's box starts. Its
  reply paragraphs, headings, list bullets (the item text hangs after the bullet; a nested list steps in by one item
  indent from its parent's text), quotes, tables, code and command blocks, images, its notices, other AIs' bus messages
  and the working strip (the scanner) all start there. A box with a fill (a command block, a notice, a bus message, a
  quote) puts its box on the edge; text with no box puts its first glyph's box there. There is no margin, inset or
  offset setting that moves any of them off it. With the conversation panel on, the edge is where the prompt's text
  and its caret start: the prompt's border and `prompt_style.padding_x` in from the panel's left side (the panel and
  the prompt's box are the same width, centred), so the caret stands under the working strip's first cell (Glenn,
  2026-11-30).
- **A Markdown table is a native table** on that edge, its columns as wide as their content needs: a short table stays
  short, a long one fills the reply's width and wraps its cells. Each column's cells line up as its marker says
  (`:---` start, `:---:` middle, `---:` end). The header row stands on the code fill in a heavier face, each cell keeping
  its own look (an italic name stays italic, a code span is set in strong mono); body cells keep their bold, italic,
  code and links, and a link opens as anywhere else. No word breaks inside itself while every column's longest word fits
  the reply; in a window too narrow for that, the columns with the longest words break words where they must, so the
  table never runs past the reply's edge. Command-C over a table copies it as Markdown, its formatting, links, escaped
  `|` and alignment markers written back (`chatTableMarkdown`; `window_input` `markdownTablesSizeColumnsToContent`,
  `markdownTablesKeepFormattingAndCopy`, `markdownTablesFitANarrowWindow`).
- **Everything from the person ends on the right edge:** their sent, queued, sending and held messages and the
  pictures and attachments in them end on one shared right edge, the column's, less the panel's bottom inset when the
  conversation panel is on, so a bubble sits the same distance from the panel's right side as from its bottom.

The window tests check both edges for every entry kind, at two zooms, and that the edges do not move from one frame to
the next (`transcriptEdgesAreShared`, tests/window/test_input.cpp).

#### Hide mode

Command-H toggles hide mode (Glenn, 2026-11-30: "Can you please implement a mode where I can toggle hide for all
non-AI responses", "if I go cmd-h", "Hide all the AI notes from other AIs", "Make hide the default."). Hide mode hides
AI-to-AI talk, chatter and the AI's command-line activity, and nothing aimed at the person (Glenn, 2026-11-30: "OK so
hide mode does not apply to informational responses", "It's meant to hide AI to AI talk and chatter" and "and AI
command line stuffs"):

- hidden, AI-to-AI talk: bus messages (cards, notes and replies relayed into the conversation, shown as "message from
  <sender>"), whoever sent them, and sub-agent traffic (the `Agent:` and `SendMessage:` tool calls);
- hidden, the AI's command-line activity: command blocks (`$ ssh ...`), their output, and every other tool call and
  what it shows;
- hidden, chatter: a notice the profile names as chatter (below; the stock profile names none);
- shown, everything aimed at the person: the AI's prose, the person's messages, and every other notice: answers to the
  person's commands, refusals, errors, sign-in, account switches, model fallbacks, compactions; the out of credits
  bubble and the "Compacting…" bubble are the server's state and show in either mode.

The classification is policy, `transcript_style.hide_mode` in the window profile (`policy/rules/config.json`):
`kinds`, the entry kinds hide mode hides, any of `"tool"`, `"bus"` and `"notice"` (stock `["tool", "bus"]`; the AI's
prose and the person's messages are never hidden, so `"ai"` and `"person"` are refused), and `notice_fragments`, at most
32 case-sensitive strings naming the notices that are chatter (stock none). A malformed `hide_mode` is refused with the
reason. An answer to the person's own command shows whatever the profile says, as the person's own messages do (Glenn,
2026-11-30: "while i was stuck in out of credits, /info didn't work"). The server marks it
(`answer`, "The command table" below): `/info`, `/usage`, `/model` and `/effort` alone (their lists) and their refusals, `/goal`'s status,
"Context compacted", and why a command or prompt of the person's was not taken.

Peer talk shows the AI's prose in stock hide mode while hiding bus and tool entries (docs/peer-talk.md; the owner,
2026-12-06; Glenn, 2026-12-01: "i'm totally OK with this."; 2026-12-02: "i don't need or want to see 3 messages with
stella"): a turn another AI's bus message opened is peer talk, the message, the AI's text and its tool lines.
`transcript_style.hide_mode.peer_talk` is `"show"` (stock: drawn as any entry of its kind — the AI's text shown, its
bus messages and tool lines hidden by `kinds`) or `"fold"`, where in hide mode peer talk is no item at all (no count
line, no Show control, no placeholder, no gap) except the AI's text that ends a peer turn with a question once the turn
is over. A turn the person started is never peer talk, nor anything after the person writes into a peer turn, nor a
notice; hide mode off shows every entry.

The working strip and the prompt stay. With it off, every entry shows as it always has, under `show_tools`,
`show_notices` and `hidden_notice_fragments` above.

- **One setting for every AI's tab,** on by default: a window with nothing saved starts with it on. Each change is
  saved at once to `hide-mode.txt` in the window's home, `~/.nexus/client` ("nexus hide mode 1", then `hide` or
  `show`), and a launch starts in the mode last chosen. A file that cannot be read is named in a warning and leaves the
  mode on. `nexus --screenshot --state` draws every entry; with `--hide-mode` it draws hide mode on.
- **One reply reads as one.** Where nothing shown stands between two of the AI's texts (whether directly adjacent,
  separated only by tools hidden in both modes by `hidden_tool_prefixes` or `show_tools`, or separated by entries hide
  mode leaves out), the second stands a paragraph's gap under the first (the gap between paragraphs of one message,
  `ui_style.line_pitch`), not an entry's, so the two read as one reply, with no empty box between them, and toggling
  Command-H never shuffles the transcript when nothing hidden by hide mode stands between them; the AI's text still
  growing follows on the same way.
  Where the second goes on the first's text block (the server cut the block where a message was taken into the turn,
  and marked the rest, `continues` in `docs/formats.md`), the two are one text, drawn as the AI wrote it: a link, a
  code span, bold or a code block the cut fell inside draws whole, in its paragraph. With hide mode off the message
  stands between them, where it was taken in.
- **The view stays put.** A transcript scrolled up keeps the entry at the top of its view where it was, as far into
  it as it was; where that entry is hidden in the new mode, the first entry after it that shows takes its place at the
  top. A transcript at its end stays at its end. Every AI's tab changes at once, each keeping its own place. The first
  frame after the key is already the settled frame: nothing flickers or settles in the frames after it.
- **The edges, quoting and selection hold in both modes.** The AI's text keeps the one left edge and the person's
  messages the right edge (above); a double-click quotes, and the find bar finds only what shows.
- **The key.** `hide_mode_keys` in the client's config lists its chords (default `["Command+H"]`; `[]` unbinds it),
  on every tab. On macOS the application menu's Hide loses its Command-H, so the key toggles the mode and never hides
  nexus; Hide stays in the menu with no key, and Hide Others keeps Command-Option-H (`releaseHideKey`,
  src/key_forward.h). `/help` lists the key.

The window tests check the kinds kept (`hideModeKeepsOnlyProseKinds`), the key, both modes' edges, quoting and the
one-reply gap (`commandHTogglesHideMode`, `hideModeDoesNotShuffleWhenNothingVisibleChanges`), the place kept
(`hideModeKeepsTheTopEntryInPlace`), still frames drawn offscreen at the end and scrolled up (`hideModeChangesWithoutFlicker`),
the saved file (`hideModeIsKeptAndDefaultsOn`)
and the key through AppKit (`window_functional_key_forward`). `nexus_input_tests --hide-shot DIR` draws one transcript
in both modes to DIR/hide-off.png and DIR/hide-on.png.

`tool_inks` maps exact tool names to `#RRGGBB` colors, overriding `command_ink` for those tools. The shipped profile
uses dark purple (`#aa79dd`) for Edit, MultiEdit, Write, apply_patch and ApplyPatch; shell commands remain orange.

The Starlark `window` result accepts these color settings, also available in the client JSON profile:

| Setting | Surface |
| --- | --- |
| `transcript_style.ink` | AI reply text |
| `transcript_style.person_ink` | Sent and queued message text |
| `transcript_style.bus_ink` | The label and text of a message bus bubble (default `#86c5ff`) |
| `transcript_style.fill` | Sent message bubbles and tool blocks |
| `transcript_style.panel_fill` | Output panel (defaults to the tab strip fill) |
| `transcript_style.command_ink` | AI tool activity, including shell commands |
| `transcript_style.link_ink` | HTTP and HTTPS links in the bubbles, the tool lines and the prompt as it is typed (defaults to the selected tab fill) |
| `transcript_style.code_fill` | Rounded background behind inline code |
| `transcript_style.code_ink` | Inline code text (defaults to the speaker’s color) |
| `transcript_style.compaction.fill` | The compaction bubble's fill: `"oklch(L C H)"` or `"#rrggbb"` (default `#1479b0`, the switch bubble's fill; docs/compaction.md) |
| `transcript_style.compaction.outline` | Its thin outline, the same forms (default `#5cb4ef`, the switch bubble's outline) |
| `transcript_style.compaction.ink` | The ink of its one bold line, the same forms (default `oklch(1 0 0)`, `#ffffff`) |
| `transcript_style.compaction.running` | Its words while the harness compacts, 1 to 64 bytes, one line (default `Compacting…`) |
| `transcript_style.compaction.done` | Its words once the compaction ended (default `Compacted`). A field left out keeps its default; any other field, or a malformed one, is refused with the reason |
| `prompt_style.fill` | Prompt input background |
| `prompt_style.ink` | Typed draft text |

Inline code uses the monospace font. `code_size_offset` adjusts its size in logical points relative to the monospace base size (−8 to 32, default +2). `code_padding` sets horizontal padding in logical points (default 6), `code_radius` sets the corner radius (default 7), and `code_background` toggles the fill. These fields belong to `transcript_style` and scale with keyboard zoom.

Set `transcript_style.list_item_gap_lines` to adjust vertical space between consecutive list entries in line heights (0–4, default 0.25).
A heading stands a paragraph's blank line below what is above it and `transcript_style.heading_gap_lines` above what follows it (0–4, default 0.3), so it reads as the heading of what is under it; a heading is a `#` line or a paragraph that is bold throughout. A paragraph followed at once by a list leads into it at `transcript_style.lead_gap_lines` (0–4, default 0.5). Every other block keeps the blank line.

A person's message draws as the prompt showed it: with `transcript_style.person_headings` `"as_prompt"` (the default), a heading in it (a `#` line, or a line over a line of `=` or `-`) draws its text at the body's size and weight, its markers out of sight, so a stray `=` typed under a line never turns the message into a title. `"headings"` draws a person's headings as an AI's reply draws them. An AI's replies, notices and bus messages are unchanged.
Markdown list items share a marker column. Set `transcript_style.list_gap_em` to change the space between the marker and the text at every zoom level (0–4, default 0.4).

When the selected account needs sign-in, the shipped client policy shows a centered sign-in card and the composer.
The card is the `/account` picker itself: its title is `ui_text.account_title` ("Account") and its rows are the AI's
accounts, each by its email, the current one selected; there is no separate "Please sign in to ..." card.
A client profile can customize this card by setting `message_card` in
`config.json` or returning it from `app.window`. Its defaults are
`{"fill":"#ffffff","ink":"#000000","email_ink":"#477fba","text_size":34,"radius":20}`. Colors are opaque `#RRGGBB`.
The text size (12–72 points) and corner radius (0–64 points) scale with keyboard zoom.
The centered card shows the selected account’s label (or account name), its email in `email_ink` on the next
line when the server supplies one, and the keyboard instruction below. Clicking the card or pressing Enter in
the prompt opens that account’s login. The client `window` event receives `sign_in_account` as an object with
string fields `name`, `label`, and `email` while sign-in is available, and `null` otherwise. Unspecified
labels and emails are empty strings.

Preview application events with an `app.` prefix. The Starlark `handle` function receives the event name without
the prefix. For example:

```sh
echo '{"tab":"ai","type":"","prompt_open":true,"has_status":false}' |
  build/nexus-policy preview client policy/rules app.window
echo '{"ai":"reviewer","intent":"send","text":"hello","model":"","queued":0,"busy":false}' |
  build/nexus-policy preview server policy/rules app.message
```

| Event | State and return value |
|---|---|
| Client `window` | Receives the active tab kind, registered type ID, prompt availability and presence of link status. Returns the ordered panel list, keyboard shortcuts, and optional tab registrations and label. The window caches this description until its state changes or it observes an applied revision during a frame. |
| Client `prompt_key` | Receives `key` (`Enter`, `Command+Enter` or `Command+Shift+Enter`; on a slash command the stock rules treat all three as `Enter`), `text`, `ai`, `model`, queue length `queued`, and displayed `busy` state. Returns a command list. |
| Server `message` | Receives the same text and session fields with `intent` (`send` or `queue`) and server-side `busy` (an open turn). Returns a command list. |
| Server `new_session` | Receives `ai`, driver `defaults`, an optional `source` session, and an optional `roster` with `linked`, `preferred`, `instances` and `can_auto_account`. Returns optional boolean `auto_account` (default false) and string fields `account`, `instance`, `model` and `effort`. The host validates these before creating the session. |

Server message command lists accept up to 16 operations; client lists accept up to 128. Each operation is a dictionary with an `op` field. A `notice`
carries `text`. A client `draft` replaces the current draft. A final `send` or `queue` can supply replacement
`text` or use the input. A final server `goal` with text sets or replaces the session goal. Claude, Codex and Grok use their native goal commands. The text fallback repeats the objective every five minutes. Empty text clears the goal and omitted text reports its status. [Goals by harness](goals.md#per-harness) A final server `native` names a registered service in `name` and can supply input
`text`. An empty list consumes the input. The server validates the entire plan before acting and commits its
changes together with the request acknowledgement. The client accepts a single `sign_out` operation for Enter on
the exact draft `/logout`. It targets the account the server confirmed for this conversation. The command stays in the
window when queued or unsupported. Sign-out removes the selected nexus login and returns the AI tab to its sign-in card. An active turn or browser sign-in must finish first. Stop, credential input and sign-in take dedicated engine paths.

The shipped modules are `client/window.star`, `server/conversation.star` and `server/sessions.star`. Add modules in
your fork, import them from an entry point, and check the imports in with the config. For a complete registration
and both native and script handlers, see [tab and service plugins](plugins.md).

## Claude driver startup

The server's Claude driver launcher asks `driver_start(context, config)` at each driver start, including a resume.
The policy and data live together in a directory chosen by the person. The launcher only reads that directory.
A minimal profile is in [policy/example](../policy/example).

| Input | Meaning |
|---|---|
| `context["ai"]` | The profile name assigned to this driver binding |
| `context["provider"]` | `claude` for this hook |
| `context["account"]` | The account name selected by the server |
| `context["resuming"]` | Whether the server is passing a prior harness session to the driver |
| `config` | The JSON object from the profile's `config.json` |

Return a dictionary. An empty dictionary uses the driver's defaults. The optional `model` is a model identifier
of up to 64 characters. `effort` is one of `low`, `medium`, `high`, `xhigh` or `max`. An explicit driver flag
wins over a profile default. The server continues to send explicit session settings over the driver protocol.

For example, this policy uses less effort for a fresh conversation with a designated AI. The person supplies
`quick_ai` in their own JSON.

```python
def driver_start(context, config):
    if context["ai"] == config.get("quick_ai") and not context["resuming"]:
        return {"effort": "low"}
    return {}
```

The interpreter receives frozen data, with a step and allocation budget, in a separate process with a three-second
deadline. The hook has no host I/O functions or module loader. A policy error produces a driver error with a reason
and leaves the prompt unsent to the provider. Correct the profile, preview it, and retry. A change takes effect on
the next start. A driver already answering a turn continues with its current settings.

<a id="ai-identity-at-startup"></a>

## AI identity at startup

A server profile can keep `identities.json` next to `policy.star`. The launcher queries
`nova-config friend show NAME --json` at each driver start. The registry supplies the AI's name,
harness, model, pronouns, note, enabled state and `startup` object. Its `home` is the absolute checkout
of the named `repository`, its `prefix` holds the opening instructions, and `files` lists home documents
in reading order. Set them together with `nova-config friend set NAME --startup '<json>' --actor NAME`.
Its optional `git_name` and `git_email` are the AI's own git identity, given to its driver as `GIT_AUTHOR_*` and
`GIT_COMMITTER_*` (`docs/accounts.md`, "An AI's git identity").
The profile only selects the registry command, for example:

```json
{"nova_config": ["/usr/local/bin/nova-config"]}
```

The home documents must be regular files tracked at HEAD. The launcher reads their working-copy text,
including local edits. It records the base commit and a digest of the exact startup context. Use a
read-only registry connection. The optional arguments following the `nova_config` program can select
its store. Keep credentials out of the profile.

A start the registry refuses says why, in the server log and to the health check: `the nova-config registry at
127.0.0.1:5432 refused the connection: start PostgreSQL` when nothing listens there, the same with the reason when its
machine cannot be reached, and the role when the login is refused. Any other failure of `nova-config` or `git` ends
with the first line it printed, at most 200 characters, with every password, URL login, address and token-like run
redacted (`registry_refusal`, `redacted` in `policy/ai_identity.py`; `policy/test_ai_registry_refusal.py`).

The server substitutes `{ai}` and `{harness}` when either occupies an entire driver argument.
For example, one command can serve all AIs using an installed Claude adapter:

```text
driver claude /opt/nexus/venv/bin/python -I -m nexus_policy ai-driver /srv/nexus/profile {ai} {harness} /usr/bin/node /opt/nexus/drivers/claude/dist/src/main.js --account work
```

The launcher verifies the selected harness against the registry before running the driver. The configured
model is a default. A registry model equal to the harness name uses the harness default.
An explicit session setting takes precedence. The `driver_start` hook also receives `context["identity"]`
with the AI, harness, registry model, home path, files, revision and digest.
The CLI can verify a definition and report this metadata without starting a model:

```sh
/opt/nexus/venv/bin/python -I -m nexus_policy identity /srv/nexus/profile reviewer --harness claude
```

The adapter receives the startup context in an inherited temporary file descriptor
named by `--startup-context-fd`. It consumes and closes the descriptor before launching the model.
The shipped Claude adapter appends the text to the Claude Code system prompt on new and resumed queries.
Codex, Antigravity, Grok and Muse consume the same descriptor through the [RPC adapters](../drivers/rpc/README.md).
An identity profile alone does not install a driver or add an AI to the roster.

<a id="the-projects-agents-md"></a>

### The project's AGENTS.md

Every AI is given its project's rules by construction, whatever its harness. The launcher (`nexus_policy ai-driver`)
reads `AGENTS.md` in the AI's project directory (`--project-root` when the driver line gives one, else `--cwd`) and
appends it to the startup context, between the lines `<<< nexus: the project's AGENTS.md >>>` and
`<<< nexus: end of the project's AGENTS.md >>>`. The directory is the AI's own, so the file is opened where it is and
never through a link: a link, a file with a second hard link or anything but a regular UTF-8 file is not read, and
the block says so and why. A file over 128 KiB, or one that would take the startup context past its 256 KiB, is not
cut: the block names it and asks the AI to read it there. With no `AGENTS.md` nothing is added.

The AI is given the block once per conversation, never with every prompt. Claude (whose `settingSources` is empty, so
it reads no project file itself), Codex (its developer instructions) and Antigravity (its system prompt) take the
startup context once per session, and Grok and Muse take it with the first prompt of a conversation the driver began
only, so the block rides along once. Codex is told to read no `AGENTS.md` itself (`project_doc_max_bytes=0`), which it
would cut at 32 KiB, so it has the one whole copy the launcher gives. The primary conversation has no project and gets
no block.

`tests/driver/agents_md_cases.json` names every harness and how it takes the block (new and resumed conversation).
The launcher's test launches each one, admin or not; the rpc driver's test gives the block to each fake harness the way
that harness takes instructions, and the Claude driver's test does the same for Claude. A harness added without a case
fails all three, and a case whose harness lacks the block fails its driver's test.

<a id="nothing-depends-on-remembering"></a>

## Nothing depends on remembering

Nothing depends on an AI or a person remembering to wait or check back: the system wakes them (Glenn, 2026-11-29:
"yes this is very good because nobody has to remember", "Everybody should have this."). Work an AI starts that
outlives its turn (a sub-agent, a background program) keeps running after the turn ends, the AI shows working while
it runs, and when it finishes its results open a turn of their own (docs/driver-protocol.md, "Waking the AI"). A
driver, a tool or a policy that would leave a result for someone to come back for is a defect: it holds the result and
wakes them instead.

What the wake keeps, and its TLA+ model checks (models/RpcWake.tla, bound to the rpc driver by its trace check): never
two turns open, so a wake that crosses a person's prompt is dropped and that prompt's turn carries the results; every
finished result reaches the AI in exactly one turn, unless a stop, the harness failing or a crash ended it; the count
of child agents is above zero exactly while one runs; and finished results always open a turn. A host that runs
nothing and holds nothing is ended after its grace period; a stop with no turn open ends the sub-agents still running.

<a id="names-before-ai"></a>

## Names before AI

Before nexus called its AIs "AI" (2026-11-25), a policy saw them as `"friend"`: the tab kind (`state["tab"]`,
`t["kind"]`, a group's `"types"`), the key of the AI's name (`state["friend"]`, `context["friend"]`, a session's
`source["friend"]`, the sign-in account's `"friend"`), and the directory `config["nova_friends"]`. They are `"ai"` and
`config["nova_ais"]` now, with the stock group `"ais"`. Applying or loading a policy whose sources or `config.json` still
say `"friend"` or `"nova_friends"` is refused, naming the file, the line and the new name, rather than loaded to match
nothing. Rename them in your fork and apply it again. The server's launcher command `nexus_policy friend-driver` and a
drivers file's `friend <name> <harness>` lines and `{friend}` argument still read as `ai-driver`, `ai` and `{ai}`.

A [driver startup](#claude-driver-startup) profile is read the old way too, for one release: its `policy.star`
gets the AI's name as `context["friend"]` beside `context["ai"]`, and a `config.json` that keeps the AIs' settings
under `"friends"` reads them as `"ais"` as well (`"ais"` wins when both are there). nexus writes only the new names;
rename them in the profile before the release after.

## Install and use

On the server, install the policy host once with Python 3.11 or newer. From the nexus checkout:

```sh
runtime="$HOME/.nexus/server/policy-runtime"
python3 -m venv "$runtime"
"$runtime/bin/python" -I -m pip install ./policy
profile="$PWD/policy/example"
"$runtime/bin/python" -I -m nexus_policy check "$profile" reviewer --account work
"$runtime/bin/python" -I -m nexus_policy check "$profile" reviewer --account work --resuming
```

In the existing [drivers file](../drivers/claude/drivers.example), place the policy host before the Claude driver
command. Use absolute paths without spaces in this file. For example:

```text
driver claude /home/me/.nexus/server/policy-runtime/bin/python -I -m nexus_policy driver /home/me/nexus/policy/example reviewer /usr/bin/node /home/me/.nexus/server/current/drivers/claude/dist/src/main.js --account work
ai reviewer claude ~/work
```

The label after the profile path selects the AI's policy. Give AIs with different labels separate driver
lines. Keep the account links, billing and instances in [the server's configuration](accounts.md).

Keep the driver’s `policy.star` and `config.json` together in your fork. Choose a working directory your configuring AI
already has permission to edit. Preview changes with `check` and replace files atomically when updating a live
profile. To move to another server, copy those two files, point its driver binding at the profile and connect its
own account. The policy host needs installing only once per server.

To carry the AI roster too, copy the applied `accounts.json` and `ais.json` from the directory reported by
`nexus-server config path` into your profile. These files contain the account names and links. On a new machine,
adapt the instance machine and directory, install the driver binding, then use the normal `config check` and
`config reload` workflow for the two files. An exported roster is a snapshot. Changes to those two copies take
effect when applied to the server configuration. Each machine signs in through nexus.


### The command table

Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work" and "you should think about all the slash
commands and which ones MUST wowrk even when out of credits."; of the ones that need the model, "I'd prefer if you
just queue these up or discard them. I don't need chatty responses."

A command nexus itself answers, or one that changes the conversation's own settings, runs in every state: out of
credits, signed out (with the sign-in card put aside, as it is for typing anything), and while the AI works. It is never
sent to the AI as a prompt. Only a command that needs the model to do work may wait, with no notice: it goes as any
prompt does. None of nexus's own needs the model. A line starting with `/` that is not in the table goes to the AI as
any prompt does, with no notice. The table is `_COMMANDS` in `policy/rules/client/window.star`: the
window's `prompt_command` (which keeps the account reminder's Enter and the window's sign-in off a command) is its
names, and the server's `server/conversation.star` `_command` answers its server rows, changed together. `/help` stays the reference for what each command does.

nexus uses the paid extra usage or credits an account already has, and never buys them (Glenn, 2026-12-03: "Just don't
allow *buying it* from inside nexus OK"). A turn that draws on them goes on silently: no notice, no bubble, nothing in
the transcript (Glenn, 2026-12-12: "I don't even want to see this in nexus OK?"); `driver_messages` words no
`extra_usage`, which the server keeps Quiet for a driver from before that still says it. A harness's own command that would buy usage, change a plan or turn extra
usage on (`/upgrade`, `/extra-usage`, `/buy`, `/billing`, `/subscribe`, `/purchase`, `/top-up`, `/topup`; any case,
any words after; `_PURCHASE_COMMANDS` in `server/conversation.star`) is answered by the server in every state with one
notice, "nexus never buys usage, changes a plan or turns extra usage on. Do that in the provider's own settings,
outside nexus.", and is never sent to the AI or its harness (`sync_unit`).

A window row is never sent, in any state (Glenn, 2026-12-01: a typed account switch with an email went to the AI). The
account command (`/account`) binds Enter, Command-Enter and Command-Shift-Enter whenever the prompt is open
and no picker is (the sign-in reminder's card up too). Words after a window command do the obvious thing where there
is one, and otherwise get one short line saying what is wrong with them, the draft kept; no line ever says that the
command was a command or was not sent (Glenn, 2026-12-01: "Please do not show me noise like this"). The line goes on
the person's next key, as every line under the transcript does. `/usage` and `/info` answer with words after them
(`policy_unit_window_commands`, `account_menu_unit`):

| Typed | Does |
|:--|:--|
| `/help <anything>` | opens help |
| `/account <email>` | switches to that account (its email or name), signing in to it first when it is signed out, as choosing it on the card does; none of this AI's: "No account x here. Accounts: a, b" |
| `/logout <anything>` | one line: it takes nothing after it |
| `/quiet on`, `/quiet off` | mutes, unmutes; any other word: one line |
| `/loud <anything>` | one line: it takes nothing after it |
| `/secrets <name>`, `/secrets set <name>` | the vault; anything else: one line with the forms |
| `/stop all` | the blank slate: every turn of the AI ends, its queued prompts, self-wakes and declarations are dropped, its sub-agents and background programs stop, the pip goes grey (below) |
| `/stop <anything else>` | stops |
| `/load <anything>` | one line: it takes nothing after it |
| `/new <name>` | makes a new session, as Command-N does, and names it `<name>`, as `/name <name>` does |
| `/terminal <anything>` | one line: it takes nothing after it |
| `/close <anything>` | one line: it takes nothing after it |
| `/restart <anything>`, `/quit <anything>` | one line: it takes nothing after it |
| `/select`, `/select <email>` | Retired. Shows "Use /account <email>." in the window. |
| `/switch <anything>` | removed (Glenn, 2026-12-02: "Standardize on /select <account>", "remove switch"): one line, "Use /account <email>.", never sent |
| `/login <anything>` | removed (Glenn, 2026-12-02: "Maybe there is no need to have two separate commands. They both need to the same thing exactly"): one line, "Use /account <email>.", never sent |

| Command | Answered by | Needs the model | Out of credits | Signed out |
|:--|:--|:--|:--|:--|
| `/help` | window | no | runs | runs |
| `/info` | server | no | answers | answers |
| `/update` | server | no | marks all harness binaries and model lists due | answers in the current conversation |
| `/usage` | server | no | answers what is known | answers what is known |
| `/agents` | server | no | answers | answers |
| `/account`, `/account <email>` | window | no | its card, or switches to the email given (signing in first) | its card, or switches |
| `/logout` | window | no | asks, naming the email | asks, naming the email |
| `/model`, `/effort` | server (the picker: window) | no | lists, sets for the next turn | lists, sets |
| `/goal`, `/goal clear` | server | no | answers, stops | answers, stops |
| `/goal <text>` | server | no (its text is a prompt) | requests the goal through the session’s harness | refused with the reason: sign in first |
| `/name <words>`, `/name clear`, `/name` | server | no | names the session, clears its name, or answers with its name | names the session, clears its name, or answers with its name |
| `/compact` | server | no | marks the next turn | marks the next turn |
| `/clear` | server | no | clears | clears the window's own copy |
| `/merge` | window, then server | no | merges every session of the AI into one (docs/merge.md) | merges (docs/merge.md) |
| `/quiet`, `/quiet off`, `/loud` | window | no | sets | sets |
| `/secrets` | window | no | opens the vault | opens the vault |
| `/stop` | window | no | stops | stops |
| `/load` | window | no | opens the Load modal, as Command-L does | opens the Load modal, as Command-L does |
| `/new`, `/new <name>` | window | no | a new session, as Command-N | a new session, as Command-N |
| `/terminal` | window | no | opens a terminal tab, as Command-T | opens a terminal tab, as Command-T |
| `/close` | window | no | closes the session, or on the last clears it | closes the session, or on the last clears the window's own copy |
| `/close all` | window, then server | no | archives every session of the AI, one fresh one left (docs/merge.md) | the same (docs/merge.md) |
| `/restart` | window | no | restarts the window | restarts the window |
| `/quit` | window | no | quits the window | quits the window |

While a prompt uploads, bare queries (`/info`, `/usage`, `/name`, `/model`, `/effort`, `/agents`) can pass it.
Changes such as `/clear`, `/compact` and `/model opus medium` wait in submission order for the upload to finish.
Commands leave ready files for the next prompt. `/goal <text>` is itself a prompt and takes the ready files
with it, after the verb. A slash line Nexus does not recognize also travels as a prompt with its attachments.

A typed `/model` or `/effort` takes an alias (`opus`, `sonnet`, `haiku`, `fable`: the newest model of that family in
the harness's list), a full id, and an optional effort as a second word. One that takes, a change or a no-op, prints
nothing in the transcript (Glenn, 2026-11-30: "I don't want the model change stuff printing"); the server logs it
("model: claude-opus-5-5, effort medium"), and mid-turn it applies from the next turn. The session selectors
and `/info` confirm the resolved choice immediately after the server applies it. Input it does not know is refused
in one line that lists the choices, and nothing changes.

`/compact` asks the model for nothing: it releases the provider session and starts the next turn from nexus's own
bounded transcript handoff. A person's `/goal <text>` reaches the harness through the [goal path for that harness](goals.md#per-harness). While out of credits, an explicit goal request counts as a person's prompt. `/usage` while out of credits shows
what the server already knows of the account; nexus sends no usage request of its own to the provider for it (AGENTS.md,
"nexus puts no load on a provider's paid account that no person asked for": a lookup only when the person asks, with
`/usage` or by switching a session to the account, at most once per five minutes per account, and once more after the
account's reset time arrived). There is no `/status`: that is a harness's command, and passes to the AI.

`/agents` answers how many agents work in the session now, the count the knight rider bar draws, the AI's own turn
among them (Glenn, 2026-12-05: "Just let me go /agents and you print out how may you have"), as one table in its bubble:
a row per model (its short name, "Opus 5.5"), most agents first and then by name; the count centred; a column per effort
level some agent runs at, low to high, each cell that model's agents at that level and blank for none; and a Total row,
bold, its count highlighted (a table cell written `==...==` is drawn as a chip in the working blue,
`ui_style.cursor_busy_bright_*`, its ink `ui_colors.table_highlight_ink`). What a harness does not report shows `—`: the
AI's own turn is the session's effective model and effort; each sub-agent is as its driver reported it at its start (the
`child-agents` line's `models` and `efforts`, docs/driver-protocol.md), which per harness is: Claude, the model its Agent
call named (then its own first message's; none named: `—`), and the effort the Agent call named; Codex, model and effort (`subAgentActivity`'s `model` and `reasoningEffort`);
Grok, the model (`subagent_spawned`) and its worker type's effort (`nexus-worker`: medium), or a batch task's; Muse, model and effort from the item, its role definition (`general-purpose`/`spark`/`wonder`, or a type per model and effort), or the parent session; Antigravity, model and effort resolved from `invoke_subagent` (`Model`/`TypeName`) and confirmed from the child's `transcript.jsonl`; a background program, neither. Nothing
is looked up over the network for it: only what the drivers and local catalogs already see (`server/conversation.star` `_agents_table`).

Every server answer is a notice marked `answer` (`Hub::applyMessage`, `Hub::set`: `/info`, `/usage`, the `/model` and
`/effort` lists, a setting changed, `/goal`'s status, "Context compacted", a native service's reply, and the reason a
command or prompt of the person's was refused), and hide mode shows it ("Hide mode" above). Tests: every row in both
states through the window (`account_menu_unit` `everyCommandRunsOutOfCreditsAndSignedOut`), the server's rows out of
credits, signed out and mid-turn (`sync_unit` `every_command_answered_out_of_credits_and_signed_out`), hide mode
(`window_input` `commandAnswersShowInHideMode`) and the mark kept by the store (`durable_unit_answer_reconnect`).

### Conversation commands

The stock server message handler implements `/model`, `/effort`, `/compact` and `/clear`.
The first two list choices or accept a value from the session's harness catalog. Switching
models resets the effort to the new model's default. Clearing retains the AI, account
and model settings. Compaction releases the provider session and starts the next turn with
nexus's bounded transcript handoff. Compaction requires an idle conversation. Clearing stops the current turn, retires its driver, and discards prompts already waiting in that conversation.
Close, clear and stop run even while signed out or out of credits. The server clears the conversation across windows.
Held messages stay with an archive until it is loaded. A permanent close moves them to the next session of the same AI.

`/stop` in an AI prompt sends the same session stop action as Command–Escape. Enter and Command–Enter both execute it
immediately. Plain `/stop` and Command–Escape are the blank slate (below), the same as `/stop all`: Glenn, 2026-12-10,
live, ~05:05 ET: "stop clears queued prompts"; then "its a blank slate. tabula rasa." and "It means stop everything. The
only thing not done is clearing the context." This supersedes "stop the session on screen only and keep its queue: the
prompts queued go once the stopped turn is done" (models/TurnStop.tla `StopKeepsQueue`, now `StopClearsQueue`). Every
stop also stops the AI until the person prompts it (stay stopped, below). In the window that issued the stop,
a prompt still uploading and commands waiting behind it for that AI are cancelled. A late upload result can
neither send a prompt nor restore a held bubble. An upload for a different AI continues.

The blank slate (Glenn, 2026-12-09, 15:15 ET, "Yes fine" to the proposal; his words: "I want to get it back to a blank
slate when I go /stop, when I go and close all sessions, or I go /stop all, I expect the same blank slate after all tabs
are closed."). `/stop all`, and closing every session tab of an AI (Command-W or a confirmed `/close` on its last open
session), run one server action, `Hub::blankSlate`: every turn of that AI ends at the harness; its queued prompts are
dropped; its pending self-wakes, one-shot and repeating timers it set for itself, are cancelled (another AI's wake for
it is kept); its ledger declarations are dropped; its sub-agents and background programs are stopped; the pip goes grey,
and nothing re-arms a turn by itself. A message another AI already sent it is never lost: with `/stop all` it stays in
its session, and when the last tab is closed it is carried to the fresh session that remains (models/StopGrey.tla
`MailKept`); it is held there until the person prompts the AI, which supersedes #1223's "it goes as any new message
would" (stay stopped, below). A remote `nexus_ssh` job's declaration is dropped, but nexus_ssh has no verb that stops a
remote job, so the process keeps running on its machine. The window sends `/stop all` as one stop that says `all` to a
server whose Hello names `blank-slate`, and as a plain stop of every session to one that does not. `/close all` stops
each busy session with the blank slate's per-session stop (`Hub::blankSession`), its queue dropped (this supersedes
#1293's "a plain stop, its queue kept"), and archives it at once (Glenn, 2026-12-10: "Make /close all do the same thing
as /close. Close is a disruptive option."), but does not stop the AI (docs/merge.md). Tabula rasa (Glenn, 2026-12-10,
live, ~05:05 ET: "stop clears queued prompts"; then "its a blank slate. tabula rasa." and "It means stop everything. The
only thing not done is clearing the context."): plain `/stop`, Command-Escape and `nexus-server stop-turn` are the same
blank slate, through the same `Hub::blankSlate`, which supersedes "Plain `/stop` and Command-Escape are unchanged: they
stop only the session on screen and keep its queue (`StopKeepsQueue`)". The person's words written into the stopped turn
that the harness never took in are dropped with the queue at its done (`Supervisor::giveBack`), so nothing of the
person's runs after a stop until the person types again; the window's held (unsent) bubbles and drafts are untouched. A
stop never clears, compacts or resets the conversation's context. Another AI's messages and wakes stay held, not dropped
(`sync::keptByStop` and `kStopHoldsPeerMail` in `src/sync/stop_rule.h`, the one place that decides it). An archive's own
stop (Command-W) says `archive` to a server whose Hello names `stop-blank` and stops that session's turn alone, so
closing one tab of several still stops no AI. The harness's own tasks and timers go too (Glenn, 2026-12-10: "If the AI
has any tasks or timers set in their own harness for the session being stopped, they are cleared on /stop"): what a
harness keeps in its own process (Claude Code's session crons, `/loop` wakeups, background Bash and Monitor tasks and
sub-agents; Codex's, Grok's, Muse's and Antigravity's own) ends with that process, so the stop ends the session's driver
at its first idle point (`Supervisor::retire`, `endAfterStop_`: at once when idle, else at the stopped turn's done), its
leftover process groups with it, and the next prompt starts a fresh one with `--resume` of the same harness session, so
the context survives (`supervisor_unit_blank_slate_ends_the_harness`, `ais_functional_stop`; models/StopGrey.tla
`htimer`, witness `WStopGreyHarnessTimerFires`). The restart keeps nexus's transcript and the harness's session id
(`--resume`); whether each harness reloads its full history or a compacted one, and what happens when the id is lost (a
new session, which the driver reports), is per harness and is checked only through fakes (Johnny's review of #1301).
What would outlive the process is refused before it is made: Claude Code's durable crons (`CronCreate` with `durable:
true`, kept in the project's `.claude/scheduled_tasks.json`) and `RemoteTrigger` (run on Anthropic's side), by the
Claude driver's hook (`drivers/claude/src/later-work.ts`); a session cron or nexus's own timers do the same work and the
stop clears them. A goal is stopped too (Glenn, 2026-12-10: "It means stop everything. The only thing not done is
clearing the context."): it is standing work that keeps the AI going. Nexus shows no goal and sends no reminder, and a
native one is cleared in the harness by its own `/goal clear` (Codex's marked as a goal command, Claude's and Grok's as
the typed prompt), recorded by the stop and sent right before the person's next prompt, as its own command, once the AI
is no longer stopped: never while it is stopped (no turn opens for it, and the pip goes grey), never ahead of another
AI's message or a wake; what the harness says of it is no reply, and a restart keeps it pending (`kPendingGoalClear`;
the coordinator, 2026-12-10). The transcript keeps the record that a goal was set; the person can set it again
(`Hub::blankSlate`, `Supervisor::blankSlate`; `supervisor_unit_blank_slate_clears_the_goal`, `server_unit_notes`
`stopClearsTheGoal`). Models: `BlankSlateEmpty` and `BlankSlateGoesGrey` in models/StopGrey.tla and `StopClearsQueue` in
models/TurnStop.tla, with a reversed witness for each thing the blank slate clears and for the plain stop as it was.

Stay stopped. Glenn, 2026-12-09 evening ET: "When I go /stop I want everything to end. No timers. Don't wake up unless I talk to
you. Also, I don't want other AIs to wake up that AI on messaging. I want to be able to say -- stop this AI now." /
"stay stopped." / "this way AIs aren't wasting tokens and time when there is nothing to do."

An AI is *stopped* from the person's stop (Command-Escape, `/stop`, `/stop all`, its last session tab closed) until the
person's own prompt to it (a prompt typed in its tab, a queued one, an empty Enter, a limit's choice, a new session's
opening): nothing else ends it, not another AI, not a wake, not a restart (the server keeps it in its store,
`nexus:stopped:<ai>`). Closing one session tab of several stops no AI. While an AI is stopped no turn of it opens but by
the person: its own wakes and timers are cancelled by the stop (they were held, not fired, until tabula rasa superseded
it, 2026-12-10); other AIs' messages and their wakes for it are held, never lost, and given in the turn the person's
prompt opens or the ones after it, the person's words first; no goal reminder, recovery, limit's wake or harness's own
wake opens a turn. Every stop cancels a wake kept through a credits hold and a limit's wake, and the person's next
prompt opens the turn with their words alone (`Supervisor::blankSlate`; `supervisor_unit_stop_drops_wakes`): tabula rasa
(Glenn, 2026-12-10) supersedes #1272's "A plain stop drops no wake". A "go on" the server owes for work a restart or
failure cut while the AI was stopped is held too, and the person's prompt takes its place: the AI is never told to go on
with work the person stopped (models/ResumeInterrupted.tla `PersonStopNotResumed`; before this, a restart after a
person's stop told it to go on). The person's prompt supersedes them only once the stop has really ended; one that finds
the AI still stopped still opens its turn, ahead of what is held, and drops nothing
(`supervisor_unit_person_prompt_while_stopped`). The hub holds a stop, and its end, from the moment it is made, whether
or not the store takes the record: a failed write is logged as an ERROR and written again on each pass (`sync_unit`
`stop_holds_when_its_record_fails`). A sender is told: its send receipt and `nexus_bus_status delivery` say `QUEUED ...
nexus holds it. STOPPED: the person stopped <ai>, ... once the person prompts <ai>. There is no need to send it again.`
A message on the message bus stays in its inbox as for an AI off duty. The pip is grey unless something actually runs: a
turn (the stopped one until its done), a sub-agent or background program its harness still reports, a file job (Glenn,
2026-12-10, re-d52e8105: "if an AI is waiting on a process or some job actively, they should stay blue for the duration
of that wait."); a held wake, message or ledger declaration does not keep it blue. The pip and the waking read one rule,
in one place (`src/sync/stop_rule.h`: `opensByItself`, `pendingShowsWork`; `Hub::stopped`, `Hub::holdReason`,
`Supervisor::Config::stopped`, `Supervisor::activity`, `Hub::refresh`; re-d8dd5c9e), which also keeps an AI out of
credits from showing what is only pending as work: grey under the out-of-credits card (Glenn, 2026-12-10, re-5627d95c:
"I always want to see the grey pip, even if out of credits."). The person's own queue, typed before the stop, and their
words written into the stopped turn that the harness never took in are dropped by the stop (Glenn, 2026-12-10: "stop
clears queued prompts"; models/TurnStop.tla `StopClearsQueue`, which supersedes the locked `StopKeepsQueue`, "still goes
once the stopped turn is done"; `ais_functional_steer_into_turn`, `supervisor_unit_blank_slate_drops_given_back_steers`,
`server_unit_notes` `stopDropsGivenBackSteers`). The empty Enter after a stop finds nothing to take: it ends the stop,
opens no turn and sends nothing (`nudgeAfterStopTakesNothing`). Only what is positively the person's (typed or queued in
their tab) counts: given back while stopped, it goes first, in its own order, and opens the next turn; another AI's
message, a goal's command and anything else given back stays held behind it
(`supervisor_unit_stop_gives_back_the_persons_only`; models/StopGrey.tla witness `WStopGreyPeerGivenBack`). Models:
models/StopGrey.tla `NoTurnWhileStopped`, `StoppedGreyIffNotLive`, `BlankIsStopped`, `MailKept`, `HeldMailGiven`, with
reversed witnesses for a self-wake firing, a peer's message opening a turn, a held declaration keeping the pip blue and
an AI out of credits shown working; tests `server_unit_notes` `stopStaysStopped`, `stopKeepsLiveWorkBlue`,
`closingOneTabOfSeveralStopsNoAI`, `closingEveryTabCarriesFriendsMail`.

Any number of prompts may be queued for an AI, or wait for it while it works, of any total size: none is refused for
how many there are or how large they are together, only a single prompt past the 32 KiB text limit. They go to the AI
in the order they were written.

An empty Enter (the prompt empty or whitespace, nothing held to release) while the AI works with prompts queued wakes
the AI's primary session with the queue, and never ends its sub-agents or background work. The stock prompt handler
returns the client-only operation `take_queue` when its `prompt_key` state has `busy`, `queued` above zero and `held`
false; the window sends the server a `TakeQueue` action naming the session. The server asks its own policy
(`take_queue`, in the events table above), and gives the AI every queued prompt, in order, joined by a blank line, as one
message:

- into the running turn, when the AI's driver takes a message there (its hello names `steer`: Claude, Codex, Muse, Grok, Antigravity)
  and no prompt waits ahead of the queue. The AI reads it at its next tool boundary, or right after its current model
  call; nothing is stopped.
- otherwise, as the next turn's one prompt when the turn ends. The turn is stopped first, as Command-Escape stops it,
  only when no child agent runs; with child agents running it runs on to its own end, since a stop ends them (Claude
  Code stops its background agents on an interrupt, and the rpc driver ends its harness with every tool it ran).

The empty Enter while the AI works goes in steps (Glenn, 2026-12-02: "When I press enter, and messages are queued up
in the bubble with the orange dashed outline. send them." ... "if the ai is busy, and hasn't read the stuff i have
sent to it." ... "enter again, NUDGES IT"). With something held (the orange dashed bubble) it releases it: a queue
action, the prompts wait on the server sent but unread, shown with the queued outline, and nothing is interrupted.
With prompts sent and unread and nothing held, the handler returns `nudge` then `take_queue`: the take above, with
`sounds.nudge` and the scanner's flash, one sound (the merged prompt makes no send blip). With nothing unread it
returns `nudge` alone: the sound and flash, cosmetic, nothing sent, nothing stopped ("If there is NOTHING to
interrupt the AI for. play the fucking sound and thing and make it cosmetic. but doen't interrupt the AI"). `nudge`
is a client-only operation that may come before a delivery. Each is one press of Enter, every press again: a held
key's repeats are dropped ("it should correspond to a press, not a hold of enter"). Command-Escape stays a full stop.
Idle, the empty Enter releases held messages as before, and otherwise does nothing.

`/close` closes the session an AI tab shows at once, with no confirm (Glenn, 2026-12-08: "When done this way there is
no confirm dialog. When you are on the last session for that AI tab, /close becomes /clear OK?"). The stock prompt
handler answers `/close` with the client-only operation `close`. With two live sessions of the AI or more, the window
plays the close cue and sends the server a `Close` action naming the session, then an ensure for the tab's AI; on the
AI's last live session it does what `/clear` typed does instead. The server decides: it closes an idle session (none
while the AI works in it or prompts wait in it, nor the primary conversation), keeps its transcript, never reuses its
id, and frees its place under the limit on sessions. Enter on `/close confirm` (client `config.json`'s
`close_session` `confirm` rewords it) returns the client-only operation `close_session`, the same close with no
last-session rule.

`/new` and `/terminal` are Command-N and Command-T typed (Glenn, 2026-12-08). The stock prompt handler answers
`/new` with the client-only operation `new_session`, its `text` the words after it when there are any (at most 1024
bytes), and `/terminal` with `open_terminal`; each must be the only operation. The window makes the session through
Command-N's own code and, given a name, enters `/name <name>` on the new session's page, which goes once the server
makes it; it opens the terminal through Command-T's.

`/quit` is a client command, listed by `/help` beside the others. The stock prompt handler returns
the client-only operation `quit` for it on Enter, Command+Enter or Command+Shift+Enter. The window clears the draft and
stops its own loop, as Command-Q does: no message goes to the server or any AI, and the server, its
drivers, sessions and services keep running. It works while signed out.

### Conversation commands and the activity indicator

The server handles `/info` and `/model [model [effort]]` in the conversation Starlark module.
A full model ID selects that exact model, and so does the full ID a catalog entry resolves to (`claude-fable-5-2` selects the entry `fable` when no entry is named `claude-fable-5-2` itself). A family name such as `astra` selects the highest numbered version in the active harness catalog. For example, `/model astra high` applies high effort to the latest available Astra. Catalog order breaks version ties.
A combined selection returns one `set_model` operation with `text` and an optional `effort`.
Both settings share a durable commit. Submitting bare `/model` or `/effort` in the window
opens the centered selector, as do Command-M and Command-E on an AI's open prompt (client `config.json`'s
`model_effort_keys` maps each chord to `model` or `effort`; an empty map binds none). The keys keep a draft already
typed: it stays in the prompt, and comes back after a choice is applied. With a selector open, its own key steps to the
next choice, wrapping, and the other key changes to the other selector. Arrow keys move the highlight, Enter applies
it and Escape restores the prompt. The catalog's `order` array preserves harness discovery order across JSON and Starlark.
The first listed model is the startup choice when the session has no explicit model. Model identifiers remain the harness's own identifiers.
A model identifier is letters, digits and `._:/-`, starting with a letter or digit, at most 128 characters; the
window refuses any other. A harness value that is no such name never reaches a person: Claude Code lists Fable as
`claude-fable-5-2[1m]`, its 1M-context variant, and the Claude driver names that row `fable`, the family of the id it
resolves to (else its display name in lower case, else the family and context, `fable-1m`, whichever is free), keeps the
value in the catalog's `values` map, and gives Claude that value for `--model` and on a switch
(`drivers/claude/src/catalog.ts` `catalogKey`, `sdkModel`). A family's plain key is its largest context's, so `/model
fable` runs Fable with 1M context. Only where two rows or more resolve to the same id and differ by context alone does
the catalog's `labels` map name each with its context, `fable (1M)` and `fable (standard)`; the picker, `/model` and
`/info` show a label in place of its name, and the name is still what `/model` takes.
When the harness supplies a concrete target for a rolling alias, the model list and session info show it.
The prompt's Tab binding completes effort against the model typed in the draft.
The `/info` notice includes the selected AI, optional configured pronouns, account email and sign-in state, model,
effort, home repository and working directories. The AI-driver wrapper publishes public launch
metadata from nova-config and its launch arguments. An unavailable field is identified in the notice.

The prompt insertion point is a rounded orange segment drawn as a one-pip scanner lamp: the scanner's lamp, glow and
rim in `prompt_style.caret_ink` (the active goal's outline is drawn in the same lamp, its glow and its pulse), its brightness the one-pip scanner's pulse (`transcript_style.scanner_curve`,
`scanner_seconds`, `scanner_pulse_floor`, `scanner_peak`; `ui_style` `scanner_glow_*` and `scanner_core`) half a cycle
out of phase with the scanner's, on the scanner's clock, so when the blue pip is bright the orange is dim (Glenn,
2026-11-30; `PipPulse` in `src/scanner_glow.h`). Its width is `prompt_style.caret_aspect` times its height (default 0.618034). Positive `caret_offset_y` lowers the cursor in points before zoom. Set `caret_height` (1–28 points before zoom) and `caret_radius` (0–32 points) in the same object.
`caret_peak`, `caret_seconds` (0.4–10 seconds per pulse), `caret_curve`, `caret_hold` and `caret_fall_ratio` set the orange pulse of the selection and the connecting label: it rises for two thirds of the moving part of each cycle, holds at both maximum and minimum brightness for `caret_hold` seconds each (default 0.1, capped at 45% of the cycle per hold), and fades over `caret_fall_ratio` times the rise duration (default 0.5).
The scanner reads the same height, aspect and corner radius. The prompt cursor starts at the prompt’s typing inset.
Return these settings in `prompt_style` from the Starlark `window` event, or set them in the client profile and apply it. Reduced motion keeps the cursor steady.

The activity strip uses the tab selection color unless `transcript_style.scanner_ink` supplies another.
Each segment uses the same dimensions as the prompt cursor. Each active agent gets one cell, including the AI during its own turn; a change of the count shows only once it has held for `scanner_count_hold` seconds (0–3, default 0.25), so a count that comes and goes inside it adds or removes no cell, and starting to work shows the count at once (Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar for a few frames"). A single cell pulses. Across multiple cells a narrow peak of light sweeps back and forth over a dim strip of the same color, holding briefly at each end. The strip grows up to `ui_style.scanner_share_percent` (default `66.666667`, two thirds matching `transcript_style.reply_width`), clipping longer strips to show the remaining `+N` count in a grey pill inside that same two-thirds width, and placing right-aligned person bubbles on the lines above whenever the strip passes the space beside `ui_style.person_bubble_max_percent`. `scanner_gap` sets the space between cells in points before zoom. The strip starts on the AI’s left edge (“One left edge, one right edge”, below); it has no offset of its own.
`highlight_seconds` sets the duration of a complete selection pulse (default 4 seconds). `flash_seconds` sets the selection flash’s exponential decay time (default 0.22 seconds). Idle settles to one cell in the prompt fill. Set `scanner_seconds`
(0.4–10, default 1.5) for a full sweep, `scanner_peak` (1–8, default 3) for peak linear light,
and `highlight_energy` (0–4, shipped setting 2.5) for the selection flash and pulse on tabs and in selectors. The empty Enter that
nudges a working AI (`sounds.nudge`, with or without a take) flashes the whole strip: every cell lights to `scanner_nudge_peak` (0–1,
default 1, the head's full light) at once and fades to dark over `scanner_nudge_seconds` (0.05–2, default 0.3; Glenn, 2026-12-01: "make the flash longer for the interrupt prompt. Make it 4X longer.", then 2026-12-02: "reduce the delay after nudge before it goes to scanning again on knight rider to 25% of current time"), easing out; the strip
stays dark for `scanner_nudge_dark_seconds` (0–2, default 0.055; the fade and the dark together, 0.355 s, still outlast `sounds.nudge`), and then the sweep restarts
from the left edge, moving right (Glenn, 2026-12-02: "extend the nudge so it flashes, then goes dark, before restarting
the knight rider sweep left to right"). No sweep lamp is lit from the nudge to the restart; a second nudge during the
sequence starts it afresh. A take-queue (an empty Enter with prompts queued) is a send and does not flash. Reduced
motion disables the sweep, the collapse, the flash and the dark. Both the overlay and opaque windows request HDR. Prax preserves transparency and falls back to SDR on displays without HDR.

#### The four states of the activity cursor

Glenn, 2026-11-30: "It's vitally important that I can trust the grey prompt literally means 'This AI is stopped and
waiting for input'". The cursor under an AI's last text has these looks (`src/cursor.h` `cursorLook`), and each means
one thing:

| Look | State | Means |
|---|---|---|
| Solid grey cell, in the prompt fill, steady | Idle | The AI is stopped and waiting for input: no turn open or starting, no prompt waiting, no sub-agent or harness work, no interrupted work held. Nothing else is ever drawn this way. |
| Blue, pulsing (one cell per active agent) | Busy, Working | The AI is at work: a turn open or about to open, prompts waiting for it, sub-agents running, or its harness's own work. |
| Solid red cell, steady | Down | Broken, or held for you: the driver crashed, will not start or has no login, the last turn ended in an error or a limit, or work is held behind a model limit for your choice (`modelLimitPending`, also after a server restart). |
| Hollow outline, the idle cell's size and place, a 1.5 pt stroke in the prompt fill, steady | Lost | nexus does not know right now: the server has not been heard for 6 s (`kQuietMs`), the link is down, or no state holds the session yet. What the window holds is stale, so it is drawn as neither grey nor blue. |

A link quiet for less than 6 s (mosh's heartbeat is every 3 s) keeps the state last heard, so a working AI stays blue
through a short gap and turns to the outline only once the link is lost. A change of state never flickers: the new look
shows whole on the next frame, and Idle and Lost stand in the same place. `models/GreyCursor.tla` states it
(`IdleMeansStopped`, `GreyMeansStopped`, `LostIsOutline`, `QuietKeepsBlue`), with reversed witnesses for the two ways
it was broken (`WGreyLimitIdle`, `WGreyLostSolid`), and is bound to the code by `GreyCursorTrace.tla`
(`grey_cursor_walk` drives the real supervisor, `cursorFrom` and `cursorLook`); `window_functional_cursor_states`, `model_unit` `cursor_looks`,
`sync_unit` `cursor_from_the_servers_state` and `supervisor_unit_continuation` test it, and
`nexus_input_tests --cursor-states-shot DIR` draws the four side by side.

#### Out of credits

Glenn, 2026-11-30: "It is important to show a dark red bubble "Out of credits" with bold white text when an AI is out
of credits." When a harness reports its account's usage limit (driver protocol code `usage-limit`) and no account can
take the work (the session is pinned, or Auto finds no other signed-in subscription), the AI is out of credits
(`src/server/credits.h`):

- **One bubble, a status display.** Glenn, 2026-11-30: "that's not output, it's a status display." The AI's tab shows
  one bubble under its transcript, drawn from the session's state: "Out of credits" in bold white on dark red, then,
  regular white, the account that ran out by its configured email, else its label, else its name (Glenn, 2026-11-30:
  "Please make the email address the second line in the middle, not bold."; no such line from a server before the
  account was named),
  `oklch(0.40 0.14 27)` (sRGB `#831a18`, white on it 9.9:1), outlined 1 pt inside its rounded edge in a brighter red,
  `oklch(0.62 0.21 27)` (the down cursor's red). It has a notice bubble's shape and place, its text on the AI's left
  edge, and shows whatever hide mode hides. When the harness said when the credits come back, a last line in
  regular white says "Resets at Tue 1 Dec, 4:05 AM", in this machine's time zone; with no reset time there is no
  such line. `/clear` clears the conversation and the bubble stays, since the state holds. Once given, the reset time stays until the credits are back or the account changes: a later limit
  that gives none (the check reaching the limit again) keeps it, and a newer one replaces it (Glenn, 2026-11-30: it
  "initially had the resets at, but then it went away"). Claude gives one (the rejected rate limit window's `resetsAt`), and Codex (its used-up rate limit
  window's `resetsAt`); Grok, Antigravity and Muse give none.
- **Nothing more.** The bubble is the server's state, sent with the session, never a transcript entry, so it cannot
  stack. Nothing else about credits goes in the transcript: the limit's error is a failure the cursor tells, and the
  rotation's "no other signed-in account" goes to the server log.
- **Grey at rest; blue while trying.** Glenn, 2026-12-10 (re-5627d95c): "I always want to see the grey pip, even if out
  of credits.", which supersedes 2026-11-30's "No cursor is fine." (its "I don't need to see a red cursor when out of
  credits." and "red prompt is just a convenient way to signal ai is broken somehow" stand); the owner, 2026-12-06: as
  soon as a prompt is sent to try again, the "Out of credits" bubble hides and the blue working strip pulses from the
  press while the turn runs. At rest while out, the grey pip shows under the bubble, never the working strip for what
  is only pending (stay stopped's one rule, `sync::pendingShowsWork`); while a prompt or a wake runs a turn, the bubble hides and the blue working cursor pulses, returning to
  the bubble if the turn reaches the limit again. The server shows a session out of credits as idle or busy, never down for the
  credits; it is down, and red, only for a break besides them: no driver, the AI's place gone, a crash, starts that
  keep failing, no login, a model limit waiting on a choice (`Supervisor::shownActivity`, `sync::withCredits`, `sync::showsOutOfCredits`).
- **Held until the reset time.** The owner, 2026-11-30: "I'd like to use use the account ethically, without attempting
  to circumvent any limits or try to put any additional load onto anthropic's services." While out with a reset time
  the harness gave that has not come, only the person's own prompt runs a turn on the account (it is the check). A
  wake is dropped (the driver gives its next turn what it held), a bus message is refused and stays in its inbox to
  be delivered again, a goal reminder is skipped, and a recovery waits; at the reset time
  they go on. A prompt the person queued is theirs and goes as before. With no reset time, a prompt or a wake is
  the check, as above (`Supervisor::creditsHeld`).
- **Progress is the answer.** A turn that makes progress while out brings the credits back at once, mid-turn: text,
  a tool line, a child agent, or a nexus tool it calls from the turn (a bus send or query, `nexus_own`, the house),
  which a harness that writes no tool lines (Antigravity) makes too, so `who` never says "out of credits" of an AI at
  work (`Supervisor::progressed`; OutOfCredits.tla `ProgressWith`).
- **Back across every session on the account.** A turn answered with no error, or a usage lookup reading Available,
  brings the credits back across every session currently using that account: their bubbles and credit holds clear at
  once, the credits book drops the account, and the cursor is as ever (`Supervisor::creditsAvailable`,
  `Drivers::accountCreditsAvailable`, `Hub::clearAccountCredits`).
- **Another account.** The credits that ran out were the account's. When the session's account changes (`/account
  <email>`, the account picker, or the rotation), the bubble, its reset time and its hold go, the limit's red goes,
  and a hold the limit put on starting lifts, so the prompts the person queued go on the new account. The person's
  switch also tells the AI to go on, once, with "Switched to another account. Please continue" as a system prompt, when
  no turn runs and nothing waits (Glenn, 2026-12-04; docs/accounts.md "Switching accounts"). Nothing else is sent, and
  the server's rotation sends nothing of its own: the work it hands on goes as its continuation
  (`Supervisor::setAccount`, `Supervisor::accountSwitched`, `Credits::accountChanged`).

Out with a reset time still ahead is kept across a start: the server writes each such account and its reset time to
`<dir>/credits` (`src/server/credits_book.h`), and the next server's supervisor for a session on that account starts
out, with its bubble and its reset time, and holds what the person did not ask for until then
(`Config::outAtStart`). `nexus-server check-ais` and the window's readiness say "out of credits until <time>", not
signed out (Studio, 2026-12-03: an Antigravity account out for days read as signed out after a restart whose first
start found no network). Out with no reset time is held in memory, like the activity. `models/OutOfCredits.tla` states it (`OneBubble`, `NothingSaidWhileOut`, `BubbleOnlyWhileOut`,
`GreyWhileOut`, `HeldOnlyWhileOut`, `NothingSentWhileHeld`, `ResetKept`, `HeldWhileAhead`,
`AccountNamed`, `BlockedOnlyByItsAccount`), with a reversed witness for each of `OneBubble`, `NothingSaidWhileOut`,
`BubbleOnlyWhileOut`, `NothingSentWhileHeld`, `ResetKept`, `HeldWhileAhead`, `AccountNamed` and
`BlockedOnlyByItsAccount` (`WCreditsStack`, `WCreditsSaid`, `WCreditsStays`, `WCreditsSent`, `WCreditsResetLost`,
`WCreditsResetUnheld`, `WCreditsSwitch`, `WCreditsBlocked`), bound to the code by `OutOfCreditsTrace.tla`
(`credits_walk`, whose `--faulty-red` walk, the window drawing the old red, TLC rejects); `supervisor_unit_out_of_credits`, `supervisor_unit_credits_held`, `supervisor_unit_credits_kept`,
`supervisor_unit_credits_switch`, `supervisor_unit_credits_cursor`, `sync_unit` `out_of_credits_reaches_the_window` and
`window_functional_out_of_credits` test it. A swap keeps the hold (the reset time travels with the credits; the
account is the session's), and so does a restart, by the credits book (`HoldOutlivesRestart`, witness
`WCreditsForget`, the `--faulty-forget` walk; `supervisor_unit_credits_at_start`, `credits_book_unit`,
`ais_unit_health`).

#### Credits at a switch

Glenn, 2026-12-01: "when you switch, could you please check to see if the account has credits -- and if it does, go to
a blue prompt (knight rider), otherwise, update the 'Out of credits' red dialog for the latest selected account." and
"This will fix the common case where one sub runs out, and then i want to quickly scrub my other accounts to switch to
one that has credits available, see". A person's switch of a session's account (`/account <email>`, the picker, or keys
the person bound) is an ask for the new account's credits ("My own switch is an ask for the credits on teh
account. yes. correct."). The server answers it from what it knows, or looks the account's usage up
(`src/sync/credit_checks.h`, `Hub::set`, `Hub::usageLooked`):

- **Ready, or out, at once.** The account has credits, or nothing is known of it: the session is ready, the blue cursor
  and no bubble. The account is out: the "Out of credits" bubble above shows for the newly selected account, with its
  email and its own "Resets at" line when a reset time was given, without a prompt sent to reach the limit first.
  While a lookup runs nothing is drawn of it: the tab is ready until the answer says otherwise.
- **Never another account's bubble.** The bubble is the session's current account's, always. The bubble of the account
  just left goes in the same step as the switch, and an answer for an account the session has left never draws
  anything, however late it arrives. So scrubbing through accounts never flickers: no bubble appears for a few frames
  and goes.
- **What is known.** A lookup's answer, or a turn's own evidence: a harness reported the account's usage limit (out,
  with its reset time when it gave one), or a turn on it was answered with no error (it has credits). An answer is
  used again for `credits.reuse_seconds` (300 by default), so switching back within that time shows the state with no
  new lookup. A bubble already shown stays until a newer answer, a switch, or its reset time.
- **The reset time.** Glenn, 2026-12-01: "the exception being I think if the account reset time has arrived! edge-y but
  yes :)". An "out" answer stands only until the reset time it came with: at that time the bubble goes, the account is
  unknown again, and the next lookup a person asks for runs even within the five minutes, once per reset. "Out" with
  no reset time keeps the plain reuse time.
- **Which accounts are looked up.** A verified Claude subscription (the helper's `usage`, which never renews the login)
  and a Codex subscription on the standard RPC driver (`nexus_rpc.usage`): one lookup in flight per account, off the
  server's loop, at most once per account per five minutes. Claude is out when its five-hour or its weekly window is
  used up; a Fable-only limit is a model limit, never out of credits; with extra usage on nothing is claimed. Codex is
  out when a window is used up and the account has no credits. The reset time is the latest reset of the used-up
  windows, and "Resets at" is not drawn when the answer gives none. Every other account is never looked up, and shows
  only what its own turns said: a legacy Claude slot with no email, Grok, Muse, Antigravity (an API-billed account has
  no included usage and never shows the bubble from here). Nothing newer can be had of those without a turn, so a
  turn's "out" with a reset time is used until that time, and one with none for the reuse time. A lookup that fails
  claims nothing: the tab stays ready, never a false "Out of credits".
- **It holds nothing.** A bubble shown from an answer puts no hold on the account: the person's prompt goes and is the
  check, a turn answered with no error removes the bubble, and a wake or a bus message that reaches the limit takes
  the rules above ("Out of credits").
- **The server's own switch.** The rotation at a limit asks nothing of the account it moves to, and never moves a
  session to an account known to be out (until its reset time, or for the reuse time when none was given). With
  every other account known out, the session stays, out of credits, and the server log says so once, with the
  soonest reset known; the transcript says nothing more, as above.

`models/OutOfCredits.tla` holds the rules (`BubbleOnItsAccount`, `ShownIsKnownOut`, `NeverOutWithCredits`,
`NoBubblePastReset`, `FreshOutIsShown`, `CheckEnds`, with reversed witnesses for a stale result painting the bubble,
no bubble until a prompt reaches the limit, a failed lookup painting it, and an "out" shown past its reset time);
`credits_walk` binds them to the hub and the supervisor together. What the server knows of an account's credits is
held in memory only: a server that starts again, or is swapped, knows nothing of it, so the tab is ready until the
next switch or the next turn says otherwise.

### Editing motion in the client profile

Sent bubbles have no outline by default. To add one, set `transcript_style.sent_outline_width` and `transcript_style.sent_outline_ink`. Pending bubbles use a dashed selection-color outline. Set `transcript_style.pending_dash_seconds` to the time for one dash and gap to travel (default 2 seconds, 0 for stationary). Reduced Motion holds the dashes and text still. The unsent text gently dims and brightens over `pending_text_seconds` (2.8 by default). Set `pending_text_pulse` to zero to disable it. The default is 0.10. Set `sounds.discard` to tune the click when Command-Delete clears the composer. Set `transcript_style.pending_outline_width` from 0 to 8 points before text scaling (default 3). Every card that takes all input draws a solid, thick outline in the prompt caret's colour and pulse, inside its edge so its size does not change: the help sheet, the account, sign-in, sign-out and server dialogs, the secret dialog and the lock screen (the whole window's), and the account selector and the Disconnected card (their tab's). Set `transcript_style.modal_outline_width` from 0 to 8 points before text scaling (default 3; 0 draws none). It breathes `transcript_style.modal_pulse_slowdown` times slower than the caret (1 to 20, default 5). Reduced Motion holds it lit. The Disconnected card's outline (and a refusal's in its place) is held lit and never breathes, since that card never blinks while the loss lasts (AGENTS.md): `transcript_style.disconnected_outline_still`, default true. A prompt the server holds in its queue (sent while the AI works, not yet read by it; the next empty Enter interrupts for it) is drawn as a sent bubble: a bubble has two looks, held and sent, and no third (Glenn, 2026-12-02: "an extra state was invented for the bubble"; AGENTS.md "Prompts and sending"). `sounds.startup` plays once the overlay hotkey registers. Set `synth` to true for a layered tone that swells and fades. `sounds.step` is the quiet tick when the selected menu row changes. `sounds.hold` plays on staging (silent by default), and `sounds.send` plays when a new outgoing message appears in the live server transcript. `sounds.nudge` plays on every empty Enter while the AI works with nothing held: with prompts queued it is the take's one sound (its merged prompt makes no send blip), and with none it is feedback only: a two-note rising sine chime by default (660 then 990 Hz), a little louder than the blip. Set `notes` (1 to 4, a whole number, default 1) on any cue to play that many equal notes, struck one after another, stepping evenly from `from_hz` to `to_hz` instead of one glide (equal pitches make a double tap).

The shipped `transcript_style.tool_previews` displays file operations with an action and filename, tool lookups with the selected name, and task controls with a short label. A tail monitor shows the filename it watches. The stored tool summary keeps the original details.

For a single active cell, `transcript_style.scanner_pulse_floor` sets the dimmest part of the pulse (0–1, default 0.12).

The Starlark window policy builds the cursor and scanner curves. Set `prompt_style.caret_bottom_hold` independently to change how long the cursor stays dim. It inherits `caret_hold` when omitted. For a different animation, supply `prompt_style.caret_curve` or `transcript_style.scanner_curve` directly. Each is a list of 2–64 `[time, value]` pairs between 0 and 1. Start at time 0 and end at 1, in increasing order. Equal successive values create a hold. How the renderer moves between values is `prompt_style.caret_motion` and `transcript_style.scanner_motion`: `"ease"` (the default for both: a half cosine that slows to a stop at each value) or `"linear"` (constant speed, turning at once at an end). For the cursor the value controls brightness, and for the scanner it controls the position along the row.

```python
# Pause at both ends of the scanner sweep.
style["scanner_curve"] = [[0, 0], [0.1, 0], [0.5, 1], [0.6, 1], [1, 0]]
```

The scanner takes `scanner_pause` seconds before collapsing, uses `scanner_ease` as its expansion and collapse time constant, and fades its last light over `scanner_fade` seconds. Apply the client profile to update a running window (`docs/ui-configuration.md`, "Changing the UI live").

Set `prompt_style.caret_gap` to the trailing space in points between typed text and the prompt cursor. The keyboard profile uses 2 points.

The basic inline styles render in the prompt as they are typed, as the person's bubble will draw them once sent:
`*emphasis*` and `_emphasis_` in italic at the prompt's own weight (the regular weight, and so in the
person's bubble), `**strong**` in bold, `***strong emphasis***` in bold italic (in an AI's reply too), and inline
code in the bubble's monospace face on `transcript_style.code_fill`, from the frame the closing marker is typed. A
finished span's markers are hidden; they come back, dimmed by `ui_style.prompt_markup_opacity`, while the caret is
in the span or on either edge of it, or a selection overlaps it (the caret that just typed the closing marker leaves
them hidden until it moves). The markers stay part of the text sent, so the bytes sent, a copy, the caret and a
selection are unchanged, and a marker that does not pair yet is plain text. Only the bubble's own parse makes a span,
so `*.cpp and *.h` and `snake_case_name` hide nothing. Links keep `transcript_style.link_ink` with their source in
sight. Italic is the UI family's own italic face where the system has one (the macOS system font does), else Prax's
slant, as every reply's emphasis. The parse runs once per change of the text, never per caret move: about 0.7 ms at
the prompt's 32 KiB limit (larger pastes become attachments). The first 64 spans take their faces and any after them
show as typed, markers dimmed, so a draft full of Markdown stays as quick to edit as plain text. Quotes, pasted images
and large pastes show as before.
Headings, lists, code blocks, rules and tables are not drawn in the prompt; their markers show dimmed.
Strikethrough is drawn nowhere: `~~` is plain text in the bubbles and the prompt alike.

The window policy can return a `sounds` object with `select`, `tab` and `confirm` cues. Each has `from_hz`, `to_hz`, `duration_ms`, and `gain` (0–1). Omit a cue or set its gain to zero to silence it. A cue may instead be the name of another `sounds` entry that is an object, the same sound under a second name. `select` is the generic selection sound, the "bloop" (Glenn, 2026-12-05: "can you please make sure when I go "enter" in archive session, it just plays the same "bloop" as tab selection? This is our generic "selection" sound see."): the shipped `tab` is `"select"`, so a tab selected plays it, and a modal whose `accept_cue` is `"select"` plays it on Enter (the shipped "Archive <session name>?"). A table with no `select` takes the `tab` cue for it.

`prompt_style.text_peak` sets steady HDR brightness for the entire draft, capped by display headroom. The keyboard profile ships `prompt_style.bold` and `transcript_style.person_bold` off, so the person's own text is the regular weight in the editor and in the person's messages; either flag still turns that text bold, and markdown bold stays bold. In `transcript_style`, `person_flash_peak` and `person_flash_seconds` set the initial brightness and fade of a submitted message. `glyph_peak`, `glyph_seconds`, and `glyph_stagger` control an optional short-lived glow of newly streamed reply text. The shipped `glyph_peak` is 1, so new AI text has no HDR flash. Peak brightness is a linear-light multiplier capped by the display's available HDR headroom. A peak of 1 disables the corresponding effect. Reduced Motion disables both.

The client profile's `clear_draft_keys` binds the `clear_composer` action, which clears the active AI's draft, all its locally staged bubbles and every attachment waiting above its prompt (images and files) in one press, with or without text in the draft. The defaults cover Command with either the Mac Delete key (Backspace) or forward Delete.

Set `hold_on_enter` for client-side message staging. Enter holds the current draft in memory for that tab. Each additional Enter adds the draft to the same bubble as a paragraph of its own: a blank line goes between held messages, and each message keeps its own line breaks as typed. Empty Enter sends the combined message, exactly as the bubble shows it. Command-Enter adds the current draft last, after a blank line, and sends the held message. If a message is still sending or unread, the same press asks the working AI to take the queue. An empty composer with nothing waiting gives only the sound and scanner flash. Messages reach the server only on release. Slash commands execute directly.

Pasting a file, clipboard image, or at least 4096 bytes of text into an AI prompt, or dropping files on the window lists each as an attachment in a strip above the prompt's text, loading at once while its bytes are read, converted and checked off the frame thread, then ready or failed; typing goes on below it meanwhile (`docs/ui-configuration.md`, the `attachment_*` words). The contents are held in client memory until send. Enter or Command-Enter sends the ready attachments with the text and leaves a loading or failed one above the prompt for the next message. Releasing the bubble uploads each attachment over SSH to the server helper `~/.local/bin/nexus-receive` (Python 3 and Git). The helper resolves the AI’s configured instance and stores the bytes under `incoming/<unique directory>/<original basename>` inside its working directory. The AI receives that relative path, one line per attachment ahead of the text, and an image sent shows in the person's message from the window's own copy, inset from the bubble's corner as its text is, one paragraph gap above the text, as wide as the bubble allows where its pixels do (never larger than it is). Clipboard images use `pasted-image.png` and text uses `pasted.txt`. The client accepts up to 32 MiB per attachment and 128 MiB staged across tabs. An interrupted upload keeps the bubble available to retry during the current run.

A pasted image reaches the AI as an image. The AI's driver reads each `incoming/<24 hex digits>/<name>` path the prompt names, from its own working directory alone (a regular file of one name, not through a symlink), and gives each that is a PNG, JPEG, GIF or WebP by its bytes to the harness as an image with the prompt, the path kept in the text: Claude as an image block, Codex as an image input, Muse as an image part of the turn (its media type, bytes, width and height), Antigravity and Grok as an ACP image when the agent says it takes images. An image past 3.75 MiB, past 8000 pixels a side, damaged, or past 20 in one prompt, and every image for a harness that takes none, is not attached: the prompt tells the AI its path and why, and the person sees a notice saying the same. The upload needs the repository's `tools/nexus-receive` on the server login's PATH; an older copy that reads `friends.json` refuses every upload with `nexus-receive: Command '['git', ... 'HEAD:friends.json']' returned non-zero exit status 128`, and the window shows that line.

### Images in replies

An AI's reply that holds a Markdown image of an absolute path, `![what](/dir/file.png)`, shows the image in its place in the conversation. The window may run on another machine, so it never reads its own disk: it asks the server, over the same ssh the link's bootstrap uses, with `nexus-server reply-image <session> <path>`, and at most two at once. The server answers only for a session it holds whose AI works on its machine, and reads the file only:

- from under that session's working directory (its ais.json instance's `dir`), with every symlink resolved, the opened file's own path checked again, and nothing escaping it;
- never from the home's `.nexus`, `.ssh`, `.config`, `Library`, `.gnupg`, `.aws`, `.azure`, `.kube`, `.docker`, `.claude`, `.claude.json`, `.codex`, `.gemini`, `.grok`, `.netrc`, `.git-credentials`, `.npmrc`, `.pypirc` or `.local/share/keyrings`, from an ais.json `limit_keeps_out` directory, or from another AI's directory inside this one;
- when the path is absolute, at most 4096 bytes, with no control character and no `.`, `..` or empty part;
- when it is a regular file of one name (no hard links, no FIFO or folder) of at most 10 MiB;
- when its bytes are a PNG, JPEG, GIF or WebP image (by its magic bytes, never its name), at most 8192 pixels a side and 32 million pixels. SVG is never shown: it can carry script and fetch other files.

The window checks the bytes again when they arrive, shows at most eight images a reply and holds at most 64 MiB of them, letting go of the least recently drawn. An image that is not shown says why in its place, in one line: what the server refused and its reason, bytes that were no image, the server unreachable after three tries, or a server too old to send images. Only an AI's own reply shows images; a path in a person's message or another AI's bus message stays words. Nothing here shows the person what the AI could not already show: the AI can read every file under its working directory and could put its bytes in a reply as text. The window's record of the images is `src/reply_images.h`, modelled in `models/ReplyImages.tla`; the reading is `src/server/reply_image.h`.

#### Quoting and copying an image

A reply's image is quoted and copied as its text is (issue #1098), with the bytes the server sent, which are the file's own at its full size, never the smaller copy the window draws:

- **Quote.** A double-click on the image (a double tap on a touch screen) attaches the image itself to the tab's draft, as a pasted image is: a stamp above the prompt, sent with the next message, so the AI receives the image. What is typed stays, the clipboard is not touched, the prompt takes the focus, and nothing in the transcript moves. A double-click on text quotes the text as it always did. (`ui_flags.image_quote`; iOS cannot attach files yet and says so.)
- **Copy Image.** A right press (a two-finger click) on the image opens a menu of one row, Copy Image, at the pointer, in the session menu's look. A click on the row, a press slid onto it and lifted, or Enter with it lit copies the image; Escape, a press anywhere else or a scroll closes the menu with nothing done; while it shows it is modal for keys. On a touch screen a finger held still on the image for `ui_style.image_long_press_ms` (1000) copies it the same way; a finger that moves past the touch slop, or lifts sooner, scrolls or taps as ever. A copy plays the generic selection sound, the tab's bloop, once (`sounds.select`; Command-C's `sounds.copy` stays its own) and flashes the image white, subtly, inside its frame alone (`ui_style.image_copy_flash_ms`, `image_copy_flash_opacity`, `ui_colors.image_copy_flash`). (`ui_flags.image_copy`.) The gesture is `src/image_copy.h`, modelled in `models/ImageMenu.tla`.
- **A selection across an image.** A selection dragged from text above an image through text below it takes the image whole; one copy writes HTML with the paragraphs and the image (its original bytes, a data URL) in reading order, and plain text with the image's words in its place (`ui_text.image_clip_text`). (`ui_flags.image_copy_rich`; off, the text alone.)

What reaches the other app is each platform's clipboard as Prax writes it (`src/clip_write.h`): on macOS the original bytes under their own type (`public.png`, `public.jpeg`, ...), the full-size pixels as PNG and TIFF, HTML and text; on Windows the original bytes as the registered `PNG`, `JFIF` or `GIF` format, the full-size pixels as `CF_DIBV5`, `CF_HTML` and text; on iOS the full-size pixels as PNG, HTML and text; on Linux (Wayland, X11) HTML (the image a data URL) and text, since Prax's Linux backends offer no image type yet; on Android nothing yet, since Prax's Android backend has no clipboard. Plain text with the image's words is the floor everywhere a clipboard exists.

The optional `sounds` entries `open`, `close`, `dialog`, `confirm`, `cancel`, `ready`, `session_close` and `session_new` use the same chirp fields, with `notes` (1 to 4, a whole number: that many struck notes stepping from `from_hz` to `to_hz` instead of one glide) and `synth` (a layered, bell-like timbre). `open` and `close` are the overlay showing and hiding. `session_close` is the close cue: a tab or an AI session closed (Command-W on a terminal's or another closable tab, a clean session archived without asking), requested once per close on the press, in place of a dialog's accept cue when the dialog's `own_cue` says so; Enter on the shipped "Archive <session name>?" plays `select` alone instead (its `accept_cue`), and a question backed out of plays `cancel` alone. It ships as two parts, high then low: a struck bell at 590 Hz for 50 ms, then a plain tone falling 300 Hz to 270 Hz for 60 ms. `cancel` is a thin flat 285 Hz tone of 60 ms that rises over 25 ms and dissolves, so backing out never sounds like something was done.

A cue may be shaped, and may be several parts in a row. A shaped part (any of `attack_ms`, `decay_ms`, `sweep_ms` or `noise`; one note) rises linearly over `attack_ms` (0–100, tenths of a millisecond kept), falls exponentially to -60 dB `decay_ms` after that (0–4000), and fades over its last millisecond so it never clicks off; with `sweep_ms` (0–1000) its pitch moves from `from_hz` towards `to_hz` exponentially, nearly there by `sweep_ms`, and holds (a drum's kick); with `noise: true` it is seeded white noise, the same samples every time, and its pitch fields do nothing (a tick). `gap_ms` (0–1000) is silence before a part. `"parts": [...]` (2 to 4, and nothing else beside it) plays its parts in order as one cue; each is an object with these fields, or the name of another `sounds` entry that is one part, so two cues share it: the shipped `chick`, a noise tick of 8 ms, is not played alone. `session_new` is Command-N making a new session, played once on the press (Glenn, 2026-12-04: "cmd-n should have a sound too", "rising in tone", "chick-ah", "new_n1 is great. ship that"): the chick, then a short rising note, 500 Hz to 650 Hz over 60 ms with a 6 ms rise, 10 ms after it.

Copying selected transcript text clears its highlight and plays `sounds.copy`. All cues pass through the client audio player, where `/quiet` mutes cues for the selected session and account. With `NEXUS_SILENT=1` in its environment the window plays no cue at all (its audio output is never opened) and posts no system notification: every test, screenshot, mock and bench run sets it, so tests and benches make no sound and show nothing (AGENTS.md).

In an AI chat, `transcript_scroll_keys` maps key chords to `top`, `bottom`, `page_up` or `page_down`. Command-Option-Up and Command-Option-Down (and Control-Up and Control-Down) snap to the oldest and newest displayed output. Page Up and Page Down move one viewport. The prompt retains focus.


### Complete UI profile

See [UI configuration](ui-configuration.md) for the typography, layout, control palette, fonts, captions, keys,
scroll tuning, local clock and platform window options. These values are returned by `app.window`. Native fallback
values for the `ui_*` groups are generated from the shipped JSON at build time, so changing a fork's defaults does
not require maintaining a second list in C++.

The server also handles `app.notice`: input `{kind, ...named_fields}` produces a JSON string for command acknowledgements.
The shipped `client/window.star` gives the help sheet (`app.help`); `server/conversation.star` formats `/info`, `/usage` (the locked usage card: "Usage x% used", Claude's "Weekly x% used" and its Fable line when supplied, nothing when unknown; AGENTS.md "The usage card"), model/effort lists,
setting acknowledgements and goal status as Markdown. Native state changes and validation remain authoritative.

The client window operation `["select_prompt", "start"|"end"]` extends the focused AI prompt selection to the corresponding document edge, retaining its anchor. It does nothing outside a focused AI prompt or during input-method composition.

The connection presentation uses `ui_text.connecting_label` ("Connecting to nexus"), `ui_style.connecting_text_size` (56), and `ui_colors.connecting_ink` (white). While the link is connecting, it replaces the dashboard waiting captions with one centered label. It shares the prompt cursor's HDR pulse settings and respects reduced motion and display headroom. Connection failures retain their actionable diagnostics.

Once a window has heard its server and then loses it (the server ended the session, as a stop or handover does, or it
has not been heard for 6 s), every dashboard tab and every AI tab shows one centred card with `ui_text.disconnected_label`
("Disconnected"), in the `message_card` fill, ink and radius, in the middle of the whole window (as every popup is),
over the tab dimmed by `message_card.backdrop_opacity`; the strip stays clear, and terminal tabs show nothing and keep working. The card waits one second after the loss is
first seen (a handover's new server is heard sooner, so it shows nothing), never blinks while the loss lasts, and goes
the frame the link is heard again; the link reconnects by itself meanwhile (`src/sync/disconnected.h`,
`models/Disconnected.tla`).

The client’s `quote_style` accepts `show_marks` (default false) and `outline_width` (0–12 logical points, default 3): the width of the bar beside every quote, in the prompt and in each message of the transcript alike (the name is kept from when a message drew its quote in an outlined box). A quote stands one `ui_style` `bubble_padding_y` (the space a bubble leaves above a quote that starts it) from the text, image or table above and below it, never a paragraph's blank line, in the prompt as in every message, and the prompt's line under a quote starts right after that gap, as the bubble it is sent in shows it. Forks can override `app.quote_marks` and `app.quote_width`. The `output_selection_keys` map binds Shift-Up, Shift-Down, Escape and Enter to `previous`, `next`, `dismiss` and `quote` while an AI paragraph is selected; `quote` inserts the selection into the prompt as a Markdown quote through `Model::insert_text`. The reading keys (`find_keys`, `find_bar_keys`, `copy_message_keys`) bind the window commands `find` (`open`, `next`, `previous`, `close`) and `copy_message`, and the panel `find` stands before `transcript` while the find bar is open (`docs/ui-configuration.md`, "Reading the transcript").
