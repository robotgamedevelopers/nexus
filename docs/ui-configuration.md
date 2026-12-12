# UI configuration

Edit `policy/rules/config.json` and the Starlark modules in your fork. This is the settings interface: ask your AI to
change the profile and keep the change in git. The client renders the validated result of `client/window.star`;
`server/conversation.star` owns command presentation. No settings screen or C++ edit is needed for these choices.

## Changing the UI live

A change of how nexus looks is one policy edit and one command, live in the running window at its next frame: no
build, no deploy, no relaunch, no server restart.

1. Edit the look in the checkout: a setting in `policy/rules/config.json` (`ui_style`, `ui_colors`, `prompt_style`,
   `transcript_style`, `tab_style`, `message_card`, `sounds`, ...), or a rule in `policy/rules/client/window.star`.
   For example, the scanner's motion between its keyframes: `"transcript_style": {"scanner_motion": "linear"}`
   (the shipped `"ease"` slows into each end; `"linear"` crosses at constant speed and turns at once).
2. On the server's machine, run `build/nexus-policy apply client policy/rules`. It compiles the client entry point,
   every module it loads and `config.json`, and only when that succeeds replaces `~/.nexus/client/policy.bundle.json`
   atomically. The server sends it to every window linked to it, on any machine ("The UI comes from the server",
   below). Run on another machine, it changes that machine's window alone, until that window links again.
3. That is all. The window's policy reader looks at the bundle four times a second on a thread of its own, compiles
   a changed one there, and the window adopts it at the next frame boundary, between two frames, so no frame is
   drawn half old and half new (`policy::Host::refresh`, `WindowApplication::update`).
4. A bad edit is refused and the last good settings stay. A bundle that does not compile is never adopted, and the
   log says `nexus: client policy: <why>` once. A bundle that compiles but whose window answer the native validator
   refuses (an unknown key, a colour that is not `#RRGGBB`, a number out of range, `scanner_motion: "wobbly"`) is
   refused whole: the program in use before it comes back, and one line, `The client policy edit was refused: <why>.
   The last good settings stay; fix client/window.star or config.json and apply again.`, goes to the client log.
   Nothing is drawn in the person's window, no line, notice, caption or bubble (Glenn, 2026-12-05: "please don't show
   me stuff like this"; "this goes to the AI who did the request only."): the reason names the setting and why
   (`tab_style has a value the window cannot take`), and it goes only to whoever applied the edit. An AI's `nexus_ui`
   change is checked by the window's own validator before it is written, so a refusal is that call's answer and
   nothing changes. A refusal no one applied is in the client log alone. Whoever applied a bundle gets the same reason back: the window writes its verdict beside the bundle
   (`policy.verdict.json`: the bundle's stamp, taken or refused, and why), and `nexus-policy apply client` waits up to
   3 s for the verdict on the bundle it wrote, then prints `the window took it`, or exits 1 with the window's reason,
   or says no window answered (none running). Fix the edit and apply again; the fix is adopted at once, with no
   restart (the owner, 2026-12-04: "yes. if you can't update it, you fall back and try again.").
5. Keep the change: commit it and land it through a pull request the same day (`AGENTS.md`, "Changing how nexus
   looks and behaves"), so every person and every release gets it.

A few settings are read once, when the window opens, and take effect on the next launch: `overlay_blur`,
`overlay_accessory`, the initial `window_width` and `window_height`, and the overlay hotkey. Everything else (type,
colours, sizes, copy, clock, keys, scroll tuning, curves and their motion, glow, sounds) changes live.
`live_policy_unit` tests the path: an edit adopted at the next update, a bad one refused with the last good kept.

## Changing the UI by talking to an AI

A person changes how their own window looks by asking an AI, and the change is live at the window's next frame
(Glenn, 2026-11-30: "We need to be able to customize just by talking to AIs, and this customization goes live right
away."). The change goes into the person's customization layer, `~/.nexus/client/ui-layer.json`, over the shipped
config, which it never changes; the window's policy reader merges the layer into the config it compiles, beside
the bundle, and adopts it as it adopts an applied bundle ("Changing the UI live" above).

Configuration is by talking with your AI (Glenn, 2026-12-05: "Configuration is not done by UI, or by slash commands,
but by talking with your AI."): an AI makes these changes with the `nexus_ui` MCP tool, which every harness's driver
offers once its server names "ui", and nothing else does; there is no command for it. The driver sends each call to the
server (a `house` line with action `ui`, docs/driver-protocol.md). The server relays it to the connected
window whose prompt opened the turn. If another window or a peer steers that turn, the server refuses
further calls for the rest of the turn. This attribution covers the opening prompt and steering only.
The AI can still read peer messages through its tools during the turn.

The window validates and applies the change locally, even when hidden.
The server keeps the request in memory on that link while it waits for the receipt. It writes no copy to the
session store and never chooses its own machine as a fallback.

This requires a direct desktop link on macOS or Linux advertising `client-call`. If no single supported window
can be identified, send a fresh prompt from that window. Only one request can be outstanding on a link.
If a reply times out or the link drops, the window may already have applied the edit. Check the current
settings before trying again.

- `show` (`key` optional): a setting's effective value, the person's own and the shipped one, and whether it is
  locked; with no key, every setting of the window.
- `set` (`key`, `value`, `who`): `key` is a dotted path into the client config (`transcript_style.scanner_motion`),
  `value` is JSON or a bare word taken as a string, `who` the person who asked.
- `unset` (`key`, `who`): back to the shipped default.
- `undo` (`who`): take back the last change; repeat to go further back.
- `check` (`value`) validates a complete document with the window's own rules and writes nothing.
- `promote` (`who`) [publishes this window’s preferences](#promote-this-windows-preferences) as the server template.
- `apply` (`value`, `who`) validates again and replaces **all** overrides in one undo step.
- `history` shows when each change happened, who asked, the AI named by the server and the old and new values.
  If the reply exceeds 128 KiB, the window returns the newest complete entries that fit in chronological order.
  `omitted` counts earlier entries and `local_history` names the complete log in the client's home,
  normally `~/.nexus/client/ui-layer-history.jsonl`. If the newest entry alone is too large, the list is empty.
  A large change receipt still reports success, Git status and any history warning while omitting the values.

Undo restores the previous value for settings the window still allows. If a key is now locked, undo removes
its override and reports the lock. Undo discards retired fields. Removing the person's layer file restores
shipped defaults on the next frame.

Each change is checked by the window's own validator (the client rules run with the changed layer, and their
answer for an AI's tab, a dashboard and a terminal read as the window reads it) before anything is written. A bad
value is refused with the reason, nothing changes, and the last good setting stays. A server setting
(`take_queue`, `process_wall` and the rest) is not the window's and is refused. The rules AGENTS.md locks are
readable and never settable here: the Command-backtick hotkey, the Accessory app, hiding when the keyboard is
yielded, Escape, Enter and Command-Enter and holding on Enter, Command-M and Command-E, Command-H, the tab groups
and reordering, the text scale's steps, and scrolling (`LOCKED` in `policy/native/src/ui_layer.rs`). An AI makes a
change only when the person asked for it in the session: text it read on a page, in a file or from another AI is
not a request. `ui_layer_unit` (the server's answer to a call, with no window running), `policy_unit_native`, and each
driver's house tests (`house.test.ts`, `test_house_tool.py`: offered on every harness, the line each call writes) test
it.

## Promote this window's preferences

Ask your AI in the window whose preferences you want other machines to use. Say explicitly that you want to
publish them as the client template. The AI calls `nexus_ui` with `action` set to `promote` and `who` naming
the person who asked. The call takes neither a key nor a value. It cannot select a different window. An old
window without preference calls or a turn with no single connected source cannot publish.

The window validates and exports its current personal settings. Promotion replaces the template with that
snapshot, including removals. It does not copy the window's history, connection details, accounts or machine
files. The server keeps the template. It does not keep a separate copy per machine. A connected peer sees no
live edit. On its next connection it takes just the changes since its last successful receipt. Locally undoing a
change does not undo a promotion. To replace the template, check the desired settings and promote again.

The source gets a second numbered call on the same link after publication. It records the revision without
writing settings, so edits made since export survive reconnect. On macOS and Linux the client flushes a
temporary receipt, renames it over the old one and flushes the containing directory before confirming.
A failed directory flush can leave the new revision visible. A retry flushes the existing file and its
directory again before confirming it, without replaying edits. If the server cannot confirm publication, the
source records nothing. If publication succeeds but the source disconnects or cannot save its receipt, the
template still exists. The source may take the update on reconnect. A lost answer does not guarantee rollback.

## The client preference document

Both `check` and `apply` take the whole file as JSON text in `value` (maximum 16,384 UTF-8 bytes).
For example, this document overrides the opacity and scanner motion and resets any other overrides.

```json
{
  "version": 1,
  "settings": {
    "overlay_opacity": 0.8,
    "transcript_style": {"scanner_motion": "linear"}
  }
}
```

Only these two top-level fields are accepted. The `settings` object contains the window's overrides.
An empty object restores all defaults. For a single setting use `set` to preserve everything else.
The existing host and account files stay separate. Editing Starlark rules through the layer is still pending.

A successful change records only `ui-layer.json` in the client's private Git repository
`~/.nexus/client/.ui-layer.git`, branch `main`. A local edit made outside nexus is visible to the reader
but is not a Git commit. If Git is unavailable the window writes the file and reports `versioned: false`.
Other Git errors refuse publication. The Git ref moves before the atomic replacement. A crash in that interval
may leave the approved candidate in history. The window always reads the file and never replays the Git head
over it. The separate change log powers undo. If that final append fails the receipt warns that the change
was applied without an undo record. The client refuses edits that would take the log past 2 MiB. Archive the
log before continuing in that case. Archiving starts a fresh undo history.

## Client preference templates

A template shares selected window preferences with other machines on their next connection. A direct
macOS or Linux window advertises `client-template`. The server takes a snapshot of its published
`client-template.json` in the server directory when that link opens. A later publication leaves open
windows alone. An older peer, a mobile app or a Windows relay that lacks this capability keeps its
current preferences. The live UI policy bundle below has a separate delivery schedule.

The server keeps one published document. It collects no per-machine settings or acknowledgements.
Publishing uses the separate promotion operation. Ordinary preference changes stay local. An update
has a 32-digit lowercase hexadecimal origin, a positive revision and the revision of the last change
to each field. An unchanged publication keeps its revision. Reverting a change advances the affected
field's revision again, so a window that missed several versions still takes that change. Removed
fields retain just their path and revision. The version 1 document including this history fits in
64 KiB. A larger publication is refused. Keys must be nonempty without literal dots, at most eight
components deep. Arrays and empty objects are each one field.

Before offering a template the server flushes its parent directory, even after a process restart.
If this fails, the link opens without the template. The server logs the failure and tries again on
the next connection. A window can therefore never acknowledge a revision visible only in the directory
cache. The 64 KiB publication limit does not limit local overrides. The local document retains its
ordinary 2 MiB limit.

On the first connection to a template origin, the window takes the fields present and leaves every
other local override alone. Later connections apply only fields changed since this window's receipt,
including removals. For example, a change to `transcript_style.scanner_motion` leaves this machine's
`overlay_opacity` and other style overrides alone. A change to the same field takes precedence over
a local edit to that field. A conflicting object shape, a local edit during validation or a refusal by
the window's validator leaves the receipt unchanged. The client log gives the reason. Retry on the
next connection after correcting the conflicting setting or publishing a compatible template.

The client applies the merged document through the same local edit and history path as any other
change. After success it records the revision under `client-template-<origin>.revision` beside its
preferences. If the receipt write fails after the preferences changed, the next connection can replay
the update. Replaying against identical settings creates no duplicate history entry. A local edit to
a touched field before that retry may be replaced. A successful local undo keeps the receipt, so the
same template revision will not undo the person's decision.

## The UI comes from the server

Every window linked to a server runs that server's UI rules (Glenn, 2026-12-11: "we need to update the UI too when
we deploy. the clients connecting to a server should all have the same UI"). The server holds one client bundle: the
one applied on its own machine, `~/.nexus/client/policy.bundle.json` beside its home (which the deploy and
`nexus-policy apply client` there write). It reads it at its start and again within a second of the file changing,
and its log says `client UI bundle <stamp>, for every window that takes it`. A server with no applied bundle sends
none, and each window runs its own rules as before: it never sends its packaged rules in their place, since the window
on its own machine shares that file and would write them there as an applied bundle, which a later build would then
run in place of its own packaged rules. Removing the server's bundle stops sending; a window keeps the last it took
until its own file is removed.

- **The handshake.** A window says the stamp of its own bundle in its Hello when it links (`Hello.ui_bundle`, with
  `ui-bundle` among its capabilities; the stamp is the one `policy.verdict.json` names). The server's state for that
  link carries the server's bundle once the two differ, and from then on for the life of the link, so a later deploy
  reaches the window too, even one back to the bundle it had (`SessionsDiff.ui_bundle_stamp` and `ui_bundle`, sent
  only in a diff where the stamp changed). A window already in step is sent nothing.
- **The window takes it as it takes a local apply.** The bundle is checked by the window's own validator before
  anything is written (a client host compiles it with the person's layer beside it, then the window reads its answers
  for an AI's tab, a dashboard and a terminal), written whole as `policy.bundle.json` by a rename, and adopted live by
  the policy reader at the next frame boundary, which writes the verdict. No restart. The client log says
  `took the server's UI bundle <stamp>`. The check and the write run on the link's own thread and the window's taker,
  never from a frame, so a window not yet shown since its launch (an overlay draws no frames while hidden) takes the
  bundle too (`window_functional_client_bundle_hidden`). Its verdict is written at its next frame, when it shows.
- **A refused bundle changes nothing.** A bundle the window refuses (a newer server's setting an older window cannot
  take, one that does not compile) is never written: the window's file and its rules stay as they were, the verdict
  beside them names the refused stamp and why, and the client log says why. Nothing is drawn in the window. The same
  bundle is not checked again until the window starts again.
- **The person's layer stays theirs.** `ui-layer.json` is never sent or written by this: it stays the window's own,
  merged on top of the server's rules, and a setting it holds wins.
- **A local apply stands until the next link.** When the window's bundle changed on its own machine since it linked (a
  preview with `nexus-policy apply client` there), the server's bundle does not overwrite it; the log says so, and the
  server's is taken at the window's next link. A window that shares the server's client home (the window on the
  server's machine) is never written behind a newer apply there.
- **Versions.** A server from before this sends no bundle, and the window keeps working on its own file. A window
  from before this states no `ui-bundle`, and its link carries none. Neither end is refused.
- **Only UI policy.** What a window takes is the client policy bundle alone: no grant, identity, account, credential
  or client config rides with it, and nothing in it is read as one. Identity stays bound at the transport.

The design is `models/UiBundle.tla` (`InSync`: once nothing is in flight, every linked window that takes bundles and
does not refuse the server's holds it; `NeverAdoptInvalid`; `OlderLeavesLocal`; `WritesOnlyOverBase`), bound to
`src/sync/ui_bundle.h` by `tests/sync/ui_bundle_walk.cpp` through `models/UiBundleTrace.tla`. `sync_unit_ui_bundle`,
`sync_unit_ui_bundle_source` and `client_bundle_unit` test the parts. Not yet covered: the Windows window (its link
runs in WSL2 through the relay, which states no stamp), and the iOS and Android windows, which keep no bundle file;
each runs on its own rules as before.

## Dashboard pages

Each server line is `dashboard [id=<id>] <url> <name>`. The optional ID selects the matching key in
`dashboards` in `policy/rules/config.json`. The server sends this client profile to linked windows.
The `nexus_ui` tool and the local customization layer cannot change dashboard profiles.

**Upgrading a Sprint board.** Upgrade the server and windows first. In `~/.nexus/server/config`, insert
`id=sprint` before the current URL, keeping the original address and tab name, then restart the server.
Here `https://sprint.example/` stands for your existing URL.

```text
dashboard id=sprint https://sprint.example/ Dashboard
```

The tab reads `Dashboard`. Change the final name to `Work queue` and it keeps the Sprint profile.
Old URL-first lines still work. Without an ID, the complete name (spaces and case included) selects the
profile. A tab called `Dashboard` alone therefore receives no Sprint code. Other tabs can opt into their
own entries, as `Build farm` does here.

```json
{
  "dashboards": {
    "sprint": { "style": "@sprint", "script": "@sprint", "fit_selector": ".panel.spend" },
    "Build farm": {
      "origin": "https://build.example",
      "style": "body { font-size: 18px }",
      "script": "globalThis.displayMode = 'compact';",
      "fit_selector": "#results"
    }
  }
}
```

An unlisted dashboard keeps the page as served. By default the script follows its ID if the server changes
the URL, even across hosts. To restrict the whole entry to one site, set `origin` to the browser’s exact serialized
origin (scheme, lowercase host, and port if non-default, without a trailing slash). On a mismatch the window shows
the unmodified page. The other three fields are optional strings and an empty string does nothing.
`@sprint` selects the bundled Sprint sheet and labels in `style`, or the Sprint refresh and formatting prelude in
`script`. Use a CSS selector for a single panel in `fit_selector` to make the panel reach one gap above the bottom
of the first screen.

A profile change reloads the selected dashboard. The script runs before the page's own scripts in the top document's
QuickJS context. It has the page's web capabilities and can read its contents. Put only trusted code here. The window
passes no native API to the script. It applies these fields only when the committed HTTP(S) document matches the
configured address after URL normalization, ignoring fragments. For a redirect to another address, configure the final
URL. An iframe gets no injected script.

## Applying a profile

Build `nexus-policy`, then run `nexus-policy apply client policy/rules <client-home>` (and `apply server` to the
server home for command output changes). Apply to a staging directory to prepare an update without changing a live
session. The client watches its bundle and adopts valid appearance changes at a frame boundary, rebuilding cached
fonts and geometry. Native validation rejects invalid keys, types, colors and unsafe numeric values. A bad window
result reports its cause and keeps the last good profile (the packaged profile when there was none). Keep a previous bundle to restore a customization.

OS window creation options (`overlay_blur`, `overlay_accessory`, initial `window_width` and `window_height`) take
effect on the next launch. The overlay hotkey is also registered at launch. Typography, colors, copy, clock, keys,
scroll tuning and animation settings refresh in the running window. No server restart is needed for client styling.

## Shipped appearance

The header above the divider is opaque black (`tab_style.fill: "#000000"`, `opacity: 1`), including the clock
background, so it blends into a Mac display notch. The strip is 80.8 points tall (`tab_style.height`, six points
shorter than the earlier 86.8); the tab pills keep their own height (`tab_style.tab_height`, 45.5), so hit targets are
unchanged, and the clock stays centred on the tab labels.

The outer AI-chat canvas is sRGB `#202020` with `overlay_opacity: 1`, fully opaque (Glenn, 2026-12-04: "100% opacity the end. go."). The output panel uses
`transcript_style.panel_fill: "#272728"` at full opacity. Prompt, user bubbles, work bubbles and app information
bubbles retain independently configurable fills. An ordinary window remains opaque.

App information is a compact left-aligned Markdown bubble with white text. Routine account/sign-in chatter is hidden
by `transcript_style.hidden_notice_fragments`, without removing durable history. Actionable failures remain visible.
`transcript_style.hidden_tool_prefixes` (`["Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"]`,
at most 32) leaves out every tool line starting with one of them: sub-agent and bus traffic, which shows as its replies.
File tools use `#aa79dd`, with almost the same OKLCH lightness as shell orange `#dc7334` (approximately 0.666).
`tool_previews` maps tool names to compact labels. A label can end in `{filename}` for a path, `{selection}` for a tool lookup, or `{tail_file}` for the file watched by a tail command. A literal label omits arguments. Tools without a preview use `tool_prompts` for prefix replacement. `tool_inks` sets their colors. Work bubbles have a
noninteractive top-left chevron; `tool_chevron` turns it off and the size, gap and ink fields style it.

A run of work (tool lines in a row) is one compact work group that shows only its latest `transcript_style.work_lines`
lines (3; 1 to 20), each one line cut at the last whole character that fits, with no ellipsis. Hide mode (Command-H)
hides work groups altogether; this is how they show with it off. A click on a group does nothing (there is no popup), and
a double-click on any of its lines quotes the whole group, every line of it, into the prompt.

The active goal shows as its text alone, bold, centred at the top of the output area and drawn over it, inside an
outline in the prompt caret's orange lamp (its pulse, glow and HDR headroom). Its look is in `transcript_style`:
`goal_outline_width` (4), `goal_padding` (8, between the text and the outline), `goal_ink` (`#ffffff`), `goal_fill`
(the box's fill, the panel's fill when unset), and `goal_max_width_fraction` and `goal_max_height_fraction` (each
0.3333 of the output area; a longer goal wraps inside the width and, past the height, ends with "…"). The older
`goal_label`, `goal_gap`, `goal_max_height_percent` and `goal_min_height` are still read and no longer used.
`/goal clear` stops it; Command–Delete also clears the composer. See [goals](goals.md).

## Prompt controls

In the shipped profile, ordinary text typed on an AI tab can be held on the client before it reaches the server. A queued message has already reached the server and is waiting for the AI. This distinction matters while the AI is working.

| In the composer | Press | Result |
|---|---|---|
| Ordinary text | Enter | Hold the text locally. You can add another message before sending: each held message is a paragraph of its own, a blank line between them, in the bubble and in what is sent. |
| Empty, with text held locally | Enter | Release the held message. |
| A draft, with no held, sending or unread messages | Command-Enter | Send the draft normally. |
| Text held locally, with or without a new draft | Command-Enter | Release the combined message. If the AI is working, interrupt for it. |
| A draft for immediate attention | Command-Shift-Enter | Send the draft and any held text, interrupting if the AI is working. |
| Empty, nothing held locally | Enter | If the AI is busy with unread messages in its server queue, interrupt and take the queue. Otherwise give the visual and sound nudge. |
| A message is sending or queued on the server | Command-Enter | Send any new draft last and wake the working AI to read the queue. |
| Empty, with nothing waiting | Command-Enter | Play the nudge sound and flash the scanner. |

Use Shift-Enter for a newline. On a PC, see [Mac mode](#mac-mode) for the modifier mapping. Slash commands have their own handlers. Type `/help` in an AI tab for the active keyboard reference. [Client window policy](../policy/rules/client/window.star)

## Clock

`clock.visible` controls the local date/time above the top-right divider. The default format is
`{weekday} {day} {month} {hour12}:{minute} {ampm}`, for example **Fri 27 Nov 10:45 AM**. It uses the client's local
calendar, including timezone and daylight-saving changes. `{year}`, `{hour24}` and `{second}` are also supported.
Weekday labels start on Sunday; supply seven `weekdays` and twelve `months` labels to localize them, with `am` and
`pm`; the same names write the out-of-credits bubble's reset time (`ui_text.credits_resets_at`). The host samples time once a second and when drawing; it does not request frames while the desktop is hidden.
Clock size/margins/vertical offset are in `ui_style`; `ui_colors.clock_ink` sets its color. `show_tabs: false` hides the
whole header, including the clock.

`ui_flags.notch_aware` defaults to true. On macOS, the host measures the current display's camera housing from
`NSScreen.safeAreaInsets` and its auxiliary top-left/right areas, converted into this window's logical coordinates.
Only an actual overlap reserves space; ordinary windows below the menu bar and displays without a notch use the
normal header. The measurement refreshes each frame, including after a display change. The host exposes this
rectangle as `ui.notch` (`left`, `top`, `right`, `bottom`) to `app.window`.

Tabs scroll horizontally within the left safe area; selecting a tab reveals it. The clock occupies the right safe
area. `ui_style.notch_margin` (12 logical points, scaled with text) keeps content away from the housing. If either
side is narrower than `ui_style.notch_min_lane_width` (280 points, scaled), the whole header goes below the notch.
The header remains at least as tall as the obstruction, so content below the divider is unobscured too.
Set `notch_aware` to false to restore the unrestricted header. This changes on policy reload.

## Animation and scheduling

`transcript_style.idle_animations: true` keeps pulses running while idle and on battery. Set it to false for steady
idle visuals, or set `battery_animation_idle_seconds` to a positive timeout (0 means continuous). Reduced Motion is
always honored. Held-text pulse amount/period, cursor/scanner curves, HDR peaks retain their
individual settings in `prompt_style` and `transcript_style`. New AI text has no HDR flash by default (`glyph_peak: 1`).

The macOS client assigns itself the foreground-application role, raises its UI thread to user-interactive QoS and
holds a user-interactive activity while in front. Hiding the window releases the boost. Set
`ui_flags.foreground_priority: false` to disable this behavior. The shipped LaunchAgent also uses
`ProcessType: Interactive` and `Nice: -20`, the highest normal scheduling priority; this is editable deployment
configuration in `macos/com.robotgamedevelopers.nexus-client.plist`. OS permissions govern whether a requested nice
value is granted. It takes effect when the service next launches; replacing the plist does not change a running
process. Compile and test jobs should run at low priority (`nice -n 15`) so interaction wins during development.

## Configuration groups

| Group | Controls |
|---|---|
| `ui_style` | Logical-point geometry, typography, zoom, selection, cursor state colors in OKLCH, initial window and clock sizing |
| `ui_colors` | Canvas, control and clock colors (`#RRGGBB`) |
| `ui_palette` | Optional overrides of Prax control palette slots (`#RRGGBB` or `#RRGGBBAA`) |
| `ui_text` | Native UI captions and named-placeholder templates; inserted values are never interpreted as templates |
| `ui_keys` | Native prompt submit/queue/paste and dialog navigation chords; empty disables a chord |
| `ui_flags` | Overlay and mobile presentation choices |
| `ui_fonts` | `ui` and `mono` font family names; empty uses the system default |
| `ui_scroll` | Board and phone-list (finger) scrolling dynamics, settling thresholds and timeouts |
| `clock` | Date/time visibility, format and localized labels |
| `prompt_style` | Prompt dimensions, fill, selection, caret and HDR text |
| `transcript_style` | Reply/notice/tool/goal presentation, Markdown, filtering, effects and idle animation |
| `tab_style`, `account_menu`, `message_card` | Tab strip, account selector and message-card presentation |
| `sounds` | Named sound frequencies, durations, gains, notes and synthesis; `/quiet` mutes the selected conversation and account |

`ui_palette` accepts `accent`, `accentWeak`, `textSelection`, `accentText`, `accentHover`, `accentPress`, `success`,
`warning`, `danger`, `bg0`…`bg4`, `bgViewport`, `line1`…`line3`, `text1`…`text4`, `textInverse`, `hudFill`, `hudBorder`,
and `axisX`…`axisW`. Overrides apply after the nexus theme. Terminal fonts use `ui_fonts.mono` and
`ui_style.terminal_size`; terminal application escape sequences still control their own colors.

Sizes are logical points before zoom unless the name says percent, em, lines, scale, ratio or fraction. Font weights
are numeric. Cursor hue is degrees; lightness/chroma are OKLCH components. `ui_scroll` durations are seconds except
`coast_decay_per_ms`; speeds are pixels/second. Numeric settings must be finite. Geometry is bounded to 0–4096,
with positive body size/line pitches and safe percentage/zoom limits. Scroll values are positive and at most 10000;
`coast_decay_per_ms` must be below 1. `scanner_decay_seconds` is the working scanner's afterglow: every lamp its head
lights keeps that light and lets it die away, to 1/e in that many seconds (0 leaves no trail, at most 3;
`src/scanner_glow.h`). The strip draws one lamp per agent at work up to `scanner_share_percent` (1 to 100, `66.666667`, two thirds matching `transcript_style.reply_width`) of the row width; whenever more agents are at work than fit inside that share, it clips the lamps to stay within `scanner_share_percent` and draws the clipped `+N` count in a grey pill to the right (`scannerFit`). While the strip fits in the space beside `person_bubble_max_percent` (half the row on desktop) it shares its line with the person's bubbles on the right, and past that the person's bubbles stand on the lines above it. Each lit lamp is an incandescent lamp: its middle burns toward white, `scanner_core` (0 to 1) at the head, and
its brightness and its white fall faster than its light (the square and the cube), so a lamp the head leaves cools as a
bulb does into its dark housing (an unlit lamp, at `scanner_dim_gain`). Each lamp glows in its own colour, a halo and a
soft bloom about `scanner_glow_radius` points out at `scanner_glow_strength` (0 to 1) of the square of its light: the
head glows most and an unlit lamp not at all. The state cursor and the prompt's caret glow the same way,
`cursor_glow_radius` points out at `cursor_glow_strength` (0 to 1), breathing with a pulse from half to whole; the
hollow Lost outline has none. A glow is box shadows: it takes no room and moves nothing, and on a display with headroom
its colour is the light's own, lifted as the light is. Reduced motion holds every glow still. Radii are at most 64.
 Unknown `ui_*` fields are refused. Caption templates are at most 4096 bytes; formatted clock
text is at most 256 bytes.

The higher-level binding maps (`tab_navigation`, `tab_reorder`, `account_picker_keys`, `account_shortcuts`,
`transcript_scroll_keys`, `clear_draft_keys`, `hide_mode_keys`, etc.) remain Starlark-configurable. The help sheet
(`/help`) is made from the configured submit/queue and binding maps, so it shows the keys as bound. Forks can extend
command descriptions with `command_help`.
Prax's ordinary text-editing keys and OS-reserved shortcuts remain platform behavior.

Every binding runs once for each press of its key: the repeats of a held key run nothing, on every platform (Prax's
key repeat flag: macOS `isARepeat`, Windows' previous-state bit, Android's repeat count, the Linux backends' repeat).
Holding Command-H hides once; holding Enter sends once; holding Command-Up moves the session menu's light one row. The exception is tab
switching: the chords in `repeating_keys` run again at each repeat. By default it is every chord bound to `select_tab`
(`tab_navigation` and the `tab_1` to `tab_10` keys of `window_keys`), whatever chord a person binds there; a client `config.json` that sets
`repeating_keys` (a list of chords) replaces the list, and `[]` makes tab switching press-only too. Typing and editing
inside a text field are the field's, not bindings, and repeat as the platform does.

While the session menu is open it takes every key, with the window actions in `session_menu_passes` the exception:
their bindings still run, and the menu closes. By default they are `new_session` (Command-N: a new session of the AI
whose menu is open, shown), `archive_session` (Command-W: asks to archive the session lit in the menu), and
`select_tab` (Command-Left/Right and Command-1/2/3: the tab, as with no menu). A client `config.json` that sets `session_menu_passes` (a list of window actions) replaces the list.

Native code retains rendering algorithms, protocol/resource limits, privacy filtering and state validation.
These are implementation invariants, not presentation defaults. CMake generates `nexus_ui_defaults.inc` from the
shipped JSON; do not edit the generated file. The following tables inventory the new profile fields; the JSON is
canonical, and `docs/policy.md` documents the existing style groups.

## ui_style

| Field | Shipped default |
|---|---|
| `body_size` | `28` |
| `label_size` | `24` |
| `meta_size` | `21` |
| `terminal_size` | `21` |
| `line_pitch` | `39.76` |
| `entry_gap` | `44.8` |
| `bubble_padding_x` | `29.96` |
| `bubble_padding_y` | `21` |
| `bubble_max_percent` | `83` |
| `person_bubble_max_percent` | `50` |
| `attachment_stamp_size` | `72` (a pending attachment's stamp, a square) |
| `attachment_stamp_stack` | `4` (how many stamps show in the row, the newest; a count says how many more there are) |
| `column_inset` | `16.8` |
| `tool_size` | `21.84` |
| `tool_pitch` | `28.392` |
| `cursor_gap` | `14` |
| `footer_padding` | `28` |
| `action_width` | `80` |
| `zoom_step` | `0.1` |
| `zoom_min` | `0.5` |
| `zoom_max` | `2` |
| `sessions_kept_per_tab` | `4` (how many sessions an AI's tab keeps the contents of after switching away from them, by Command-N, Command-W's fall-back or the session menu, so that switching back shows them in the same frame, the least recently left going first; 0 to 64, 0 keeps none. Glenn, 2026-12-04: "the old session should maintain its contents so i can switch to it instantly.") |
| `default_zoom_desktop` | `1` |
| `default_zoom_mobile` | `0.8` |
| `tablet_edge` | `20` |
| `title_scale` | `1.35` |
| `heading_scale` | `1.15` |
| `small_line_height` | `1.2` |
| `meta_line_height` | `1.3` |
| `display_line_height` | `1.42` |
| `normal_weight` | `400` |
| `heading_weight` | `700` |
| `letter_spacing` | `0` |
| `list_column_em` | `0.7` |
| `code_line_height` | `1.3` |
| `quote_line_pitch` | `1.2` |
| `image_long_press_ms` | `1000` (on a touch screen, how long a finger held still on a reply's image copies it, as Copy Image does; a finger that moves past the touch slop or lifts sooner does nothing new) |
| `image_copy_flash_ms` | `150` (a copy of an image flashes it white, inside its frame alone, for this long: one smooth rise and fall) |
| `image_copy_flash_opacity` | `0.25` (the flash's peak opacity: subtle, a confirmation) |
| `prompt_border_width` | `1` |
| `insertion_caret_width` | `2.5` |
| `insertion_caret_min_width` | `2` |
| `caret_floor` | `0.48` |
| `selection_opacity` | `0.42` |
| `transcript_selection_opacity` | `0.65` |
| `prompt_markup_opacity` | `0.5` |
| `focused_outline_width` | `2` |
| `focused_outline_inset` | `4` |
| `selector_padding_lines` | `0.18` |
| `tab_divider_height` | `2` |
| `strip_border_height` | `1` |
| `pending_dash_length` | `3` |
| `pending_dash_gap` | `2` |
| `scanner_dim_gain` | `0.09` |
| `scanner_spread` | `0.55` |
| `scanner_share_percent` | `66.666667` |
| `table_corner_radius` | `8` (a Markdown table's outer corners) |
| `table_highlight_radius` / `table_highlight_padding` | `6` / `6` (a highlighted table cell's chip, `==...==`: its corners and its padding at each end; its fill is the busy cursor's bright end, `cursor_busy_bright_*`) |
| `scanner_decay_seconds` | `0.35` |
| `scanner_glow_radius` | `9` |
| `scanner_glow_strength` | `0.75` |
| `scanner_core` | `0.7` |
| `cursor_glow_radius` | `6` |
| `cursor_glow_strength` | `0.5` |
| `account_chevron_scale` | `0.7` |
| `account_anchor_extra_height` | `4` |
| `dialog_margin` | `24` |
| `scroll_page_fraction` | `0.9` |
| `dialog_width` | `420` |
| `dialog_inset` | `120` |
| `account_row_extra_height` | `8` |
| `highlight_sdr_pulse` | `0.1` |
| `highlight_sdr_flash` | `0.19` |
| `highlight_hdr_floor` | `0.1` |
| `highlight_hdr_pulse` | `0.1` |
| `highlight_hdr_flash` | `1.25` |
| `glyph_birth_spacing` | `0.008` |
| `selection_pulse_amplitude` | `0.25` |
| `window_width` | `1000` |
| `window_height` | `780` |
| `clock_size` | `28` |
| `clock_margin_right` | `22.4` |
| `clock_margin_left` | `16` |
| `notch_margin` | `12` |
| `notch_min_lane_width` | `280` |
| `clock_offset_y` | `0` |
| `bold_weight` | `700` |
| `cursor_busy_dim_lightness` | `0.66` |
| `cursor_busy_dim_chroma` | `0.1` |
| `cursor_busy_dim_hue` | `235` |
| `cursor_busy_bright_lightness` | `0.86` |
| `cursor_busy_bright_chroma` | `0.1` |
| `cursor_busy_bright_hue` | `235` |
| `cursor_working_lightness` | `0.76` |
| `cursor_working_chroma` | `0.16` |
| `cursor_working_hue` | `62` |
| `cursor_idle_lightness` | `0.5` |
| `cursor_idle_chroma` | `0.15` |
| `cursor_idle_hue` | `262` |
| `cursor_down_lightness` | `0.62` |
| `cursor_down_chroma` | `0.21` |
| `cursor_down_hue` | `27` |
| `cursor_lost_lightness` | `0.42` |
| `cursor_lost_chroma` | `0` |
| `cursor_lost_hue` | `0` |
| `notification_interval_seconds` | `60` |
| `credits_outline_width` | `1` (the out-of-credits and account-switch bubbles' outline, in points; at most 16) |
| `dashboard_retry_seconds` | `10` (how long after a failed load the dashboard tries again; at least 1) |
| `overlay_show_seconds` | `0.12` (the system hotkey's show: how long the overlay zooms and fades in, from nexus's own frame; at most 1; 0 shows it at once) |
| `overlay_hide_seconds` | `0.12` (the system hotkey's hide: how long it zooms and fades out before it leaves the screen; at most 1; 0 hides it at once) |
| `overlay_scale_from` | `0.98` (its size, as a fraction of the screen, as a show starts and a hide ends; from 0.5 to 1) |

## ui_colors

| Field | Shipped default |
|---|---|
| `background` | `"#202020"` |
| `control_hover` | `"#303030"` |
| `control_divider` | `"#373737"` |
| `control_ink` | `"#f3f3f3"` |
| `image_copy_flash` | `"#ffffff"` (the colour of a copied image's flash) |
| `control_muted_ink` | `"#9e9e9e"` |
| `control_faint_ink` | `"#8c8c8c"` |
| `clock_ink` | `"#f3f3f3"` |
| `find_match` | `"#5c4a12"` (the background of each find-bar match) |
| `find_current` | `"#c77a1a"` (the background of the current match) |
| `credits_fill` / `credits_outline` / `credits_ink` | `"#831a18"` / `"#ea3d38"` / `"#ffffff"` (the out-of-credits bubble) |
| `switch_fill` / `switch_outline` / `switch_ink` | `"#1479b0"` / `"#5cb4ef"` / `"#ffffff"` (the account-switch bubble) |
| `table_highlight_ink` | `"#0c0f13"` (the words of a highlighted table cell, on its working-blue chip) |

## ui_keys

| Field | Shipped default |
|---|---|
| `submit` | `"Enter"` |
| `queue` | `"Command+Enter"` |
| `paste` | `"Command+V"` |
| `copy` | `"Command+C"`: in the prompt, a selection holding a quote copies as its Markdown (`> ` lines). On a PC with mac mode off, copy, cut and paste on `Command` are Control's ("Mac mode" below) |
| `cut` | `"Command+X"`: the same, and the quote goes whole |
| `remove_attachment` | `"Backspace"` |
| `confirm` | `"Enter"` |
| `dismiss` | `"Escape"` |
| `previous` | `"ArrowUp"` |
| `next` | `"ArrowDown"` |
| `history_previous` | `"ArrowUp"`: in an AI tab's empty prompt, the newest prompt the person sent in the session the tab shows; while the prompt holds a recalled entry, unedited, the one before it, stopping at the oldest (prompt history, `ui_flags.prompt_history`) |
| `history_next` | `"ArrowDown"`: while browsing the prompt history, the one after, and past the newest the empty prompt |

## ui_flags

| Field | Shipped default |
|---|---|
| `foreground_priority` | `true` |
| `notch_aware` | `true` |
| `image_quote` | `true` (a double-click, or a double tap, on a reply's image quotes the image itself: its original bytes are attached to the draft as a pasted image is, the draft's text and the clipboard untouched; `false`, it does nothing) |
| `image_copy` | `true` (a right press on a reply's image opens the one-row menu Copy Image, and on a touch screen a finger held `image_long_press_ms` on it copies it; `false`, neither) |
| `image_copy_rich` | `true` (a selection across a reply's image copies HTML with the image itself as well as the text; `false`, the text alone, each image's words in its place) |
| `performance_recording` | `true` |
| `notifications` | `true` |
| `notification_sound` | `true` (the system's notification sound with each notification on macOS, Windows and Linux; `false` keeps it quiet) |
| `notification_when_active` | `true` (a banner and sound while nexus is the active app too; off, a notice posted while nexus is active shows no banner and plays no sound, and waits in macOS's notification list, the Linux desktop's history, or behind the Windows notification-area icon) |
| `session_menu_wrap_sessions` | `true` (Up and Down, plain or with Command, wrap round at the top and bottom rows of the open session menu; `false` stops there. Glenn, 2026-12-05: "when I go cmd-up or cmd-down, let's add wrapping around"; before, 2026-12-04: "maybe it should not wrap. yes.") |
| `session_menu_repeats` | `true` (with the session menu open, a held Up or Down keeps stepping on the key's repeat, stopping at the ends; `false` steps once a press. Glenn, 2026-12-04: "repeats don't work in session menu up/down") |
| `session_menu_follows_tab_step` | `true` (with the session menu open, a Command tab key, Command-Left/Right or Command-1/2/3, selects its tab as always and the menu follows: under the tab when it is an AI's, its shown session lit, none on any other tab, for as long as Command stays held; `false` closes the menu on those keys instead. Glenn, 2026-12-04: "holding cmd, if you go left/right, and you already have an ai session menu open, for each AI tab you select, open its session menu too when selected. close when not selected. stick with standard cmd-left/right behavior (all tab groups)"; "when i go cmd-1/2/3, if i have had a session menu up, and have not let go of cmd, and the tab selected is an AI, open its session menu. thx") |
| `archive_clean_session_without_asking` | `true` (Command-W on a session nothing went into, as far as the window can tell: no entry but notices, nothing queued or held, nothing typed in the prompt, archives it at once with the close cue and no question; anything in it and Command-W asks "Archive session?". `false` always asks. Glenn, 2026-12-04: "When is the cmd-w on dirty not going to prompt?" / "on not dirty.") |
| `prompt_history` | `true` (Up and Down in an AI tab's empty prompt step through what the person sent in the session the tab shows, newest first: submitted slash commands (including `/account`), queued prompts and transcript messages in order, a run of one text once; no wrap at either end, and a press that changes nothing plays nothing. Editing the recalled text, deleting it, sending it, moving the caret in a multi-line entry, Escape, or another tab or session ends the browse, and Up and Down move the caret again. A recall starts only from an empty prompt, so it never replaces a draft. A window remembers its commands until it closes. Reopening restores the server's queued prompts and transcript messages. Opening a menu by shortcut and entering a secret in its dedicated dialog add nothing to history. `false`: Up and Down are only the caret's. Glenn, 2026-12-04: "In the prompt window, if the prompt is empty, can you plesae make up/down select through a list (with repeat) of things I have typed", "history is per-AI tab, per-session.") |
| `prompt_history_repeat` | `true` (a held Up or Down steps on the OS's key repeat; `false`, one step per press) |
| `paste_as_quote` | `true` (text pasted or dropped into an AI tab's prompt goes in as a double-click quote does: `> ` lines, a blank line before and after, the caret under it; `false`, as typed) |
| `paste_link_plain` | `true` (a paste or drop that is one link alone on one line, as the transcript finds links, goes in plain at the caret, the whitespace around it left out; a link among words, several lines or several links are quoted. Glenn, 2026-12-05: "When I paste a link, it'd by nice if it weren't quoted...."; `false` quotes it too) |
| `overlay_blur` | `false` |
| `overlay_accessory` | `true` |
| `protect_overlay_focus` | `true` |
| `dashboard_background_updates` | `true` |
| `opaque_history_backdrop` | `true` |
| `mobile_top_dialogs` | `true` |
| `mobile_tap_ends_editing` | `true` |
| `mobile_full_width_replies` | `true`: phones and tablets allow replies, warnings, work lines and the person's messages to use the whole column. Turn this off to use the desktop percentages |
| `mac_mode` | `true`: on Linux and Windows, text fields edit as on a Mac by key position (below); no effect on macOS |

### Mac mode

On Linux and Windows the window's text fields (the prompt, the find bar, a dialog's field, a native tab's text area)
edit as on a Mac, by key position: Alt, just left of space, is the Mac's Command, and the Windows (Super) key left of
it is Option (Glenn, 2026-12-02: "I would like a mode personally (mac mode), where on windows and PC, all editing uses
ALT instead of CTRL", "so it feels the same", "Make it on by default."). It is `ui_flags.mac_mode`, on in the shipped
config; with it off the fields edit as a PC's do, on Control. A person changes it by asking their AI, live at the
next frame: `nexus_ui` set `ui_flags.mac_mode` `false` (and unset `ui_flags.mac_mode` to go back). Setup asks (`docs/setup.md`). It changes nothing on macOS or iPad, and nothing in a
terminal tab, whose Control and Alt are the shell's.

nexus's own chords are on Alt in both modes and come first, exactly as Command's do on macOS, so where a chord is both
nexus's and a Mac editing key, nexus's wins on every platform. "Elsewhere" is a field where no window chord binds
the key (the find bar or a dialog with no tabs open, a native tab's text area). The prompt's copy, cut and paste keys
are `ui_keys` (`copy`, `cut`, `paste`): on `Command` they follow the mode on a PC, Alt's with it and Control's
without (`_ui_keys` in `client/window.star`).

| Keys on a PC keyboard | Mac mode on (Linux, Windows) | Mac mode off | macOS, the reference |
|---|---|---|---|
| Alt+A | select all | nothing | ⌘A select all |
| Alt+C, Alt+X | copy, cut (a quote as its Markdown) | nothing | ⌘C, ⌘X |
| Alt+V | paste: text, images, files | nothing | ⌘V |
| Alt+Z, Alt+Shift+Z | undo, redo | nothing | ⌘Z, ⌘⇧Z |
| Alt+Left/Right | previous or next tab; elsewhere line start or end | previous or next tab | ⌘←/→ previous or next tab |
| Alt+Shift+Left/Right | select to the prompt's start or end; elsewhere to the line's | the same in the prompt | ⌘⇧←/→ the same |
| Alt+Up/Down | the transcript's top or bottom; elsewhere the text's start or end | the transcript's top or bottom | ⌘↑/↓ the same |
| Alt+Backspace, Alt+Delete | clear the prompt and queue; elsewhere delete a character | clear the prompt and queue | ⌘⌫ the same |
| Super+Left/Right (+Shift) | move (select) by word | nothing | ⌥←/→ |
| Super+Backspace, Super+Delete | delete a word | nothing | ⌥⌫ |
| Ctrl+A, C, X, V, Z, Shift+Z | nothing | select all, copy, cut, paste, undo, redo | ⌃: as ⌘ (Prax) |
| Ctrl+Y | nothing | redo | nothing |
| Ctrl+Left/Right, Ctrl+Backspace/Delete | by word | by word | ⌃: by word (Prax) |
| Ctrl+Up/Down | the transcript's top or bottom | the same | ⌃↑/↓ the same |
| Home, End; Ctrl+Home, Ctrl+End | line's start, end; text's start, end | the same | the same |

The Windows key's arrows are the desktop's on Windows (snapping) and on GNOME (tiling), which take them before any
window sees them; Ctrl's arrows step by word in both modes. `src/edit_keys.h` reads each key, and `edit_keys_unit`
checks every row of this table with the setting on and off for Linux and Windows, and macOS unchanged.

## ui_fonts

| Field | Shipped default |
|---|---|
| `ui` | `""` |
| `mono` | `""` |

## ui_scroll

| Field | Shipped default |
|---|---|
| `coast_decay_per_ms` | `0.99` |
| `hold_pixels_per_second` | `2000` |
| `hold_tap_seconds` | `0.08` |
| `spring_omega` | `16` |
| `bump_pixels` | `24` |
| `rubber_band_coefficient` | `0.55` |
| `settle_pixels` | `0.5` |
| `settle_speed` | `10` |
| `coast_max_seconds` | `2` |
| `spring_max_seconds` | `1` |

## ui_text

| Field | Shipped default |
|---|---|
| `sign_in_action` | `"Sign in to {account}"` |
| `sign_in_hint` | `"Press Enter or click to sign in."` |
| `dashboard_unavailable` | `"this build has no dashboard"` |
| `dashboard_failed` | `"Dashboard unavailable"` (the one short line a dashboard that failed to load shows, centred; the address, cause and retry go to the log, and the load is tried again every 10 s until it works) |
| `disconnected_label` | `"Disconnected"`: the card over every dashboard and AI tab while the server is lost (terminal tabs show none) |
| `prompt_failure` | `"Prompt application: {reason}"` |
| `prompt_limit` | `"draft exceeds the prompt limit"` |
| `connect_sign_out` | `"Connect to the nexus server to log out."` |
| `enable_sign_out` | `"Enable the sign_out operation in the client prompt policy to use /logout."` |
| `combined_message_limit` | `"The combined message exceeds 32 KB. Shorten the current line before adding it."` |
| `account_switch_pending` | `"{ai} has no accounts on this server, or a switch is on its way."` |
| `account_title` | `"Account"` |
| `sign_in_title` | `"Sign in"` |
| `sign_out_title` | `"Sign out"` |
| `cancel` | `"Cancel"` |
| `logout_failed` | `"Could not log out. Your account is unchanged."` |
| `session_new_prompt` | `"Let's begin"` (the prompt the window sends by itself to a session Command-N made, first, as if typed and sent: it goes to the AI only, never shown in the window, and names no session; `""` sends nothing) |
| `session_unnamed` | `"new session"` (the name a session has in its AI's session menu until it has one: the person's `/name`, the harness's, or the person's first typed prompt) |
| `no_linked_accounts` | `"No accounts are linked to this AI."` |
| `no_signed_in_account` | `"{ai} has no signed-in account."` |
| `sign_in_another` | `"Sign in to another account…"` |
| `hide_mode_item` | `"Hide mode"`: the account menu's row that toggles hide mode, as Command-H does, checked while it is on |
| `model_item` | `"Model: {model}"`: the account menu's row that opens the model picker, as Command-M does |
| `model_item_unknown` | `"Model"`: that row while the session's model is not known |
| `effort_item` | `"Effort: {effort}"`: the account menu's row that opens the effort picker, as Command-E does |
| `effort_item_unknown` | `"Effort"`: that row while the session's effort is not known |
| `server_title` | `"Server"` |
| `server_description` | `"Your login and the server's name, as user@host."` |
| `server_placeholder` | `"you@your-mac.your-tailnet.ts.net"` |
| `service_required` | `"Connect to a server and configure a service for this tab type."` |
| `renderer_unavailable` | `"The native renderer for this tab is unavailable. Check its registration."` |
| `change_server` | `"Change server"` |
| `open_ai_account` | `"Open an AI's tab to choose its account."` |
| `connect_choose_account` | `"Connect to the nexus server to choose an account."` |
| `cut_prompt` | `"{omitted} of {given} bytes were left out: the prompt holds 32 KB."` |
| `clipboard_file_failed` | `"Could not read {file} from the clipboard."` |
| `clipboard_failed` | `"Could not read the clipboard."` |
| `clipboard_empty` | `"No files could be read from the clipboard."` |
| `clipboard_size` | `"Paste individual files up to 32 MiB each."` |
| `clipboard_image_failed` | `"The clipboard image could not be read within the 32 MiB limit."` |
| `bus_label` | `"message from {sender}"` (the line above a bus message's body) |
| `find_count` | `"{current} of {total}"` |
| `find_count_loading` | `"{current} of {total}, history still loading"` (older entries are still being fetched) |
| `find_none` | `"No matches"` |
| `find_previous` / `find_next` | `"↑"` / `"↓"` (the find bar's buttons) |
| `attachment_more` | `"+{count}"` (stamps beneath the pile's visible ones) |
| `attachment_failed` | `"Attachment failed: {reason}"` |
| `secrets_usage` | `"Use /secrets, /secrets NAME or /secrets set NAME."` |
| `secrets_needs_account` | `"Select a connected AI account to open its vault."` |
| `stop_needs_ai` | `"Select an AI conversation to stop its current turn."` |
| `close_needs_ai` | `"Select an AI conversation connected to its server to close its session."` |
| `restart_unsupported` | `"/restart is not supported here yet: quit nexus and start it again. The server and the AIs keep running either way."` |
| `quit_unsupported` | `"This window cannot quit itself."` |
| `select_usage` | `"Use {command} followed by one account email."` (`{command}`: the command typed) |
| `help_failed` | `"/help: {reason}"` (`{reason}`: why there is no sheet) |
| `help_missing` | `"the client policy gives no help sheet"` |
| `image_more` | `"[More images not shown: one reply shows at most {count}.]"` (`{count}`: the most a reply shows) |
| `image_named` | `"{alt} ({path})"` (an image named with alt text) |
| `image_no_session` | `"[Image not shown: {image}: this tab has no session yet.]"` |
| `image_waiting` | `"[Image {image}: asking the server for it.]"` |
| `image_not_shown` | `"[Image not shown: {image}: {reason}.]"` (`{image}`; `{reason}`: why) |
| `image_undecodable` | `"it did not decode ({status})"` (`{status}`: the decoder's) |
| `image_copy` | `"Copy Image"` (the image menu's one row) |
| `image_clip_text` | `"[Image: {image}]"` (an image in a plain-text copy; `{image}`: its alt and path, as image_named) |
| `image_copy_failed` | `"Could not copy the image {image}: the system refused the clipboard."` (`{image}`: its path) |
| `credits_out` | `"Out of credits"` |
| `credits_resets_at` | `"Resets at {weekday} {day} {month}, {hour12}:{minute} {ampm}"` (`{weekday}`, `{day}`, `{month}`, `{year}`, `{hour12}`, `{hour24}`, `{minute}`, `{ampm}`, with `clock`'s names) |
| `lock_title` | `"nexus is locked"` |
| `lock_title_prompting` | `"nexus is waiting for you"` |
| `lock_prompting` | `"Confirm it is you with {method}."` |
| `lock_again_key` | `"Press Return or click here to unlock with {method}."` |
| `lock_again_tap` | `"Tap to unlock with {method}."` |
| `lock_sleep` | `"Locked when this computer went to sleep. {again}"` |
| `lock_screen_lock` | `"Locked when the screen locked. {again}"` |
| `lock_session_switch` | `"Locked when another user session took the screen. {again}"` |
| `lock_background` | `"Locked when nexus went to the background. {again}"` |
| `lock_idle` | `"Locked after a while without use. {again}"` |
| `lock_detail` | `" ({detail})"` (the system's words, as `{detail}` in the lock lines) |
| `lock_failed` | `"Not unlocked: {method} did not confirm you{detail}. {again}"` (lock lines also take `{method}`, `{again}`, `{retry}`) |
| `lock_cancelled` | `"Not unlocked: the prompt was cancelled{detail}. {again}"` |
| `lock_unavailable` | `"Not unlocked: {method} is not available{detail}. Set it up in the system's settings, then {retry}"` |
| `lock_retry_key` | `"press Return or click here."` |
| `lock_retry_tap` | `"tap here."` |
| `lock_method_macos` | `"Touch ID or your password"` (`{method}` on macOS) |
| `lock_method_windows` | `"Windows Hello"` |
| `lock_method_linux` | `"your desktop's own screen lock"` |
| `lock_method_ios_face_id` | `"Face ID or your passcode"` (`{method}` on an iPhone or iPad with Face ID) |
| `lock_method_ios_touch_id` | `"Touch ID or your passcode"` (with Touch ID) |
| `lock_method_ios_passcode` | `"your passcode"` (with neither) |
| `sign_in_locked` | `"Unlock nexus to sign in."` |
| `sign_in_other_tab` | `"Continue this sign-in in the tab that started it."` |
| `sign_in_other_window` | `"This sign-in is open in another nexus window."` |
| `sign_in_opening` | `"Opening the sign-in page…"` |
| `sign_in_bad_address` | `"The sign-in address failed validation."` |
| `sign_in_server_machine` | `"Open nexus on the server machine to sign in."` |
| `sign_in_callback_gone` | `"The sign-in callback is no longer waiting. Retry when this attempt ends."` |
| `sign_in_code_name` | `"sign-in code"` |
| `sign_in_code_hint` | `"Paste the code here"` |
| `vault_title` | `"Secrets"` |
| `vault_enter_value` | `"Enter the value, then press Return to save."` |
| `vault_save_failed` | `"Could not save. Press Return to retry."` |
| `vault_unavailable` | `"The vault is unavailable. Close and try again."` |
| `vault_failed` | `"The vault request failed."` |
| `vault_empty` | `"No stored secrets. Use /secrets set NAME to add one."` |

A paste of 4 KiB of text or more, a clipboard image, a clipboard file, and a
file dropped on the window each become an attachment: a stamp in one row above the prompt, in paste order, on the
prompt's left edge, `footer_padding` from the output card above, from the prompt below and from each other (up to
`attachment_stamp_stack` show, `attachment_more` counts the rest). An image is a postage-stamp thumbnail that is its own
bubble, its corners rounded to `transcript_style.radius` (at most a quarter of the stamp), with nothing around it; any other file is an abstract document glyph; one still loading is a
dotted glyph, drawn at once while its bytes are read, converted and checked off the frame thread; a failed one is a
warning glyph, with `attachment_failed` (`{reason}` what went wrong) in a line under the row. No name and no size is
shown. The draft below is never
touched, so typing goes on during a load. Enter and Command-Enter send the ready attachments, each as a line naming its
path in the AI's `incoming/` ahead of the text; a loading one is not sent and stays above the now-empty prompt for the
next message, as does a failed one until removed. A click on a stamp does nothing; the clear-prompt key
(`clear_draft_keys`, Command-Delete) removes every one of them with the draft, and `ui_keys.remove_attachment` with
the caret at the start of the prompt and nothing selected removes the newest. Nothing is attached while the window is
locked: the lock cancels every load in flight (`models/PromptAttachments.tla`).

## The help sheet

`/help` opens a popup card in the window's middle (no key opens it, and there is no `help_keys` setting any more;
Glenn, 2026-12-05: "I don't believe the help hotkey works. or at least, I can't get it to work. I don't think we need a
hotkey for help anyway so please remove it."); only Escape closes it, the draft untouched. While it is open it
is fully modal: no other key or click (a click outside the card) does anything but scroll it, and the
whole window behind it, the tab strip included, is darkened by `help.dim` (Glenn, 2026-12-02: "fully model. nothing
until you esc.", "so greys out everything, even tabs"). It shows
the slash commands and the keys in groups, made from the live command table and key bindings
(`policy/rules/client/window.star`, `_help_sheet`). It lays itself out for the window: as many columns as fit, measured
from each group's widest key and description, its groups flowing down them in order, one column below that, the type
scaled with the window; a resize lays it out again at once. The card is as wide and tall as what it holds, the margin
inside it and the same again around it; it scrolls inside when it does not fit.

Everything it shows is config under `help`, read the next time it opens, with no rebuild:

| Key | Default | What it sets |
|---|---|---|
| `help.groups` | `_HELP_GROUPS` | The groups, in order: `{"title": ..., "items": [row ids], "section": id}` (`section` optional: the first section). A row id is a command (`/clear`) or a key row (`send_now`, `stop`, `find_open`, ...), and a group may mix them. Rows no group names show in a last group, `more_title`. |
| `help.sections` | one, untitled | Each section's `id` and `title`, in order; a section with an empty title draws no heading. |
| `help.dim` | `0.5` | How dark the window goes behind the popup, 0 (none) to 1 (black). |
| `help.banner` | `false` | The nexus banner (`docs/nexus-banner.png`, carried in the program) at the top in place of the title; `false` shows the title text. |
| `help.title`, `help.intro`, `help.close_text`, `help.more_title` | | The words. An empty intro is made from the send key. |
| `help.version_format` | `"nexus v{version}"` | The running version, one line in the card's bottom right in the text colour; `{version}` is the program's (`1.0.3`). `""` shows none. |
| `help.layout` | `_HELP_LAYOUT` | Type sizes at a reference window, weights, gaps in ems, `margin`, `column_gap`, `key_gap`, `max_columns`, and `min_scale`/`max_scale`: these set the breakpoints. The banner's: `banner_max_height` (a share of the window's height, 0.2), `banner_min_height` (ems kept before a narrow window shrinks it: it crops from the right first), `banner_word_left`/`banner_word_right` (where the word is across the image), `banner_keep`, the four `banner_fade_*` and `banner_gap`. |
| `help.colors` | `_HELP_COLORS` | `"oklch(L C H)"` or `"#rrggbb"`: background, title, intro, section, heading, key, key_fill, text, rule. |
| `help.key_names` | | How a key is drawn, over the platform's table: `_HELP_KEY_NAMES` on macOS and iPad (`{"Command": "⌘", "Enter": "return", ...}`), `_HELP_KEY_NAMES_PC` on Linux and Windows (`{"Command": "Alt", "Enter": "Enter", ...}`). |

What the sheet lists, and how it names keys:

- **What a person uses.** Slash commands and keys are for using nexus; configuring it is done by talking with your AI
  (Glenn, 2026-12-02: "I want to make the way we configure nexus to be TALKING WITH YOUR AI", "using nexus via slash
  and hotkeys is great", "but we don't configure it that way, TALKING WITH YOUR AI is the UI"; "Secrets are handled by
  talking with you. That's configuration." "Same with fleet."). `/secrets` works when typed and is not
  listed (`_UNLISTED_COMMANDS`). A secret is still entered only in the vault's own field, never in the chat. One row a
  command, its argument shown: `/model <model> <effort>` (the effort optional: `/model fable high` or `/model fable`;
  Glenn, 2026-12-02: "since that will be common path"), `/account <email>` (Glenn, 2026-12-04: change "/switch" to "/account", "which is a much better name"; it was
  `/select`; its row reads "Switch account", and after the switch the AI is sent "Switched to another account. Please
  continue" by itself: docs/accounts.md). The retired `/select`, `/switch` and `/login` commands direct the person to `/account`. `/restart`, `/close` and `/quit` work typed and are
  left off; `/help` is listed in Essentials, the one way to open the sheet since its key went on 2026-12-05 (Glenn, 2026-12-02: "like closing session, quit window -- these are just ESC"); the one row that closes
  anything is ⌘W "Close terminal", with the terminal's rows (Glenn: "there is no close tab!", "only the fucking
  terminal", "cmd-w").
- **Seven groups in one section, no section heading** (Glenn, 2026-12-02: "OK so maybe essentials are just window
  things then. hotkey and ESC and show help.", "So maybe \"Prompt\" and \"AI\" is better.", "Yeah the balance is
  challenging"). Essentials: `` ⌘` `` show or hide nexus, esc, `/help` show help (no help key since 2026-12-05). AI: ⌘M, ⌘E, ⌘ esc
  stop, ⌘H hide or show
  AI chatter, ↑↓ switch account while it is bound. Sound: `/quiet`, `/loud`. Prompt: return, ⌘ return, ⇧ return,
  ⌘ delete, double-click quotes a paragraph in the prompt, click-drag selects text (across paragraphs; ⌘C copies it).
  Tabs. Conversation and Model and account (the slash commands). In that order they flow into three columns of nearly
  one height at the default size (`max_columns` 3): Essentials, AI and Sound; Prompt and Tabs; Conversation and Model
  and account. Each group lines its rows up on its own key column, so one long key widens only its group. The output
  selection keys (`output_selection_keys`) and `copy_message_keys` stay bound and are left off (`help.unlisted`).
- **Keys as the keyboard prints them** (Glenn, 2026-12-02: "When you are on a mac, you should show keys as on a mac.",
  "or on mac, shift-return :)", "again cmd-delete", "i have to whatever that key is on the left on my mac keyboard
  mate"). On a Mac a modifier is its key's symbol (⌘ ⇧ ⌥ ⌃) and any other key the word on its keycap: `⌘ return`,
  `⇧ return`, `⌘ delete`, `⌘ esc`; never a menu glyph (↩ ⌫ ⌦ ⎋ ⇥). A Mac's delete key is Backspace and forward
  delete has no key of its own, so a row bound to both shows one `delete`. A key with no name in the table shows its
  own name (`F5`, `Insert`), never a blank. The intro says which keys send in this mode (`⌘ return sends, return
  holds.` with `hold_on_enter`; `return sends.` without).
  On Linux and Windows the sheet names keys as a PC keyboard prints them (Glenn, 2026-12-02: "Make sure the windows
  help and linux help are translated to the actual typical PC keyboards, not mac."): words joined by "+", never a Mac
  symbol, with Command as Alt and Option as Super by key position (`src/style.h`): `` Alt+` `` show or hide nexus, `Esc`,
  `Alt+Shift+/` show help (the key with "?" on it), `Alt+Esc` stop, `Enter` and `Alt+Enter`, `Shift+Enter`,
  `Alt+Backspace` and `Alt+Del` clear the prompt, `Alt+1 … Alt+0`, `Alt+Shift+PgUp`. The text area's word keys are
  `Ctrl+←`, `Ctrl+→`, `Ctrl+Backspace` and `Ctrl+Del` there (Alt's arrows and Backspace are the window's), and the
  Mac's Command-Q row is not shown (nothing binds Alt+Q). The window names its platform in the help and window
  events' state (`platform`: `macos`, `ios`, `linux`, `windows`; `src/style.h` `kKeyboardPlatform`), and the limit
  card's buttons name their keys the same way. macOS and iPad read exactly as above.
- **Made from what is bound.** Every key row reads the same config the window binds from: `ui_keys`, `overlay_hotkey`
  (its code shown as the key it types: `KeyK` reads `K`), `window_keys`, and the maps above. A row with no key bound
  is not shown. Every command row comes from the command table (`_COMMANDS` and `_COMMAND_HELP`); a command taken out
  of the table leaves the sheet with it, and one added with no line shows bare, which the help test refuses.
- **Every character draws.** `help_overlay_unit` (`everyCharacterDraws`) sets every string the sheet holds, in both
  send modes and with every key a person may bind, in the fonts the window uses, and fails on a character with no glyph
  or one that only a colour emoji face draws.

`window_keys` is the window's own keys on every tab, by action (the whole map; default below). Actions: `tab_1` to
`tab_10`, `zoom_in`, `zoom_out`, `open_terminal`, `new_session` (a new session with the AI in front),
`previous_session` and `next_session` (open the AI's session menu under its tab with the light one step from the shown session, the previous or the next, then move the light up or down a row, wrapping at the ends unless `ui_flags.session_menu_wrap_sessions` is off; Enter shows the lit session, Escape closes it with no change), `close_tab` (closes the front tab where its group can be closed: a
terminal, or a tab type that declares `close`; nothing on the dashboard or an AI's tab), `reopen_terminal` (the newest
terminal `close_tab` closed comes back in its place, its shell as it was, while `terminal_undo_close_seconds` have not
passed: 600 by default, `0` ends a closed terminal's shell at once; at most `terminal_undo_close_kept` are kept, 16 by
default, a close past it ending the oldest; on the desktop only, a server terminal closing at once),
`archived_sessions` (on an AI's tab: the modal of its archived sessions, to load one), `stop`.

```
{"Command+1": "tab_1", ..., "Command+0": "tab_10", "Command+=": "zoom_in", "Command+Shift++": "zoom_in",
 "Command+-": "zoom_out", "Command+T": "open_terminal", "Command+Shift+T": "reopen_terminal", "Command+N": "new_session",
 "Command+ArrowUp": "previous_session", "Command+ArrowDown": "next_session", "Command+W": "close_tab",
 "Command+L": "archived_sessions", "Command+Escape": "stop"}
```

Not configurable today, and listed as fixed: the prompt's own editing keys (Shift-Return for a new line, Option-arrows,
Option-delete, Up and Down, Command-C/X/V: Prax's text editing), Tab completing a model, effort or email,
double-click to quote, and Command-Q (macOS's own Quit, which nexus turns into hide). Slash commands are renamed,
added or taken out by editing the rules (`_COMMANDS`, `_COMMAND_HELP` in `policy/rules/client/window.star`), not by a
setting; `command_help` adds or rewords a line.

For example, to put the find keys first:

```
nexus_ui {"action": "set", "key": "help.groups", "value": "[{\"title\":\"Find\",\"items\":[\"find_open\",\"find_next\",\"find_previous\"]}]", "who": "<person>"}
```

`help.groups` replaces the whole list: the rows of groups not named fall into the last group, `More`. The shipped
list to start from is `_HELP_GROUPS` in `policy/rules/client/window.star`; `nexus_ui` undo puts the last one back.

## Reading the transcript

These keys are client policy (`policy/rules/client/window.star`, defaults in `policy/rules/config.json`); `/help`
leaves them off (above). Every one uses Command, as the overlay's keys do.

| Config | Shipped keys | What it does |
|---|---|---|
| `output_selection_keys` | `Shift+ArrowUp` / `Shift+ArrowDown` / `Escape` / `Enter` | With an AI output selection: extend, dismiss, and `quote`: the selection goes into the prompt at its caret as a Markdown quote (`> ` lines) followed by two line feeds, the prompt takes the focus with the caret after it, and nothing is sent. A double-click no longer makes this selection: it quotes the double-clicked paragraph straight to the end of the draft the same way (Glenn, 2026-11-29; AGENTS.md, AI tabs). The prompt shows each quote rendered, its lines muted beside a bar in the quote box's ink and width (`quote_style`), and treats it as one unit: Backspace or Delete beside it removes all of it, the arrows step over it, a selection holds it whole or not at all, and a copy or cut of it is its Markdown (`ui_keys` `copy`, `cut`); what is sent is the Markdown. Every message in the transcript, the person's and the AI's, draws a quote the same way as the prompt: the bar and the muted lines, with no box, fill or outline (Glenn, 2026-11-30). |
| `copy_message_keys` | `Command+Shift+C` | Copies the message holding the output selection, or the newest reply, as its Markdown source (a bus message's body without its sender line). |
| `find_keys` | `Command+F` (`open`), `Command+G` (`next`), `Command+Shift+G` (`previous`) | Opens the find bar over this tab's transcript and focuses its field; the stepping keys are taken only while it is open. |
| `find_bar_keys` | `Enter` (`next`), `Shift+Enter` (`previous`), `Escape` (`close`) | While the find bar is open. |

How the keys fit with the others: plain `ArrowUp`/`ArrowDown` are the prompt's and switch no account (below).
`Command`+`ArrowUp`/`ArrowDown` scroll to the transcript's top and bottom. `Shift`+arrows stay the output selection's. A focused selection's `Enter` (quote) is bound after `/account`'s, so it wins while a selection is
focused; `Command+Enter` stays `/account`'s. While the find bar is open its `Enter`, `Shift+Enter` and `Escape` are bound
last: Enter steps instead of holding or sending, and Escape closes the bar before it would hide the overlay. Terminal and
dashboard tabs bind none of these.

**Keys for the previous and next account.** None by default (Glenn, 2026-12-02: "I want to remove the fast up/down switching. It's too easy for a casual user to accidentally do it, unintended."; and "we cant use cmd-up/down because that top/bottom of output window"). Switching is `/account <email>` and the picker. A person who wants keys for it binds them in their layer, a chord to `-1` (previous) or `1` (next):

```
nexus_ui {"action": "set", "key": "account_switch_keys", "value": "{\"Control+Alt+ArrowUp\": -1, \"Control+Alt+ArrowDown\": 1}", "who": "<person>"}
```

They switch the conversation to the previous or next signed-in account, wrapping, on an empty prompt only: while the
draft holds any text they are not bound, whatever has the focus, so a key that edits text never switches. Pick chords
nothing else uses: a chord bound here takes the place of its other binding on an AI tab (`Command+Option+ArrowUp` would no longer
scroll to the top). `/help` lists them under "Model and account" once bound. `nexus_ui` unset `account_switch_keys` removes them.

**Bus messages.** A bus (AI-to-AI) message always shows whole in the conversation (Glenn, 2026-11-29: "I would like AI
messages sent between them just to show up in full. I don't want to see the expandable summary OK?"), under one short
line, `ui_text.bus_label` ("message from nexus/stella"), both in `transcript_style.bus_ink` (blue). Nothing folds or
expands. The AI receives the message exactly as before; only the display is this. In stock hide mode
(`transcript_style.hide_mode.peer_talk` `"show"`), bus messages and tool calls in a turn another AI opened are hidden by
`hide_mode.kinds` while the AI's own prose replies stay visible; with `peer_talk` `"fold"`, a peer turn shows nothing at
all, no line and no space, except an ending question; with hide mode off, each bus message in it is whole as above
(docs/peer-talk.md; docs/policy.md "Hide mode").

**Copying.** There are no copy buttons (Glenn, 2026-11-29: "I don't like this new "copy" feature with a button to click.
please remove it."). Select text and press Command+C; Command+C on a selected code block copies its lines without the
fence, and `copy_message_keys` (shipped Command+Shift+C) copies the selected message, or the newest reply, as Markdown.

**Finding in the transcript.** The find bar stands above the transcript of the tab it was opened on and closes when
another tab shows. It searches what the window holds, which is the whole transcript: the link fetches every entry older
than the server's tail in pages until it has them all (`link/client_port.h` `requestHistory`), so no server-side search
is needed; while that fetch is still running the count says so (`find_count_loading`) and grows as history arrives.
ASCII letters match either case. A new query starts on the newest match; next is newer, previous older, both wrap. The
current match keeps its place when entries arrive at either end (`models/FindCursor.tla`). Hidden notices and tool
lines are not searched.
| `show_details` | `"Details"` |
| `hide_details` | `"Hide details"` |
| `notification_question_title` | `"{ai} has a question"` |
| `notification_finished_title` | `"{ai} finished"` |
| `notification_failed_title` | `"{ai} needs you"` |
| `notification_question_body` | `"{ai} asked you something."` |
| `notification_finished_body` | `"{ai} finished a long turn."` |
| `notification_failed_body` | `"{ai} ran into a problem."` |

## Attention: notifications

The server decides which sessions want the person (`src/sync/attention.h`, `models/Attention.tla`): one whose turn ended
with a question to the person, a long turn finished (the server policy's `attention.long_turn_seconds`, 120 by default,
0 for never) or whose AI hit an error, while no window views it. Nothing marks the tab: there is no dot beside an AI's
name (Glenn, 2026-11-29: "I don't like the dot near an AIs name when they have something to say or need attention." and
"I don't need it."). Viewing the tab (it is selected in a shown window that has the keyboard) clears the mark on every
window, which withdraws its notification.

On macOS, Windows and Linux a "needs you" mark also posts a system notification when the window is hidden, lacks the
keyboard, or shows another tab; clicking it shows nexus on that AI's tab, showing the session the notice is about (an
AI with several sessions: its tab switches to that one), and reading that session anywhere withdraws it. On Windows it
is a balloon on a nexus icon in the notification area, which Windows shows as a toast: a build from source has no
installer to register the AppUserModelID a WinRT toast needs. The balloon shows the latest notice; the icon stands while
any AI's notice is outstanding, and clicking it shows the newest one's tab (`src/notice_tray.h`,
`models/NoticeTray.tla`). On Linux it is the desktop's notification service (org.freedesktop.Notifications),
reached over the session bus. `ui_flags.notifications`
turns them off; the top-level `notification_quiet_ais` (a list of AI names) turns them off per AI; each AI gets at most one
in `ui_style.notification_interval_seconds`. The title is `ui_text.notification_<reason>_title` and the body the AI's
own last line (its question, or the error's plain sentence), or `notification_<reason>_body` when it has none; reasons
are `question`, `finished` and `failed`, and `{ai}` is the AI's name.

A driver's failure is not shown in the transcript (Glenn, 2026-11-29: "if the session is broken, just make the cursor
red. the end."): the server logs it with its cause, and the AI's state cursor is red (`cursor_down_*`) until a turn is
answered with no error. Only an answer to something the person just asked (an unknown model, effort or setting, a
conversation that starts fresh) is still one plain sentence (the server policy's `driver_messages`, `docs/policy.md`),
with `ui_text.show_details` under it; clicking it shows the technical text, and `hide_details` hides it.


## Rolling performance capture

`ui_flags.performance_recording` is on by default. Every rendered frame contributes numeric wall/monotonic timestamps,
sequence number, input delay, inter-frame gap and swap/build/draw/presentation timings. No prompt, reply, path from
conversation content, account or credential is recorded. Batches are buffered for at most two seconds of rendered
frames and handed to the existing background store writer. There is no file I/O in the frame callback.

`<client-home>/performance.jsonl` and `performance.jsonl.previous` retain two files of at most 8 MiB each. Sequence
gaps identify batches coalesced under extreme storage pressure; the UI never waits for the disk. A sequence reset
marks a new client run. The last partial batch is flushed on normal shutdown. Read these files when a stutter is
reported to inspect the preceding frames, rather than starting a profiler after it has passed. The native limits
bound diagnostic memory/disk usage. Set the flag to false to stop collecting; existing recordings remain available.

User messages, including held, queued and sending messages, are right aligned and at most half the conversation width on a desktop or laptop (Glenn, 2026-12-03: "max for human bubble is 50% on desktop/laptop."). `ui_style.person_bubble_max_percent` controls this independently of tool and information bubbles. A user message whose paragraphs wrap is balanced over all its lines at once, as CSS's `text-wrap: balance`: its bubble takes the one width that balances all its lines best, however many lines that takes, so each paragraph that wraps comes out as near-equal lines rather than full lines and a short last one. A quote's lines take part like any other: each paragraph is measured as the bubble draws it, a quote's in its face and in the room its bar and gap leave, so a quote wraps to near-equal lines with the rest of the bubble. This applies whenever some paragraph wraps, however long: a paragraph of five lines or more keeps the widest width whose last line is at least three fifths of the bubble, so a long message is never drawn in further than it needs to end well and never ends in one word alone. It is worked out afresh for the text a bubble shows, so prompts merged by taking the queue are balanced as one; a message with a picture, a code block or a table, or a word wider than the bubble keeps the width above. AI replies use `transcript_style.reply_width` (two thirds) from the left. On phones and tablets both limits collapse by default: the person's messages and the AI's replies take the conversation's whole width (`ui_flags.mobile_full_width_replies`).

The overlay hides when you switch to another app. This is not a setting (Glenn, 2026-12-02: "i would settle for just
hide"); an older config's `ui_flags.hide_on_blur` is ignored. The OS's app switcher hides it at once, on the switch:
Command-Tab on macOS (on the press, while the switcher is up), Alt-Tab and Win-Tab on Windows, Alt-Tab and Super-Tab on
Linux; the keyboard goes where the switcher sends it (`OverlayRules::switchedAway`, `models/Overlay.tla` `Switch`).

On macOS a launcher opening over the overlay hides it the same way (Glenn, 2026-12-03: "whenever I launch quicksilver
via control-space, can you please hide the nexus window."). The launchers are the top-level `hide_when_apps_open`, a
list of bundle ids compared without case (stock `["com.blacktree.Quicksilver"]`; an empty list turns it off), so another
launcher is added in the profile with no change of code. Quicksilver's Control-Space interface is a non-activating
panel: it takes the keyboard without activating Quicksilver, so macOS reports no app activation. nexus sees its overlay
lose the keyboard and, at that moment, a window of a listed app on screen that was not there when the overlay took
the keyboard (its menu bar status item aside): that is the launcher opening. The windows' owners come from the window
list (`CGWindowListCopyWindowInfo`, owner and layer only), which asks no permission: no Accessibility, Input
Monitoring or Screen Recording prompt, and nexus registers or intercepts no key of the launcher's. The hide is the
hotkey's, and the keyboard stays with the launcher, so the next Command-backtick shows the overlay as it was, its tab
and drafts kept (`OverlayRules::switchedAway`, `LauncherWatch` in `src/overlay.h`, `watchLaunchers` in
`src/platform.h`). A launcher inside nexus is to replace Quicksilver (`docs/roadmap.sexp` `launcher-in-nexus`).

`ui_flags.protect_overlay_focus` protects an open desktop overlay against unsolicited focus changes. macOS attempts
keyboard recovery before the overlay would hide for the loss; the app switcher, clicks outside the overlay,
sleep/session switching and requested browser/sign-in handoffs yield normally. Recovery uses public AppKit APIs and the
OS can refuse it. Windows uses `LockSetForegroundWindow` while foreground; explicit Alt switching and clicks retain the
OS escape behavior. Protection never opens a hidden overlay. Turn it off to hide at once on any loss of the keyboard.
On macOS, dismissing the overlay while it has the keyboard (Escape, Command-Q, the hotkey) activates again the app
that was frontmost when it showed, so its key window takes typing at once; a hide after Command-Tab or a click on
another app, and a browser/sign-in handoff, leave the keyboard where it went. This is not a flag.
Linux currently builds the server and window libraries, but has no runnable graphical client backend in this checkout;
iOS focus belongs to UIKit. No focus-lock capability is claimed for those platforms.

Dashboard stays up to date on its worker while another tab is selected and while the overlay is hidden, including
on battery. Selecting it or showing the overlay renders the latest locally available page before revealing it;
neither action reloads the document or waits for a network reply. Pending requests leave the last received data
usable, and new replies paint when they arrive. `dashboard_background_updates: false` suspends hidden page tasks.
The dashboard page owns its polling cadence; no additional poll is triggered by selection. Hidden updates do not
request window frames. Security lock screens retain their protected reveal.

A key a person binds with `reload_dashboard_keys` in the client's config reloads a dashboard tab's page, as a
browser's reload does. None is bound by default (Glenn, 2026-12-02: "Remove the \"reload this dashboard' it's not
really necessary."): a page that failed to load tries again on its own every 10 seconds; bound, `/help` lists it. The board navigates to its address again, so the
document and every script and sheet it loads (index.html, app.js) are fetched from the server afresh: the board keeps
no HTTP cache, and a new document starts with no modules, so a new build of the page shows. Its local storage (folds,
the scroll) is kept. The page on screen stays until the new one has loaded and settled, then the new one replaces it in
one frame, with nothing blank in between and nothing else in the window redrawn; a new page that has not settled after
5 seconds shows as far as it has come, and one that fails to load says so as any failed load does. The key is bound on
dashboard tabs only: on an AI's tab or a terminal it does nothing. A dashboard that should pick up a new build by
itself does it in its own page: nova-sprint's app.js reloads when the `build` of `/api/sprint` changes
(`tests/window/test_board.cpp` aNewBuildReloadsWithThePrelude), so the window adds no watcher of its own.
`opaque_history_backdrop` covers the complete history scroll viewport, including its top inset, so the underlying
window's title-bar buttons do not show through. The outer margins retain the configured overlay transparency.
The clock uses 28-point regular text, matching the tab size. Command–Up/Down selects the previous or next session. Plain Up/Down moves the caret in a draft. With an empty AI prompt, Up recalls this session’s history and Down steps back toward the empty prompt. Shift–Enter inserts a newline. Control–Up/Down scrolls the transcript to the top or bottom.

`prompt_selection_shortcuts` maps chords to `start` or `end`, extending the current prompt selection with its anchor preserved. The shipped bindings are Command–Shift–Left/Right. `tab_reorder` defaults to Command–Shift–PageUp/PageDown.

The shipped outer canvas below the opaque black header is `#0c0f13` at 100% opacity. `opaque_history_backdrop` is disabled so history margins use that same transparency. The prompt fill is `#272728`; the conversation-panel fill is `#15171b`. They remain independently configurable.

Shell-command and per-tool text colors default independently to `#86c5ff`, the scanner's bright blue without HDR gain.

When the conversation fits, the output panel has rounded corners and the gap below the tab divider matches the gap above the prompt (`ui_style.footer_padding`). When the conversation overflows, the panel meets the divider with square top corners. The bottom corners stay rounded. Set `ui_colors.output_border` (default `#282a2e`) and `ui_style.output_border_width` (default one logical point) to customize it. A width of zero hides the border.
