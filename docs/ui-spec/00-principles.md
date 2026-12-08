# 00. Principles of the nexus window

## 0.1 Purpose

The goal (R018): "The goal for nexus to be a starting point for people to customize their own UI and workflow exactly
how they like it."

This specification describes vanilla nexus, the window as the repository ships it, completely enough to rebuild it and
then change it (R206). A fork or a person's customization may change any of it (R209). The target is the newest ruling
where one speaks, else live v1.0.35 (R207, R208). Workflow counts as much as look: keys, queues, notifications,
sessions and sounds are all a person's to shape.

This part owns no values. It states the rules that hold across the window and names keys; each value is written once,
in the part that owns it (the index's parts table), marked "configurable: `key`" or "(fixed)".

## 0.2 Principles

### 0.2.1 Input reacts in the same frame and never waits

A key press is handled in the frame that receives it: its sound is requested and its state change made before that
frame is drawn, and the frame draws the result. Only the server's answer, disk writes, decodes and policy recompiles
wait, and none of them holds input (R022, R024). Each frame's main-thread work fits one refresh of the display; a hitch
is fixed by moving the wait off the frame thread, never by loosening the budget (R025). Plain typing runs no policy code
(R023). A large paste or image loads in the background while typing goes on (R069, R070).

A sent prompt shows the AI at work from the press ("pending", glossary). A new session shows at once, typable, with no
line and no wait for the server (R145, R094); the close key on that new page closes it at once (R151). On a page
Command-N made, a prompt typed before its session exists is held and goes once the session is there.

Example: the order of motion on each press (see 5.7); the toolkit's frame rounds (see 11.3).

### 0.2.2 Nothing the person made is lost

Typed text, a held bubble, a draft, a waiting attachment and a pasted secret are the person's. Every session's draft and
every held bubble are kept on disk and come back after a quit, a crash, a kill, a reinstall or `/restart`; only the
person's send or Command-Delete clears them (R060, R061, R027). A reconnect, an AI removed and added again, or a switch
of session loses nothing. A person pastes a key or signs in once; nexus never asks again while the credential is valid.
Under the Disconnected card, Enter leaves the draft (R119).

Example: draft keeping (see 5.4).

### 0.2.3 Quiet by default

The window shows what the person asked for and what they must act on. The server writes nothing of its own into a
conversation; it logs (R095). The only lines it shows are the kept ones: what the person sent that was not sent, a
switch the person asked for that did not happen, a login that will end, and the account-switch, compaction and
out-of-credits bubbles. Commands that take effect print nothing (`/model`, `/effort`, `/name <text>`, `/name clear`;
R155, R143, R144); a command that asks answers in one bubble (bare `/name`, `/usage`, `/agents`; R144, R093, R244, R245, R246). No line
says only that something was a command or was not sent (R096). A broken AI is a red cursor, not text (R033). In stock hide mode
(`transcript_style.hide_mode.peer_talk` `"show"`), incoming bus messages and tool calls hide while the AI's own prose
in peer turns stays visible; explicit `"fold"` hides all peer talk except an ending question (R254, refining R099).
No tab carries an attention dot (R012). The window's own one-line answer under the
transcript is not a transcript entry, and the person's next key clears it.

Example: hide mode (see 4.6).

### 0.2.4 Grey means stopped

A solid grey cell under an AI tab's last text means one thing: the AI is stopped and waiting for the person (R032).
Light blue is at work, up to two thirds of the row width matching AI reply text (`66.666667%`) with a grey `+N` overflow pill when clipped (R245, R246, refining R092); steady red is broken (R033); a hollow grey outline is a lost
link (R032, R034). Out of credits shows no cursor at rest (`None`); as soon as the person sends a prompt (Frame 1 ahead of the server) or a turn tries to run (`Busy`/`Working`), the red bubble hides and the pulsing blue working strip returns immediately (`TryingIsBlue`), returning to the bubble if the turn reaches the usage limit again, while passive session waits (`Hub::setWaiting`: one-shot self-wakes, unreleased `nexus_own` declarations, file/`nexus_ssh` jobs, and wakes held behind `credits_.out()`) yield at once to `Idle` (`None`) and the red bubble when out of credits instead of keeping the cursor blue, `CreditsBook` carries across hot-swap `adopt` and `/clear` cold restarts, and an answered turn or `Available` usage lookup clears out-of-credits state across every sibling session on that account (R103, R247, R257, R261, R263). Nothing pressed shows grey ahead
of the server. A session's light in a menu follows the same scheme (R035).

Build this: the session menu's light is light blue while the harness waits on tools or tries to run, a hollow outline when the link is
lost, the state cursor's own stopped grey when stopped, and absent while idle out of credits (`CursorState::CreditsCheck` retired in v1.0.43, R257).

Example: the state cursor's states (part 06).

### 0.2.5 Every modal is one rounded thing, centred on the whole window

A modal (glossary) is centred across and down the whole window, tab strip included, at any size and scroll (R116, R117).
It and everything painted in it are rounded (R112). A confirm modal is a Starlark declaration drawn by one C++ card
(R113): the question alone, Enter yes, Escape no (R114). A card that takes all input has a thick outline pulsing in the
caret's orange (R115). Escape backs out of any modal with `sounds.cancel`, once, on the key (R177, R179). A card with no
cancel holds its tab and, like a menu, is not a modal (glossary).

Build this: every modal is one of two things (R229). A list is the selection dialog, the model picker's card: it scrolls,
wraps, Up and Down move the light, Enter picks, Escape cancels, and it sounds as the picker does. A question, or a
request for a value, is the one rounded modal, with a field where it needs one. No toolkit dialog (a title bar, a close
box, buttons) is drawn, and a guard test refuses any modal that is not one of the two (in v1.0.35, Load and `/account`
already use the selection dialog/modal layer, while the vault, accounts list and server dialogs and the limit offer
still use toolkit dialogs or buttons and no guard test exists yet).

Example: what every modal shares, the selection dialog and the rounded modal (part 07); the toolkit's modal layer
nexus draws them in (see 11.5).

### 0.2.6 No square edges

Every shape the window draws (bubble, card, menu, row highlight, pill, lamp, field, image) has rounded corners, and
where two shapes join, as a menu and its tab, the join is rounded inside and out (R020, R021, R137, R138). Divider
lines are not shapes.

Build this: the toolkit's controls, a menu's lit end rows, the session menu with its tab as one bubble, the
transcript panel's upper corners, Markdown table cells and text highlights are rounded.

Example: corner radii (part 03); the toolkit draws square (see 11.9).

### 0.2.7 Launch shows nothing until the hotkey

At launch and relaunch nothing shows and focus does not move (R003). nexus connects in the background, and only the
hotkey (`overlay_hotkey`, part 10), chosen by key position, shows it (R004). This is vanilla's default, not a lock
(R005). The desktop asks for no nexus unlock (R011).

A hotkey that cannot register shows the overlay at launch, with no startup cue, and says why in one fixed line (02's
hotkey-failed, not `ui_text`): macOS on standard error only; Windows also in a message box; Linux, whose hotkey is the
desktop shortcut's `nexus --toggle` and fails only when the window cannot listen for it, also in a notification
(10.20).

Example: launch and the overlay (part 10).

### 0.2.8 No focus steal

A hidden overlay never takes the keyboard. An overlay that yields the keyboard (to the app switcher, another app, a
listed launcher) hides; this is not a setting (R007, R008, R009). Hiding returns the keyboard to the app the person was
in (R010). A dialog stays inside the overlay and moves no native focus (R174).

Example: the overlay hides by itself (part 10; `ui_flags.protect_overlay_focus`, `hide_when_apps_open`).

### 0.2.9 Sounds only on real events

A sound answers the person's press or an event they care about: only the events in part 09's map. One per press, never
on repeat; a new sound cuts the old with a short fade and repeats duck, so nothing stacks or clips (R175, R091). The
output stays open (R176). A press that changes nothing plays nothing: a step that moves no selection is silent (R185).
Escape out of a menu is silent (R187); out of a modal it plays `sounds.cancel` (0.2.5). The server's echo of the
person's act is silent. The cosmetic nudge is the one press that sounds with nothing done to the AI (R051).

Example: which event plays which cue (part 09).

### 0.2.10 A held key that creates never repeats

A binding runs once, on the physical press (R165). Only chords in `repeating_keys` (part 10) run on repeats; by default
the tab-selecting chords (R166). Two more step on the OS's repeat, each by its flag: Up and Down in an empty prompt (the
history, `ui_flags.prompt_history_repeat`; off, a repeat is taken while browsing, else the field's) and Up, Down,
Command-Up and Command-Down in the open session menu (`ui_flags.session_menu_repeats`; off, taken). A held key that
makes something makes one (R146).

Example: one press, one act (part 10).

### 0.2.11 Never ship half a feature

A key that creates ships with keys that reach, leave and close what it made (R026); a surface a key opens ships with
keys that move in it and leave it. The new-session key comes with the session menu's keys (R130) and the close key that
archives (R148, R149); Load (Command-L) comes with its list's keys (7.17).

Example: the session menu (part 07).

### 0.2.12 Everything keyboard navigable, first

Every action has a key, and the keyboard is the first way (R019). Pointer and touch are second ways: dragging is
never the only way, and a click never does what no key does (R072). Pop-ups open at once. The model and effort keys
pressed again step to the next choice. No list filters as the person types.

nexus's own chords use Command (Alt on a PC), never Control (R162). The exceptions are deliberate (R164; 10.1): with
mac mode off, a PC's text editing takes Control; a terminal keeps its platform's copy and paste keys; Control-Up and
Control-Down also scroll the transcript to its ends; on macOS, Control and a letter edit a field as Command does, and
Control-V pastes text only.

Keyboard first is a ladder of three tiers (R212, R019, R211): (1) the most common actions have hotkeys; (2) less common
ones are slash commands typed in the prompt; (3) the rest, the person asks their AI, which acts through nexus's own
tools and commands. Every action sits on exactly one tier. An action off the main path may have no key; where it has no
AI path yet, that is a gap to fill, not a key to add. The actions with no key, by the owner's choice (R210), and their
tiers are listed once, in 10.10.

Configuration is not done by UI or by slash commands, but by talking with the person's AI (R213). Vanilla nexus has no
settings screen and no configuring command: look, sounds, keys, behaviour, defaults and account or AI settings change
when the person asks their AI, which edits them through nexus's tool (part 01). Slash commands are things to do once
nexus is configured (R214): they act on or ask about the current session (`/model` and `/effort` choose for this
session, `/name`, `/goal`, `/usage`, `/agents`, `/clear`, `/compact`, `/account` to pick an account, `/info`, `/update`), and
never change nexus's configuration. This is a rule for vanilla nexus (R215): a fork or a person's customization may change it, and may add settings screens or configuring commands; nothing here is a rule a customization keeps.


Example: every key in the prompt (see 5.7).

### 0.2.13 Escape backs out one context

Escape leaves the innermost open thing; a terminal tab gets it (R161); only with nothing open does it hide the overlay
(R160). The one order is 10.11. Only the stop key stops the AI, and the window never filters a stop (R158).

Example: focus and dismissal (part 10).

### 0.2.14 Short fixed text, nothing around the prompt

Every fixed line is short: a verb and its object, no trailing explanation (R028); "no articles, no possessives" is a
style aim, not a pass/fail rule. Nothing stands around the open prompt but its box: no labels, hints or placeholder
(R062). Keys show as the person's keyboard prints them (R128). Part 02 is the complete list of the words the window
shows, and is the test: a line on screen that 02 lacks is a defect.

Example: part 02.

### 0.2.15 The form factor decides, never the operating system

Phone, tablet and desktop each have one behaviour, written once and keyed on the form factor and platform facts (a
hardware keyboard, a system clock) (R013, R014, R017). Only OS conventions are translated: Command-Q's hide is Alt+F4
on Windows (R163).

Example: the whole window, per platform (part 03).

### 0.2.16 The server decides; the window is a portal

What affects the AIs (sessions, accounts, models, effort, transcripts, the server's queue) is decided on the server.
The window sends inputs and shows what comes back; its own state is what is being prepared to send and its visual
preferences (R029). The server and the wire know sessions, never tabs. The prompting keys read the server's state
alone (glossary, "Working").

Example: the keys in the prompt (see 5.7).

### 0.2.17 Everything in a session's output window belongs to that session

Every piece of state shown in a session's output window is that session's own (R216, R224): the knight rider bar's
sweep, position and lamp count, the scroll position (following the end, or where it stood), the selection, find (the
bar and its query), folds (the notices whose details are open), the cursor, and the bubbles waiting above the prompt:
the held bubble, the sending ones and the sent and unread ones. A person can queue in one session, switch to another
and queue there, switch back and forth, and each session's queue stays in it, and each sends to its own session.
Switching to another session and back restores each exactly as it was; a session the tab never showed starts at its
end with nothing open and no find bar. A session that is archived takes its state with it. Only the prompt window is
separate and not covered by this principle (R216): the prompt field and its draft keep their own keying, as part 05
describes.

Example: the knight rider bar (see 6.2) and the transcript column (see 4.2).

## 0.3 The AI vs human colour scheme

Colour says whose a thing is and what state it is in (R030):

- **Light blue is the AI**: at work, its work lines, messages between AIs, account switches, compactions (R036, R038,
  R039).
- **Orange is the person**: the caret, the held bubble's outline, a modal taking input, the goal (R031, R110, R115).
- **Grey is stopped** (0.2.4). **Red is broken**: a down cursor, the out-of-credits bubble (R033, R102).
- **Neutral** otherwise: dark fills and bubbles, white and light grey text (R040). The app icon is a blue N on an
  orange wave.

Build this: the AI's work lines are the AI's light blue; `transcript_style.message_inks` ships empty; the sign-in card,
being the account picker (R122), takes the cards' fill, its email in the AI's light blue (R041).

| key | meaning | part |
|---|---|---|
| `transcript_style.scanner_ink` | AI: the scanner's lit lamps (unset: the selected tab's fill) | 06 |
| `ui_style.cursor_busy_bright_*` | AI: a session's light at work | 06 |
| `transcript_style.command_ink`, `.tool_inks.*`, `.bus_ink`, `.switch_email_ink` | AI: work lines, messages between AIs, a switch's email | 04 |
| `ui_colors.switch_*`; `transcript_style.compaction.*` | AI: the switch and compaction bubbles | 03, 04 |
| `tab_style.selected_fill`; `account_menu.hover_fill`, `.mark_ink`; `message_card.email_ink` | AI (shared): selected tab, lit menu row and mark, sign-in email | 03, 07 |
| `prompt_style.caret_ink` | Person: caret, held outline, modal outline, goal outline | 05 |
| `transcript_style.person_ink` | Person: text in their sent bubble | 04 |
| `prompt_style.fill` | Stopped: the idle cell and every stopped light; the lost outline's stroke | 05 |
| `ui_style.cursor_down_*`; `ui_colors.credits_*` | Broken: the red cursor; the out-of-credits bubble | 06, 03 |
| `ui_colors.background`, `.control_*`, `.clock_ink`, `.connecting_ink`, `.table_highlight_ink`; `transcript_style.panel_fill`, `.fill`, `.ink`, `.notice_ink`, `.status_ink`, `.code_fill`; `message_card.fill`, `.ink`; `tab_style.fill` | Neutral | 03, 04, 07 |
| `ui_colors.find_match`, `.find_current` | Outside the scheme: find matches | 03 |
| `ui_style.cursor_working_*`, `cursor_lost_*` | Session menu lights in v1.0.35 (orange working, solid grey lost); unused once 0.2.4's target aligns them with the state cursor | 06 |
| `ui_style.cursor_idle_*`, `cursor_busy_dim_*` | Unused by vanilla | 06 |

The stopped grey has no key of its own: it is shared with `prompt_style.fill`.

## 0.4 Why Starlark for the UI

The owner asked why the UI's behaviour lives in Starlark (R188):

1. **Live without a build.** A person asks an AI, and the change takes effect with no build, deploy or restart (R194,
   R195). The prompting rules are client policy so they change live; C++ gives the abilities (R196).
2. **A small, stable binary** while look and behaviour move (R190, R191, R192).
3. **Safe for an AI to edit.** A script gets its inputs as arguments and has no filesystem, environment, network or
   process access, so an edit can be compiled, validated, refused whole with the last good kept, logged and undone.
   Client decisions work with the server offline.
4. **Consistent.** One generic C++ builder per kind of thing: a new modal, menu or bubble is declared, never coded
   (R113, R189).
5. **A fork's own nexus without C++**: its tab types, groups, shortcuts and handlers are its Starlark and JSON; the
   sprint tab, the AIs and the terminals are configuration, not hardwired.

The cost stays off the hot path: plain typing runs no Starlark (R023); the policy's `prompt_key` decides the Enter
keys on the press, on the frame thread (0.2.1).

## 0.5 Customizability principles

### 0.5.1 Everything is data; code holds only the default

Every value and rule comes from config or Starlark (R193, R192). C++ holds a fallback for when no policy is loaded, and
the mechanism that draws or plays what policy says. Values still in C++ are "(fixed)" in their parts and in the
appendix "Fixed values index", the work left before the whole window is the person's.

### 0.5.2 A change is live at once, by asking an AI

A person changes their window by talking with their AI; slash commands and keys are for using nexus, and there are no
settings screens (R197). A change is live (glossary; part 01); with nothing animating, the frame that shows it is the
next one anything asks for. `overlay_blur`, `overlay_accessory`, the initial `window_width` and `window_height`, and
`overlay_hotkey` take effect at the next launch. An AI changes the UI through the server's MCP tool, never by running a
program (R204, R203). The owner's requests change vanilla's defaults in the repository (R199).

Example: how a change goes live (see 1.6).

### 0.5.3 The person's layer sits over the shipped defaults

A person's changes live in their layer (glossary), merged over the shipped config, which is never written. The window's
validator checks each change first. A value it cannot take is refused with the reason and the last good stays. Nothing
in the window shows the refusal: the reason goes to the log and to the AI that asked for the change (with no
requester, to the log only), and it is tried again when its files change (R200, R220; verdict wording in part 01). Every change
is logged (when, who asked, which AI, from what to what) and undone one step at a time.

Example: undo and history (see 1.7).

### 0.5.4 What is locked, and what is only a default

The owner's rules are not locked text; a change to vanilla keeps every behaviour he set unless he rules otherwise
(R201). "Prompts and sending" and its "Stopping" item are LOCKED for vanilla's defaults (R043, R044). Defaults such as
the hotkey-only window are not locks (R005, R018). The `nexus_ui` tool refuses a change to the locked keys listed in
1.8, as well as an invalid value (R222); a fork may change the list.

Example: what is locked (see 1.8).

### 0.5.5 All UI is declared in Starlark over standard C++ builders

Each kind of thing (modal, menu, bubble, bar, indicator, cue) has one generic C++ builder; Starlark declares each
instance's words, rows, order, colours, keys and sounds (R189, R113, R198). Adding a confirm, a menu or a bubble is a
Starlark edit. The help sheet's groups, the command table and the bindings are Starlark already; every modal is the
selection dialog or the rounded modal, the ones with a field included (R229, superseding R202's wait for v2; Build
this: finish migrating the remaining toolkit dialogs off `prKitDialog` per 0.2.5).

Example: the modal declared in `window.star` (part 07).
