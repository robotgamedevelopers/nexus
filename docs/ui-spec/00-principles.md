# 00. Principles of the nexus window

Line numbers: v1.0.19 (tag v1.0.19, commit 8ed00239), unless a line names `origin/main`. "AGENTS.md:N" means line N of
AGENTS.md at v1.0.19; "AGENTS.md@main:N" means line N of AGENTS.md on origin/main (faa9628c).

## 1. Purpose

The goal, in the owner's words (Glenn, 2026-12-05): "The goal for nexus to be a starting point for people to customize
their own UI and workflow exactly how they like it."

This specification describes vanilla nexus: the window as it ships, with the repository's defaults
(`policy/rules/config.json`, `policy/rules/client.star`, `policy/rules/client/window.star`,
`policy/rules/client/accounts.star`, and C++ only where nothing else gives a value). It is the contract for nexus's own
defaults, so that a person could rebuild the window from it and then change it. A fork, or a person's own
customization, may change any of it. Nothing in this spec is a rule that a customization has to keep. The spec is also
a map: every value says where a person changes it ("configurable: <key>"), or that they cannot yet ("not yet
configurable", with the C++ line). The "Not yet configurable" lists at the end of each file are the work that remains
before every part of the window is the person's to change. Workflow counts as much as look: keys, queues,
notifications, sessions and sounds are all part of what a person shapes.

### How to read this spec

- Words. "The window" is the nexus client: the overlay a person shows with the hotkey. "The server" is
  `nexus-server`, which runs the AIs. "Policy" is the Starlark and JSON under `policy/rules/` that the window runs.
  "A person's layer" is their own customization over the shipped policy (`~/.nexus/client/ui-layer.json`; this spec
  never reads one). "The owner" is the person who rules on how vanilla nexus behaves; his rulings are quoted with
  their dates, and the newest ruling on a point is the one stated.
- Prose first. Each section says what a thing is, why it exists, what the person sees, hears and does, and which keys
  reach it. Exact values follow in key tables: `| key | value | source | configurable |`.
- Each value is written once in the whole spec, in the file that owns it (the map below). Other files name the key
  only. This file owns no values: it names keys and says what they mean.
- "configurable: <key>" means a person (or their AI) changes it in the client config or Starlark, live. "not yet
  configurable (C++ at file:line)" means the value is fixed in code today.
- Live means v1.0.19, installed on the owner's machine on 2026-12-04 at 21:24 ET. Where origin/main has merged a
  change to something described, a "Merged, not yet live:" note follows it, with the pull request. A change to client
  Starlark or config alone after v1.0.19 may already be live by the window's hot reload; this cannot be told from
  outside, and the note says so.
- Each file ends with "Disagreements" (live code against the owner's newest ruling, or two copies of one value that
  differ), "Merged, not yet live", "Not yet configurable" and "Undetermined" (what the code does not say, and where
  it was looked for).

The files, by what each owns:

| File | Owns |
|---|---|
| 00-principles.md | purpose, the principles of the whole window, why Starlark, the customizability principles, the AI vs human colour scheme (keys and meanings only) |
| 01-customizing.md | how an AI customizes nexus: tools, layers, validation, refusal, undo, what is locked, examples |
| 02-words-a.md, 02-words-b.md | every `ui_text.*` value and every other sentence a person can read |
| 03-chrome-roles-glyphs-a.md, -b.md | `ui_fonts`, text roles, `ui_colors`, `ui_palette`, `ui_style` layout keys not owned below, the overlay window and its opacity, the tab strip (`tab_style`, `tab_labels`), the clock, glyphs and icons, `style.h` |
| 04-transcript.md | the transcript column: the AI's bubbles and others' messages after sending, Markdown, `quote_style`, data cards (`/usage`, `/info`), hide mode, find matching, lone lines |
| 05-prompt-entry.md | the prompt field, caret, Markdown as typed, growth, paste and images, the sending, queued, held, sent and refused bubbles, the queue, steering, every key in the prompt (including the LOCKED prompting and sending table), `prompt_style.*` |
| 06-knight-rider-bar.md | the scanner and the state cursor: every state, sweep, glow, decay, nudge, pips; `transcript_style.scanner_*`, `ui_style` `cursor_*`, glow and scanner keys |
| 07-cards-menus-bars-a.md (cards, modals, help sheet), 07-cards-menus-bars-b.md (menus, pickers, bars) | every modal, card, dialog, menu, picker and bar, and the keys inside each; `message_card.*`, `account_menu.*`, the help sheet, the find bar, the session menu |
| 08-indicators-motion-scroll.md | other indicators, the overlay's show and hide motion, `ui_scroll`, finger scroll, tap slop, reveal |
| 09-sound.md | every `sounds.*` slot, synthesis, playback per platform, which event plays which cue |
| 10-keys-behaviour-a.md (keys, focus, dismissal), 10-keys-behaviour-b.md (commands, limits, notifications, launch) | global keys and keys on surfaces not owned above, focus and dismissal, client commands, limits, notifications, launch and overlay behaviour, `ui_flags` and `ui_keys` not owned elsewhere |

## 2. Principles

These rules hold across the whole window. Each is stated plainly, with the owner's dated words (newest ruling first
where several exist), one place in the v1.0.19 code where it shows, and how to check it. Where the live code does not
follow the newest ruling, the principle says so, and the item is repeated under Disagreements.

### 2.1 Input reacts in the same frame and never waits

What the person does shows and sounds at once, on the input event, before any work it starts and never after a round
trip to the server. No input path waits on a disk, a decode, a socket or the server. The window draws at the
display's refresh rate (120 Hz on ProMotion) and each frame's main-thread work fits in that frame's time (8.3 ms at
120 Hz); anything that waits runs off the frame thread.

- Owner, 2026-12-02 (AGENTS.md:169, the LOCKED "Prompts and sending" rule 3): "it should immediately correspond (as
  with all sound effects) to the input event" / "play it *first*" / "everything driven by the user from input, must
  have immediate change (visuals, sounds...)" and "the only thing more painful, is a blocking where inputs can't be
  applied. eg. like the image load."
- Owner, 2026-12-04, of Command-N and Command-W (AGENTS.md@main:362, :365): "When i go cmd-N, the new session should be
  INSTANT", "no RTT, no delay", "no wait for ready." and "user input cmd-w must have instant feedback."
- Owner, 2026-11-14 (AGENTS.md:267): a hitch is a bug, fixed by moving the wait off the frame thread, never by
  loosening the budget.
- Owner, 2026-11-29 (AGENTS.md:268): "it should load in background, and i should be able to type past it".

Typed text and a sent prompt show at once: a prompt sent shows the AI at work (the cursor and the scanner) from the
press, ahead of the server (AGENTS.md:196; `FrameHost::cursorShown`, src/frame_host.cpp:1044). Sounds play on the
press: the hold sound when Enter holds a draft (src/view.cpp:5885), the send sound (src/view.cpp:5897), the nudge
(src/view.cpp:5782). Plain typing runs no Starlark at all (`draft_commands_only`, window.star:948; owner, 2026-12-02:
"every effect and sound should be triggered *immediately*", docs/policy.md:242).

A prompt typed before its session exists is held and goes once the session is there. In v1.0.19 this holds for a
session the server is starting (the server keeps the prompt), but not for Command-N: see the next paragraph.

How to check: `window_frame_budget` (tests/window/test_frames.cpp) fails any frame over budget; `window_input --nudge`
checks each sound on its press; `pressed_look_walk` binds `FrameHost::cursorShown` to models/PressedLook.tla. By hand:
press Enter on a draft with the server stopped; the held bubble and the hold sound come in the same frame.

Live code differs: in v1.0.19 Command-N sends a create and the tab shows the new session only when the server's state
holds it (src/frame_host.cpp:1919-1934, "the tab shows the new one as soon as a state holds it"), and a second press
while it waits prints "A new session with <AI> is being made." (src/sync/tab_sessions.cpp:19).

Merged, not yet live: #996 (2026-12-05) shows the new session's page in the frame of the press, with no line and no
wait for the server or the driver (`Mirror::awaitNewShown`, `FrameHost::sendAfterCreate`; `session_menu_unit`
`newSessionIsInstant`), and makes Command-W on that page close it at once (`commandWClosesTheNewPageAtOnce`).

### 2.2 Nothing the person made is lost

Text a person typed, a held message, a draft, an attachment waiting above the prompt, and a secret they pasted are
theirs. Nothing but their own send or their own clear (Command-Delete) removes them: not a reconnect, a reload, a
restart, a crash, an AI removed and added again, or a switch of session.

- Owner, 2026-12-02 (AGENTS.md:104, :172): "We should not clear draft bubbles basically ever." and "if i have one, it
  should recover when you restart".
- Owner (AGENTS.md:103): "Nothing a person typed is lost silently".
- One chance (AGENTS.md:20, design principle 6): "A person pastes a key or signs in once, ever. nexus never loses what
  was pasted and never asks for it again: asking again is a bug."

Where it shows: `ComposerKeeper` (src/tab_order.h:360) saves every AI tab's held message and draft on the writer's
thread whenever either changes (`FrameHost::keepComposers`, src/frame_host.cpp:100), and the next launch gives them
back exactly. While the Disconnected card stands, Enter leaves the prompt's text as it was (AGENTS.md:201).

How to check: `window_unit` `composersComeBackAfterAQuit` (tests/window/test_window.cpp:741),
`aCrashLosesAtMostTheLastChange`; `AIStrip.tla` `DraftsKept`; `sync_unit` `mirror_marks_entries_not_received`. By
hand: type a draft, hold a message, quit nexus, start it; both come back.

### 2.3 Quiet by default

The window shows what the person asked for and what they need to act on, and nothing else. The server writes nothing
of its own into a conversation: a server event, a confirmation of the person's own act, or a line written only to be
hidden goes to the server log. Commands that take effect print nothing (`/model`, `/effort`, `/name`). Failures of an
AI show as a red cursor, not as text. Peer talk between AIs shows nothing in hide mode. No tab carries an attention
dot.

- Owner, 2026-12-04 (AGENTS.md@main:279), of "The goal was not set: ...", "Could not sign in to ...: ...", "The nexus
  server started again at ..." and "The reply was cut short: ...": "remove arll these, log only."; "i care nothing
  about what you tell AIs. I'm talking only about what i see."
- Owner, 2026-12-04 (AGENTS.md@main:358), of "This session is named “inky”.": "Dont't show me this", "i don't want to
  see shit like that."
- Owner, 2026-11-30 (AGENTS.md:127, :128): "I'd prefer if you just queue these up or discard them. I don't need chatty
  responses." and "I don't want the model change stuff printing".
- Owner, 2026-11-29 (AGENTS.md:133): "if the session is broken, just make the cursor red. the end."
- Kept, because silence would hurt (AGENTS.md@main:279): what the person sent that was not sent, a switch they asked
  for that did not happen, a login that will end, and the owner's own bubbles (an account switch, compaction, out of
  credits).

Where it shows: a `/model` that takes goes to the server log as "model: <id>, effort <level>" and prints nothing
(`Responder::settingChanged`, src/sync/hub.cpp:2038). A driver failure goes to the log with the red cursor
(AGENTS.md:133).

How to check: `sync_unit` `model_command_forms`; `window_input` `commandAnswersShowInHideMode`,
`hideModeKeepsOnlyProseKinds`; after #1005, `durable_unit_archive_writes_nothing`. By hand: type `/model sonnet`;
nothing appears in the transcript.

Live code differs: the v1.0.19 server still writes lines the 2026-12-04 ruling removes, for example "The goal was not
set: it did not reach <AI> ..." as an answer entry (src/sync/hub.cpp:1761), "Could not sign in to <account>: ..."
(src/sync/hub.cpp:2998, :3084) and "The nexus server started again at ..." (src/sync/hub.cpp:4357).

Merged, not yet live: #1005 (2026-12-05, `rowan/server-lines-log-only`) makes each of these a server log line only.

### 2.4 Grey means stopped

A solid grey cell under the last text of an AI's tab means one thing: this AI is stopped and waiting for the person.
Light blue cells mean at work (one cell per active agent). Red means broken. A hollow grey outline means the window
does not know (the link is lost). Nothing pressed ever shows grey ahead of the server.

- Owner, 2026-11-30 (AGENTS.md:196): "It's vitally important that I can trust the grey prompt literally means 'This AI
  is stopped and waiting for input'".
- Owner, 2026-11-30 (AGENTS.md:137): while out of credits, "No cursor is fine." (the red bubble is the status).

Where it shows: `cursorLook` maps Idle alone to the solid grey cell (src/cursor.cpp:9); the idle cell is drawn as an
unlit lamp, whose colour is the prompt's fill, `prompt_style.fill` (src/view.cpp:810, `scannerLamp`, `off`); the Lost
outline is a 1.5 pt stroke in the same grey, never filled (src/view.cpp:925-942, `kLostOutlinePoints`
src/cursor.h:36).

How to check: models/GreyCursor.tla `IdleMeansStopped`, `GreyMeansStopped`; models/PressedLook.tla
`PressedIsNeverGrey`; `window_input` `stateCursorUnderTheLastText` (tests/window/test_input.cpp:7924). By hand: stop
an AI's turn with Command-Escape; the grey cell shows only once the server says it stopped.

Live code differs in the session menu: its light for a session whose link is lost is a solid grey dot from
`ui_style.cursor_lost_*` (oklch 0.42 0 0), not a hollow outline, so a solid grey there does not always mean stopped
(src/view.cpp:7288-7289 with src/view.cpp:765). See Disagreements.

### 2.5 Every modal is one rounded thing, centred on the whole window

A modal is a card that takes the input until it is dismissed. Every modal is centred across and down the whole window
(the tab strip included), whatever the window's size and wherever the transcript is scrolled. Every modal is a
rounded rectangle, and everything that paints inside it is rounded too. Every modal is the same one thing, declared
in Starlark and drawn by one C++ builder. Escape backs out of any modal with one sound, `sounds.cancel`, on the key.

- Owner, 2026-12-04 (AGENTS.md@main:256): "Always rounded rectangle dialog. not square."
- Owner, 2026-12-04 (AGENTS.md@main:257): "There should be standardized code that can just be called by starlark to
  create these type of model dialogs", "All modals should be one thing, with configuration passed in from starlark",
  "it shouldn't be a big lift. if it is, then the code isn't structured right." and "There should be no duplication
  across different models."; and, on the modals with fields of their own (server, account, secret): "I have no problem
  if we defer the cleanup of UI repeats to v2, as long as we capture them now and put in roadmap."
- Owner, 2026-12-03 (AGENTS.md:245): "I want ALL modal popups to have code that makes them centered horizontally and
  vertically across the ENTIRE SCREEN".
- Owner, 2026-12-03 (AGENTS.md:90): "Feels like we should have a consistent sound when you esc backout of a modal
  popup".
- Owner, 2026-12-02 (src/view.cpp:1397-1399): "Please do a pulsing orange thick outline, like the cursor OK?" / "This
  indicates full modal."

Where it shows: `centreOverWholeWindow` (src/view.cpp:8081) places every modal nexus draws; `modalOutline`
(src/view.cpp:1402) gives each the pulsing outline in the caret's lamp, copying the card's corners; Escape goes
through `dismissModal` with its sound on the key (src/frame_host.cpp:2542-2550). The cards nexus draws itself are
rounded at `message_card.radius` (src/view.cpp:551-556).

How to check: `popups_unit` (every kind in `kPopupKinds`, src/view.h:355, at three window sizes); `modal_escape_unit`.
After #996: `popups_unit` `roundedEverywhere`, `modals_policy_unit`. By hand: open `/help` with the transcript
scrolled up and the window narrow; the card's centre is the window's centre.

Live code differs: in v1.0.19 Prax's typed dialogs (the secret, server, account and logout dialogs) are drawn square
(src/view.cpp:1955-1961 sets no corner; Prax "draws everything square", commit 21ec30c5), and there is no one modal:
each is built in its own C++ (the logout confirm with its own buttons, src/view.cpp:7412-7425).

Merged, not yet live: #996 (2026-12-05) rounds every modal by construction (`dialogCard`, `modalOutline`,
`roundPopups`) and adds the one modal declared in `window.star` `_modals` over `_MODAL_DEFAULTS`, drawn by `modalCard`
(Command-W's "Archive session?" and `/logout`'s question). The field modals stay on their own code over `dialogCard`
until v2, as the owner allowed.

### 2.6 No square edges

Every shape the window draws (a bubble, a card, a menu, a row's highlight, a pill, a lamp, a field, an image) has
rounded corners, and where two shapes join (a menu dropping from its tab) the join is rounded inside and out. Thin
divider lines are lines, not shapes, and are not covered.

- Owner, 2026-12-05, of the session menu drawn as one bubble with its tab: "I think this is our design language. No
  square edges." and "all inner and outer edges rounded as the two join" (quoted by the owner in conversation,
  2026-12-05; not found in the repo).
- Owner, 2026-12-04 (AGENTS.md@main:256, :355): "Always rounded rectangle dialog. not square." and "Can you please
  make the AI tab session menu rounded".
- Owner, 2026-12-03 (AGENTS.md:269), of images: "rounded edges are good."

Where it shows (rounded, each by its key): bubbles at `transcript_style.radius` (src/view.cpp:565-569); cards at
`message_card.radius` (src/view.cpp:551-555); the prompt at `prompt_style.radius` (src/view.cpp:609-615); the caret,
the cursor cells and the scanner lamps at `prompt_style.caret_radius` (src/view.cpp:793, :836, :6094); the selected
tab at `tab_style.selected_radius` (src/view.cpp:2038); a selected row in a selector at
`message_card.selected_radius` (src/view.cpp:1545); the session and account menus' boxes at `account_menu.radius`
(src/view.cpp:7194); inline code at `transcript_style.code_radius` (src/view.cpp:3493); a quote's bar at half its
width (src/view.cpp:3506); images at `attachmentCorner` (src/view.cpp:1626).

How to check: after #996, `popups_unit` `roundedEverywhere` and `session_menu_unit` `theMenuIsRounded`. No v1.0.19
test covers every shape. By hand: open the session menu (two sessions or more) and light its first and last rows; look
at the corners.

Live code differs at several places; each is listed with its line under Disagreements (c).

### 2.7 Launch shows nothing until the hotkey

At launch and relaunch nothing shows: no window, no single frame, and no change of focus. nexus connects to the server
in the background, and only the hotkey (Command-backtick, the key left of 1, chosen by its position) shows it. The one
exception is a hotkey that fails to register, because nothing else could then show nexus.

- Owner (AGENTS.md:86, :87, the "Launch and the overlay" rules); access needs no separate unlock (owner, 2026-11-26,
  AGENTS.md:92-96).
- Default, not a lock: the hotkey-only window is the owner's default for vanilla nexus (as relayed in this spec's
  brief, 2026-11-30; the words are not found in the repo). A person's layer cannot change the hotkey in v1.0.19 (see
  section 5 and Disagreements).

Where it shows: models/Overlay.tla starts hidden (`Init`, `visible = FALSE`, models/Overlay.tla:55); fonts load "while
nothing shows" (src/main.cpp:2255).

How to check: models/Overlay.tla `HotkeyShows`, `NoKeyWhileHidden`. By hand: log in or start nexus; nothing appears
and the app in front keeps the keyboard; Command-backtick shows the overlay.

### 2.8 No focus steal

A hidden overlay never takes the keyboard. An overlay that yields the keyboard (to Command-Tab, a click on another
app, a launcher) hides. Escape, Command-Q (Alt+F4 on Windows) or the hotkey gives the keyboard back to the app the
person was in, so it takes typing with no click. A dialog in the overlay stays inside the overlay's window and moves no
native focus.

- Owner, 2026-12-02 (AGENTS.md:88): "i would settle for just hide" (this is not a setting), "When ctrl-tab is pressed
  (handled by OS), please hide nexus overlay", "it fixes a lot of issues with the focus".
- Owner, 2026-12-03 (AGENTS.md:88): "whenever I launch quicksilver via control-space, can you please hide the nexus
  window." (`hide_when_apps_open`).
- Owner, 2026-11-29 (AGENTS.md:88): a dismiss gives the keyboard back to the app from before the show.

Where it shows: `protectOverlayFocus` (src/main.cpp:966), on by `ui_flags.protect_overlay_focus`
(configurable: `ui_flags.protect_overlay_focus`; config.json:613).

How to check: models/Overlay.tla `NoKeyWhileHidden`, `HideReturnsKeyboard`, `SwitchedIsHidden`; `overlay_unit`
`aListedLauncherHides`; `window_functional_foreground_priority`. By hand: show nexus, press Command-Tab; it hides and
the other app has the keyboard.

### 2.9 Sounds only on real events

A sound answers something that happened: a press of the person's, or an event they care about. One sound per press,
never on a key's repeat; a new sound cuts the one playing with a short fade, and repeated presses duck, so spamming
never stacks or clips. A press that changes nothing plays nothing. The server's echo of what the person already did is
silent. The sound output stays open.

- Owner, 2026-12-04 (src/view.cpp@main:9641): "if i go up/down in the menu, but no selection is change, do not play the
  tink sound. this applies to all up/down menus. and all left/right tab selection :)"
- Owner, 2026-12-04 (src/view.cpp@main:9845): "Please no sound when I esc out of the session menu".
- Owner, 2026-12-02 (AGENTS.md:170, :171): "i get stacking sounds, which clip"; "keep the stuff open." / "don't close
  it every time you play a sound".
- The cosmetic nudge is the one press that sounds with nothing done to the AI, by the owner's ruling (2026-12-02,
  AGENTS.md:184): "If there is NOTHING to interrupt the AI for. play the fucking sound and thing and make it
  cosmetic."

Where it shows: `view.chirp` calls sit on the key's own path (src/view.cpp:5782, :5885, :5897); Escape's repeats close
nothing and play nothing (src/frame_host.cpp:2549-2550). Which cue plays for which event is 09-sound.md's.

How to check: `window_input --nudge`; `frame_host_unit` (the server's echo is silent); `policy_unit_take_queue`.

Live code differs in the session menu: Up at the top row and Down at the bottom row play the step cue though the light
does not move (src/session_menu.h:151-154 clamps; src/view.cpp:9344-9345 plays on every step), and Escape out of it
plays `sounds.cancel` (src/view.cpp:9346-9347).

Merged, not yet live: #996 plays the step cue only when the light moves (`stepCue`) and keeps Escape out of the
session menu silent unless `sounds.menu_close` is set.

### 2.10 A held key that creates never repeats

A binding runs once per press. Only the chords a policy lists in `repeating_keys` run again on a held key's repeats,
and by default those are the tab-selecting chords. A held key that makes something (Command-N's session, Command-T's
terminal) makes one, however long it is held.

- Owner, 2026-12-04 (AGENTS.md@main:351): "cmd-n does not repeat if held" / "only create on initial press. thanks".
- Owner, 2026-12-04 (src/frame_host.cpp:2550): "it really should be keyed only on PRESS".
- Owner (tests/window/test_input.cpp:1028): "for tab switching, it's OK to let them race".

Where it shows: `repeating_keys` defaults to every chord bound to `select_tab` (window.star:1085-1086; configurable:
`repeating_keys`); src/view.cpp:7091 runs a binding again only for those.

How to check: `window_input` (tests/window/test_input.cpp:1028-1031 holds a key and counts the runs); after #996,
`session_menu_unit` `heldCommandNMakesOne`. By hand: hold Command-T; one terminal opens.

### 2.11 Never ship half a feature

A key that creates ships with the keys that leave it and close it, and a surface that a key opens ships with keys that
move inside it and leave it. A person who can make a thing by keyboard can also reach it, switch away from it and get
rid of it by keyboard.

- The owner's words for this rule are not found in the repo (quoted by the owner in conversation, 2026-12-05; not
  found in the repo). His rulings that apply it: 2026-12-04, "OK cmd-up/down should show the menu under the AI, and
  select it there, so i know which session i'm using", "i then press enter to select", "or esc to abort"
  (AGENTS.md@main:352); 2026-12-04, "Archive session?" and "press enter, yes. cancel no." (AGENTS.md@main:359); and
  "user input cmd-w must have instant feedback." (AGENTS.md@main:365).

Where it shows: Command-T opens a terminal and Command-W closes it (AGENTS.md:109, :111).

How to check: for each binding that creates (window.star `_WINDOW_KEYS`, :655-665), find the binding that closes or
leaves what it made.

Live code differs: v1.0.19 ships Command-N (window.star:662) that makes a session, but no key that opens the session
menu to reach or leave a session (the menu opens only by a click, src/view.cpp:9351-9373), and Command-W on an AI's
tab does nothing (AGENTS.md:111), so a session made by key is closed only by typing `/close` and its confirm.

Merged, not yet live: #941 and then #996 (Command-Up/Down open the session menu; Enter shows, Escape aborts), #944
(Command-W asks, then archives the session) and #996 (Command-W on a new page closes it at once).

### 2.12 Everything keyboard navigable, first

Every action has a key, and the keyboard is the first way to do it. The mouse, the trackpad and touch are second ways:
dragging is never the only way, and a click never does something no key does. Pop-ups open at once; a repeat of the
key that opened one steps to its next item. Keys use the key just left of the space bar (Command on macOS and iPad,
Alt on Windows and Linux), never Control, which terminals need.

- Owner, 2026-12-05: "Everything being keyboard navigable FIRST" (quoted by the owner in conversation, 2026-12-05; not
  found in the repo).
- Owner, 2026-12-03 (AGENTS.md:269), of an image removed by a click: "eh... clicking on it removed it. please don't do
  that." / "no need for mouse only UI :)".
- Owner, 2026-12-02 (AGENTS.md:328): "they should be on the button just to the left of space".
- Owner, 2026-11-11 (AGENTS.md:325, "Keys and contexts"): "Everything is driven by the keyboard, and fast. Every
  action has a key; the mouse is never required, and dragging is only ever a second way. Pop-ups open at once, a
  repeat of the key steps to the next item, and typing filters the list."

Where it shows: tab reordering by click-drag also has Command-Shift-PageUp/PageDown (AGENTS.md:106); a double-click
quote also has the output selection keys, Shift-Up/Down to pick a message and Enter to quote it
(`output_selection_keys`, window.star:645); the sign-in card's click also has Enter in the prompt (AGENTS.md:249).

How to check: the help sheet is made from the live bindings (AGENTS.md:415-416), so an action missing from it has no
key. By hand: unplug the mouse and do each action in the spec.

Live code differs: the actions with no keyboard path in v1.0.19 are listed under Disagreements (b). No list in v1.0.19
filters as the person types (no filter in src/view.cpp or src/account_picker.h).

### 2.13 Escape backs out one context

Escape leaves the innermost thing open: a pop-up, a menu, a drag. With nothing else open it hides the overlay. On a
terminal tab Escape always goes to the terminal. Command-Escape, never plain Escape, stops the AI.

- Owner, 2026-11-11 (AGENTS.md:332): "Escape always backs out one context ... The last context is the overlay itself".
- AGENTS.md:89, :118 (Command-Escape stops; Escape alone does not).

Where it shows: src/frame_host.cpp:2542-2550 (`dismissModal`).

How to check: `modal_escape_unit`; `window_input`. By hand: open the model picker with Command-M, press Escape twice;
the first closes the picker, the second hides nexus.

### 2.14 Short fixed text, nothing around the prompt

Every fixed line nexus writes is short: a verb and its object, no articles, no possessives, no trailing explanation.
Nothing stands under or around the prompt but its box: no labels, hints or placeholder text. Keys are shown as the
person's keyboard prints them.

- Owner, 2026-12-02 (AGENTS.md:434): "Please simplify text.", "SHORT ALWAYS".
- AGENTS.md:121: "no labels, hints or placeholder text (a tool for experts)".
- Owner, 2026-12-02 (AGENTS.md:410): "When you are on a mac, you should show keys as on a mac."

Where it shows: the words are `ui_text.*` (02-words-a.md).

How to check: `window_input` `nothingAroundTheOpenPrompt` (tests/window/test_input.cpp:9585); `help_overlay_unit`
`everyCharacterDraws`.

Live code differs: the shipped `close_session.ask` sentence (config.json, the `close_session` group) is a long
explanation ("Press Enter to close this session. Its place under the session limit is freed, ..."); its wording is
owned by 02-words-a.md, which judges it.

### 2.15 The form factor decides, never the operating system

A phone, a tablet and a desktop each have one behaviour, written once in shared code and keyed on the form factor and
on facts the platform sets (a hardware keyboard, a system clock). The overlay acts the same on macOS, Linux, Windows
and iPad; only OS conventions are translated (Command-Q's hide is Alt+F4 on Windows).

- Owner, 2026-12-03 (AGENTS.md:274): "we really have different form factors here. phone vs. tablet vs. watch".
- Owner, 2026-12-03 (AGENTS.md:278): "i'd want to actually have the real keyboard used preferentially for any tablet,
  or phone vs. text input, got it?"
- Owner, 2026-12-02 (AGENTS.md:328): "yes we translate mac-isms, to windows-isms".

Where it shows: `DeviceFacts` (src/device_facts.h:16, `systemShowsClock`); `View::idiom` (src/view.h:472).

How to check: `window_functional_system_clock`; `keyboard_frames` `hardwareKeyboardFirst`; `window_input`
`tabletSharesOneEdge`.

### 2.16 The server decides; the window is a portal

Anything that affects the AIs (sessions, accounts, models, effort, transcripts, queues) is decided on the server. The
window sends inputs and shows what comes back. Its own state is only what is being prepared to send (typed with no
latency) and its visual preferences (tab order, the selected tab, scroll position, text scale). The server and the
wire know sessions, never tabs.

- AGENTS.md:57-58 (the Code rules); AGENTS.md:102 (owner: AI tabs come from the server's list).

Where it shows: `View::serverCursor`: the keys of the prompting table read the server's state alone (AGENTS.md:196).

How to check: `sync_unit` `cursor_from_the_servers_state`, `stop_never_filtered_by_the_window`.

## 3. The AI vs human colour scheme

The owner calls this "The AI vs. human color schema" (quoted by the owner in conversation, 2026-12-05; not found in
the repo). The window uses colour to say who something belongs to and what state it is in:

- Light blue is the AI. The AI at work (the scanner's lamps, the state cursor's pulse), the AI's work lines, messages
  between AIs, an account switch and a compaction are light blue.
- Orange is the person. The caret is orange; the held bubble's dashed outline is orange ("Orange is the person's
  colour; this outline means 'yours, not sent yet'", AGENTS.md:145). A modal that takes the person's input, and the
  person's goal, are outlined in the caret's orange.
- Grey is stopped. The solid grey cell means the AI is stopped and waiting for the person (2.4).
- Red is broken: a down AI's cursor, and the out-of-credits bubble.
- Everything else is neutral: dark fills, white and light grey text.

The app icon carries the same pair: "the approved blue N and orange wave" (commit cbae2329, 2026-12-04).

The owner's words, newest first:

- 2026-12-04 (AGENTS.md:439): "I think the compacting should be the same light blue color with white text", "not
  green", "it's \"the ai\"".
- 2026-12-02 (AGENTS.md:145, the LOCKED section): "Orange is the person's colour".
- 2026-12-02 (AGENTS.md:389): of the goal, "outline is the glowing prompt color. (orange)."
- 2026-12-02 (src/view.cpp:1397): "Please do a pulsing orange thick outline, like the cursor OK?" / "This indicates
  full modal."
- 2026-11-30 (AGENTS.md:196): "It's vitally important that I can trust the grey prompt literally means 'This AI is
  stopped and waiting for input'".
- 2026-11-30 (AGENTS.md:437): an account switch in "light blue, bold white text".
- 2026-11-30 (AGENTS.md:133): out of credits, "a dark red bubble "Out of credits" with bold white text", "you can
  outline it thin with a nice red outline".
- 2026-11-29 (AGENTS.md:133): "if the session is broken, just make the cursor red. the end." and, of bus messages,
  "You can keep them all in blue text now."
- AGENTS.md:250: "The person’s messages and the AI’s replies use dark bubbles. The fork can set outgoing text color
  independently using `transcript_style.person_ink`."

The scheme by key. Values are owned by the file named; this table gives the key and its meaning only.

| Role | Key | What it colours | Value owned by |
|---|---|---|---|
| AI | `transcript_style.scanner_ink` (unset: falls back to `tab_style.selected_fill`, src/view.cpp:811) | the scanner's lit lamps | 06 |
| AI | `ui_style.cursor_busy_dim_*`, `ui_style.cursor_busy_bright_*` | the AI at work, where drawn as a cursor colour (the session menu's light) | 06 |
| AI | `transcript_style.command_ink`, `transcript_style.tool_inks.*` | the AI's work lines (shell commands, tools) | 04 |
| AI | `transcript_style.bus_ink` | messages between AIs, and their "message from" line | 04 |
| AI | `ui_colors.switch_fill`, `ui_colors.switch_outline`, `ui_colors.switch_ink` | the account switch bubble | 03 |
| AI | `transcript_style.compaction.fill`, `.outline`, `.ink` | the compaction bubble ("it's the ai") | 04 |
| AI | `transcript_style.switch_email_ink` | the email in a switch notice | 04 |
| AI (shared) | `tab_style.selected_fill` | the selected tab's pill, on every tab kind | 03 |
| AI (shared) | `account_menu.hover_fill`, `account_menu.mark_ink` | the lit row and the mark in the menus under a tab | 07 |
| AI (shared) | `message_card.email_ink` | the email on the sign-in card ("light blue", AGENTS.md:249) | 07 |
| Person | `prompt_style.caret_ink` | the caret; the held bubble's dashed outline (src/view.cpp:913); the queued bubble's still outline; the modal outline's lamp (src/view.cpp:1413); the goal's outline | 05 |
| Person | `transcript_style.person_ink` | the person's text in their sent bubble (white by default) | 04 |
| Stopped | `prompt_style.fill` | the idle cell (the unlit lamp) and the Lost outline's stroke (src/view.cpp:810, :938) | 05 |
| Stopped | `tab_style.ink` | the session menu's light for a stopped session (src/view.cpp:7288-7289) | 03 |
| Broken | `ui_style.cursor_down_*` | the red cursor; its breathing while out of credits checks (src/view.cpp:766-771) | 06 |
| Broken | `ui_colors.credits_fill`, `ui_colors.credits_outline`, `ui_colors.credits_ink` | the out-of-credits bubble | 03 |
| Neutral | `ui_colors.background`, `transcript_style.panel_fill`, `transcript_style.fill`, `transcript_style.ink`, `transcript_style.notice_ink`, `transcript_style.status_ink`, `transcript_style.code_fill`, `message_card.fill`, `message_card.ink`, `ui_colors.control_*`, `ui_colors.clock_ink`, `ui_colors.connecting_ink`, `tab_style.fill` | canvas, panel, bubbles, text, cards, controls, header | 03, 04, 07 |
| Outside the scheme | `ui_colors.find_match`, `ui_colors.find_current` | find matches (amber, no ruling names them) | 03 |
| Outside the scheme | `ui_style.cursor_working_*` | the session menu's light while the AI's harness waits on tools (an orange) | 06 |
| Outside the scheme | `ui_style.cursor_idle_*`, `ui_style.cursor_lost_*` | `cursor_idle_*` draws nothing in v1.0.19; `cursor_lost_*` only the session menu's light | 06 |

Not yet configurable: the idle cell has no colour key of its own; it is the prompt's fill by code (src/view.cpp:810).
The session menu's stopped light is the tab ink by code (src/view.cpp:7288-7289).

Every element that breaks the scheme is listed under Disagreements (a).

## 4. Why Starlark for the UI

The owner asked: "Starlark for UI. Why." (quoted by the owner in conversation, 2026-12-05; not found in the repo).
The reasons, in his words where they exist:

1. A person changes the UI by asking an AI, and the change is live at the next frame, with no build, no deploy and no
   restart. Owner, 2026-11-30 (src/scanner_glow.h:33-34): "The point of nexus is that you can change the UI
   dynamically." Owner, 2026-11-30 (docs/ui-configuration.md:40): "We need to be able to customize just by talking to
   AIs, and this customization goes live right away." Owner, 2026-12-02 (AGENTS.md:173): the prompting rules live in
   window.star "so they can be changed live ("the whole point is we can change dynamically like this"); the C++ gives
   the abilities." The mechanism: the window's policy reader looks at the bundle four times a second on its own
   thread, compiles a changed one there, and adopts it between two frames (docs/ui-configuration.md:7-20).
2. The binary stays small and stable while look and behaviour move. Owner, 2026-11-30 (docs/policy.md:500): "Ideally
   we make Nexus.app as small as possible, with everything in starlark and data". Owner, 2026-12-02 (commit 41c44618):
   "The more minimal the binary is on client and server, the more customizable we can be, without having to redeploy
   it." (The phrase "minimal binary, policy in Starlark" is not found in the repo; these are his recorded words.)
3. Starlark is safe for an AI to edit. A script gets its inputs as arguments and "ha[s] no host filesystem,
   environment, network or process API" (docs/policy.md:14-16). It cannot hurt the machine, so an AI's edit can be
   compiled, checked by the window's native validator, refused whole with the last good settings kept, logged and
   undone (docs/ui-configuration.md:21-28 and :38-64). Client decisions work when the server is offline
   (docs/policy.md:4).
4. One generic C++ export per kind of thing keeps the window consistent: a new modal, menu or bubble is declared, never
   coded. Owner, 2026-12-04 (AGENTS.md@main:257): "All modals should be one thing, with configuration passed in from
   starlark" and "There should be no duplication across different models." Owner, 2026-12-05: "sounds, UI, behavior on
   the client. All starlark, driving a generic UI thing exported from C++, where each type of thing is identified,
   made configurable, unified" / "a little C++ UI library called from starlark, cute and configurable" (quoted by the
   owner in conversation, 2026-12-05; not found in the repo). In v1.0.19 this is the direction, not the state: there
   is no generic modal yet (2.5).
5. A fork makes nexus its own without touching C++. AGENTS.md:30-33: "Implement the nexus application in fork-owned
   Starlark and JSON. ... Choose tab types, groups, shortcuts and handlers in the fork." AGENTS.md:37: "The sprint tab,
   the AIs and the terminals are one person's configuration, not hardwired".

The cost is kept off the hot path: plain typing runs no Starlark (`draft_commands_only`, window.star:948;
docs/policy.md:239-243), and Enter, Command-Enter and Command-Shift-Enter are decided on the press by
`app.prompt_key`.

How to check: `live_policy_unit` (an edit adopted at the next update, a bad one refused with the last good kept);
`keystroke_rules_unit`; `policy_unit_native`.

## 5. Customizability principles

### 5.1 Everything is data and configurable; code holds only the default

Every value and rule the window uses comes from config or Starlark, or both. C++ holds only a fallback for when no
policy is loaded, and the mechanism that draws or plays what the policy says.

- Owner, 2026-11-30 (docs/roadmap.sexp:752, `look-settings-sweep`): "Everything is data driven. Everything is
  configurable. Config or starlark, or both!"
- AGENTS.md:9-10 (the design principle): "Everything is data. How a person works ... is documented JSON in git, never
  compiled in."

State in v1.0.19: partly done. The `ui_style`, `ui_colors`, `ui_text`, `ui_keys`, `ui_flags`, `ui_fonts` and
`ui_scroll` groups have their C++ fallbacks generated from config.json (cmake/ui_defaults.cmake). Other groups are
written by hand in C++ as well, and many values are still fixed in code; the task is open
(`t-look-settings-sweep`, docs/roadmap.sexp:1049, `:todo`). Each file's "Not yet configurable" list is that work.

How to check: `stock_window_unit`; grep a value's key in src/ and config.json.

### 5.2 A change is live at once, by asking an AI

A person changes their window by asking their AI, and sees it at the next frame. A tweak never needs a build or a
deploy. A few settings are read once at launch and take effect on the next launch: `overlay_blur`,
`overlay_accessory`, the initial `window_width` and `window_height`, and the overlay hotkey
(docs/ui-configuration.md:30-32).

- Owner, 2026-11-30 (docs/ui-configuration.md:40): "We need to be able to customize just by talking to AIs, and this
  customization goes live right away."
- Owner, 2026-12-02 (AGENTS.md:417): "I want to make the way we configure nexus to be TALKING WITH YOUR AI", "using
  nexus via slash and hotkeys is great", "but we don't configure it that way, TALKING WITH YOUR AI is the UI".
- AGENTS.md:11-12: "There are no settings screens".
- Owner, 2026-11-25 (AGENTS.md:49): his own requests change the shipped defaults in the repository, "I am changing the
  settings for users to have when they start with nexus".

State in v1.0.19: an AI changes the window through the `Nexus ui` verbs on the window's machine (`show`, `set`,
`unset`, `undo`, `history`); the `nexus_ui` MCP tool the server would serve is still to build
(docs/ui-configuration.md:66-69). Details are 01-customizing.md's.

How to check: `live_policy_unit`. By hand: `Nexus ui set transcript_style.scanner_motion linear`; the scanner changes
at the next frame.

### 5.3 The person's layer sits over the shipped defaults

A person's changes live in their own layer (`~/.nexus/client/ui-layer.json`), merged over the shipped config, which is
never written. Each change is checked by the window's own validator before it is written; a bad value is refused with
the reason and the last good setting stays. Every change is logged (`ui-layer-history.jsonl`: when, who asked, which
AI, from what to what) and can be undone, one step at a time.

- Owner, 2026-11-30 (policy/native/src/ui_layer.rs:5-6), the same words as 5.2.
- AGENTS.md:14-15 (the design principle): "It validates, applies or refuses with the reason, and keeps the history.
  Nothing breaks and everything can be undone."

How to check: `ui_layer_unit`, `policy_unit_native`.

Merged, not yet live: #998 (2026-12-05; owner, 2026-12-04: "yes. if you can't update it, you fall back and try
again.") shows a refused live edit on screen in one line, `ui_text.policy_refused`, cleared by the person's next key,
and returns the reason to whoever applied it (AGENTS.md@main:51-55).

### 5.4 What is locked, and what is only a default

The owner's rules in AGENTS.md are not locked text: a change to nexus keeps every behaviour he set unless he says
otherwise, and the text is edited like any other when he rules. Owner, 2026-12-02 (commit 4753809c): "I don't
understand why AGENTS.md is locked. seems dumb." / "never asked for that."

Two parts are marked LOCKED by his explicit words, for nexus's own defaults: "Prompts and sending" and its "Stopping"
item. Owner, 2026-12-02 (AGENTS.md:141, :178): "the design is now locked. no more changes to prompting and queing,
knight rider, sounds, interrupt, nudge, and full send OK?" and "lock this in". These bind changes to vanilla nexus.
Nothing in them says a person may not change their own window.

Owner defaults such as the hotkey-only window are his defaults, which he may change, and not locks (2026-11-30, as
relayed in this spec's brief; the words are not found in the repo). The goal of 2026-12-05 makes every default the
person's to change.

State in v1.0.19: the person's layer refuses 14 settings as locked (`LOCKED`, policy/native/src/ui_layer.rs:39-56):
the hotkey, the Accessory app, Escape, Enter and Command-Enter, holding on Enter, Command-M and Command-E,
Command-H, the tab groups and reordering, the text scale's steps and floor, and scrolling. See Disagreements.

### 5.5 All UI is declared in Starlark over standard C++ builders

Each kind of thing (a modal, a menu, a bubble, a bar, an indicator, a cue) has one generic C++ builder. Starlark
declares each instance: its words, rows, order, colours, keys and sounds. Adding a confirm, a menu or a bubble is a
Starlark edit.

- Owner, 2026-12-04 (AGENTS.md@main:257): "There should be standardized code that can just be called by starlark to
  create these type of model dialogs", "All modals should be one thing, with configuration passed in from starlark".
- Owner, 2026-12-04 (AGENTS.md@main:356): "all of this ui stuff should be configurable and setup via starlark."

State in v1.0.19: no generic builder exists; every modal, menu and bubble is built per feature in src/view.cpp. The
help sheet's groups, the command table and the bindings are already Starlark (window.star `_COMMANDS` :167, the help
rows around :467-566).

Merged, not yet live: #996 adds the generic modal (`_modals`, `modalCard`).

## Disagreements

(a) Colour scheme breaks

1. Session menu light while the AI's harness waits on tools: amber, the person's colour family, `ui_style.cursor_working_*`
   (oklch 0.76 0.16 62, config.json:443-445) at src/view.cpp:763 via src/view.cpp:7288-7289; the owner's rule is "blue
   at work" (AGENTS.md:338, 2026-12-04) and light blue is the AI. The state cursor under the transcript draws the same
   state as the blue scanner (src/cursor.cpp:8), so the two disagree with each other.
2. Session menu light when the link is lost: a solid grey dot from `ui_style.cursor_lost_*` (src/view.cpp:765 via
   :7288-7289), so a solid grey there does not mean "stopped and waiting" (owner, 2026-11-30, AGENTS.md:196); the
   state cursor draws Lost as a hollow outline (src/view.cpp:925-942).
3. Two greys for "stopped": the state cursor's idle cell is `prompt_style.fill` (src/view.cpp:810); the session menu's
   stopped light is `tab_style.ink` (src/view.cpp:7288-7289).
4. The sign-in card: AGENTS.md:249-250 says "a centered opaque rounded white card" and "the white card with large black
   text"; the shipped `message_card.fill` is a dark grey with white ink (config.json:97-98; the same in the window.star
   fallback, window.star:917). The code wins; the AGENTS.md text disagrees.
5. The sign-in card's email: AGENTS.md:249 says "light blue"; `message_card.email_ink` (config.json:95) is a mid blue,
   not the AI's light blue used by `tab_style.selected_fill` and the scanner.
6. `ui_style.cursor_idle_*` (config.json:446-448, a blue) draws nothing in v1.0.19 (`cursorFill(Idle)` is reached by
   no drawing path: the idle cell is the unlit lamp, src/view.cpp:810, and the session menu uses `tab_style.ink`);
   src/cursor.h:15 still calls Idle "steady dark blue". A setting that changes nothing.
7. Work line colours: docs/ui-configuration.md:100 says "File tools use `#aa79dd`" and names "shell orange
   `#dc7334`"; the shipped `transcript_style.tool_inks.*` and `command_ink` are all the AI's light blue
   (config.json:237, :291-312). Orange for shell lines would be the person's colour. The config wins.
8. `transcript_style.message_inks` ships with one entry whose key is a whole message text ("Glenn asks for the bus
   verification again ...") coloured light blue (config.json:255-256): a leaked personal value in the vanilla
   defaults. Merged after v1.0.19 (#996 sets `message_inks` to `{}`); a config-only change, so it may be live by client
   hot reload (cannot tell).
9. `tab_style.selected_fill`, `account_menu.hover_fill` and `account_menu.mark_ink` use the AI's light blue for
   selection on every tab kind (a terminal's selected tab too). No ruling gives selection a colour; listed so the
   owner can rule.

(b) Elements and actions with no keyboard path (v1.0.19)

1. Opening the session menu (to reach or switch an AI's other sessions): only a click on the already selected AI tab,
   src/view.cpp:9351-9373; no key opens it. Once open, Up, Down, Enter and Escape work (src/view.cpp:9323-9326).
   Merged, not yet live: Command-Up/Down (#996).
2. Opening a link in the transcript: a click only, src/chat_selection.cpp:286-287.
3. "Details" / "Hide details" under a driver's error notice: a Prax button activated by click,
   src/view.cpp:1986-2006; no binding opens it (AGENTS.md:133 says "one click away").
4. Selecting part of a message (words or lines) to copy it: a drag only, src/chat_selection.cpp:254-283; the keyboard
   selects whole messages (`output_selection_keys`, window.star:645) and copies a whole message
   (`copy_message_keys`).
5. Quoting one table cell: a double-click only, src/view.cpp:3852; the keyboard quote takes the whole message.
6. iOS "Change server" under the status line: a button only, src/view.cpp:8796-8801.
7. The phone's microphones (the prompt's dictation and the menu's voice key): touch only, src/view.cpp:1745-1758 and
   :1112-1116; with a hardware keyboard there is no key for them.
8. Typing to filter a list (pickers, menus): not built; AGENTS.md:325 (2026-11-11, "Decided by the owner, not yet
   built") says "typing filters the list".

(c) Square edges (v1.0.19)

1. Prax's typed dialogs (secret, server, account and logout dialogs, src/view.cpp:6948, :6998, :7395-7396, :7601):
   card, title bar, close box, buttons and fields are square; `typedDialogStyle` sets no corner
   (src/view.cpp:1955-1961), and Prax "draws everything square" (commit 21ec30c5). The modal outline copies the square
   corners (src/view.cpp:1435). Merged, not yet live: #996 (`dialogCard`, `roundPopups`).
2. The lit row in the session menu and in the account menu under a tab: `placeRow` sets a fill and no corner
   (src/view.cpp:7200-7222), so a lit first or last row squares off the menu's rounded corners (menus at
   src/view.cpp:7253-7261 and :7341-7352). Merged, not yet live: #996 rounds the end rows' outer corners.
3. The session menu and its tab are two shapes: the menu is a separate box placed under the tab's highlight
   (src/view.cpp:7253-7255), with no rounded join between them. The owner's 2026-12-05 ruling draws them as one bubble with
   every inner and outer edge of the join rounded. Not built on origin/main either.
4. The transcript panel's two upper corners go square whenever the transcript is longer than the panel
   (src/view.cpp:541, set at :5176-5180), which is the usual case.
5. Markdown tables in the transcript: every cell, the header row's fill and the grid are square
   (src/view.cpp:3826-3840).
6. The account control under an AI's title (`accountDropdown`, src/view.cpp:1875-1885) sets a fill and no corner; its
   final corner is Prax's ghost button's (see Undetermined).

## Merged, not yet live

Pointers to the notes above (all on origin/main faa9628c, not in v1.0.19):

- #996 (2026-12-05): rounded modals and the one modal from Starlark (2.5, 2.6, 5.5); Command-N instant and Command-W
  on a new page (2.1, 2.11); Command-Up/Down session menu (2.11, Disagreements b1); step cue only on a move and a
  silent Escape in the session menu (2.9); rounded end rows (c2); `message_inks` emptied (a8, may be live by hot
  reload).
- #941, #944 (2026-12-04): session stepping (superseded by #996) and Command-W archive (2.11).
- #1005 (2026-12-05): the server writes nothing of its own into a conversation (2.3).
- #998 (2026-12-05): a refused live edit shown in one line, `ui_text.policy_refused` (5.3).
- #986 (Command-L, "Load" an archived session): in progress (open, unmerged at the time of writing).
- A release tag v1.0.20 (#1007) exists on origin/main; it is not the live build.

## Not yet configurable

| Item | Where |
|---|---|
| Every modal centred on the whole window (the placement rule) | src/view.cpp:8081 |
| The idle cell's grey is the prompt's fill; no key of its own | src/view.cpp:810 |
| The session menu's stopped light is the tab ink; no key of its own | src/view.cpp:7288-7289 |
| The session menu's light size, half the tab text's em | src/view.cpp:7243-7244 |
| The Lost outline's stroke, 1.5 pt | src/cursor.h:36 |
| The breathing red while out of credits checks: dimmer by 0.20 lightness and 0.06 chroma | src/view.cpp:768-770 |
| A menu row's highlight has no corner | src/view.cpp:7200-7222 |
| Prax dialogs' corners | src/view.cpp:1955-1961 |
| The transcript panel's upper corners squared on overflow | src/view.cpp:541, :5176-5180 |
| Table cells' corners | src/view.cpp:3826-3840 |
| Opening the session menu by a click on the selected tab, the only way | src/view.cpp:9360 |
| The session menu's keys (Up, Down, Enter, Escape) | src/view.cpp:9323-9326 |
| The session menu's cues (step on every Up/Down, cancel on Escape) | src/view.cpp:9344-9347 |
| Opening a transcript link by click | src/chat_selection.cpp:286 |
| The notice's Details toggle by click | src/view.cpp:2000-2006 |
| Escape out of any modal goes through `dismissModal` (the rule; the cue is `sounds.cancel`) | src/frame_host.cpp:2542-2550 |
| The settings a person's layer refuses as locked | policy/native/src/ui_layer.rs:39-56 |
| A second Command-N while one waits prints a line | src/sync/tab_sessions.cpp:19 |

## Undetermined

- Whether Prax's text highlights (the transcript selection, the prompt selection, find matches at
  src/view.cpp:3998-4000 and :6436-6439) have rounded corners: nexus sets no corner on a `PrLayoutHighlight`; Prax's
  sources are not in the v1.0.19 worktree (fetched at build). Looked: src/view.cpp, the worktree.
- The default corner of Prax's kit buttons, fields and menu items (the find bar's buttons src/view.cpp:4061-4064, the
  "+" terminal button :2170, the Details toggle :2000, the remote terminal key caps src/remote_terminals.cpp:233, :247,
  the account control :1875, the find field :4032). Looked: the call sites; Prax not vendored.
- Whether Enter confirms the logout dialog (src/view.cpp:7417-7425: two Prax buttons, the primary one "Sign out"), and
  whether Tab moves the keyboard focus to Prax buttons such as the Details toggle. Depends on Prax's focus handling.
  Looked: src/view.cpp, src/frame_host.cpp key routing.
- Whether the dashboard page's links and controls are reachable by keyboard: keys in the page go to Prax's HTML view
  (src/board.cpp:1215-1240, `prHtmlViewEvent`). Looked: src/board.cpp.
- Which client Starlark or config changes after v1.0.19 are live by hot reload: the installed client-module digests do
  not match the repository files (the brief). Not looked at, by rule (~/.nexus is never read).
- The words of the owner's 2026-12-05 statements ("No square edges", "Everything being keyboard navigable FIRST",
  "Starlark for UI. Why.", "The AI vs. human color schema", the goal) and of the 2026-11-30 ruling that the hotkey-only
  window is a default: given in this spec's brief, not found in the repo. Looked: `git grep` over v1.0.19 and
  origin/main, and `git log --all` messages.
