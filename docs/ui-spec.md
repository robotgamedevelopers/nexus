# UI specification: vanilla nexus

The goal (R018): nexus is a starting point for people to customize their own UI and workflow exactly how they like it.

This is the specification of vanilla nexus: the client window as this repository ships it, with the defaults in
`policy/rules/config.json`, the shipped client Starlark (`policy/rules/client.star`, `policy/rules/client/*.star`) and
the C++ defaults where nothing else supplies a value. It is the contract for nexus's own defaults and the reference
later changes are checked against. A fork or a person's customization may change any of it; nothing here is a rule a
customization keeps.

## Which version to follow

The December 21, 2026 baseline is [v1 main at 73f5e722b](https://github.com/robotgamedevelopers/nexus/tree/73f5e722b),
including the three changes after v1.0.80. Match the behavior people have in v1 first. Carry forward a
different target when Glenn has explicitly chosen it. Keep an unresolved difference open until he decides.
The [parity roadmap](v2-parity-roadmap.md) lists the work in implementation order.

The body describes the intended vanilla window. “Build this” records earlier design targets and
“Not determined” marks an open question. Read either with the [December decisions](#decisions-on-december-21).
For current observations and remaining work in v2, use the comparisons below.

| Parts | Comparison |
|---|---|
| 00, 01, 11 | [Principles, customization and toolkit](parity/customization.md) |
| 02 | [Words and messages](parity/words.md) |
| 03, 09 | [Chrome and sound](parity/chrome.md) |
| 04 | [Transcript, Markdown, cards and Find](parity/transcript.md) |
| 05 | [Prompt entry, holding and sending](parity/prompt.md) |
| 06, 08 | [Activity, motion and scrolling](parity/activity.md) |
| 07 | [Cards, menus and bars](parity/cards.md) |
| 10 | [Keys and commands](parity/keys.md) |

The rulings preserve the owner's original wording. “Where v1.0.35 differs”, “Fixed values index” and
“Sources” keep their historical line references to v1.0.35 (ac4191e3), Prax 77764d7c or the marked
updates through v1.0.52. Later changes, including [silent delivery of late replies](ui-spec/02-words.md)
and one tab step per press, take precedence over the older examples. See [conformance](ui-spec/appendix-conformance.md)
for the checks and [release history](v2-v1-coverage.md) for provenance.

## Decisions on December 21

Glenn settled these ten points for the vanilla window. They supersede conflicting earlier targets.
The [parity roadmap](v2-parity-roadmap.md) tracks implementation.

| Area | Behavior |
|---|---|
| [Math](ui-spec/04-transcript.md) | Keep the 17 single-symbol aliases from v1. |
| [Thematic breaks](ui-spec/04-transcript.md) | Draw a rule across the available message width. |
| [Find and hide mode](ui-spec/04-transcript.md) | Search only visible text. With Command-H hide mode on, the server sends only visible transcript content. |
| [Out of credits](ui-spec/06-knight-rider-bar.md) | Idle shows red in the transcript and session menu. Trying shows blue. |
| [Connection loss](ui-spec/06-knight-rider-bar.md) | Keep v1's solid grey menu dots. The window reports loss of the shared link. |
| [Help](ui-spec/07-cards-menus-bars-a.md) | Keep Help modal. Escape dismisses it. |
| [Session menu](ui-spec/07-cards-menus-bars-b.md) | Escape restores the tab and session shown when the menu opened. |
| [Logout](ui-spec/02-words.md) | Use “logs out” in the argument error. |
| [Account preview](ui-spec/11-toolkit.md) | Move only the highlight until confirmation. |
| [Close](ui-spec/10-keys-behaviour-b.md) | Remove the legacy confirmation command. Keep `/close` and `/close all`. |

## How to read it

- Each part leads with prose: what a thing is, why it exists, what the person sees, hears and does, and which keys
  reach it. Values follow in `key | value` tables. Each value is written once, in the part that owns it.
- "configurable: <key>" names where a person changes a value. "(fixed)" marks a value a person cannot yet change; the
  appendix "Fixed values index" lists every one with its place in the code.
- The owner's words appear once, in the appendix "Rulings"; the body cites them by ID, such as (R057).
- Sections are numbered N.M, N being the part. The appendices "Sources" and "Conformance" are keyed by those numbers.

## Parts

| Part | Covers |
|---|---|
| [00 Principles](ui-spec/00-principles.md) | the rules that hold across the whole window; the AI vs human colour scheme; why Starlark; customizability |
| [01 Customizing](ui-spec/01-customizing.md) | how an AI changes nexus for its person: layers, tools, validation, going live, undo, worked examples |
| [02 Words](ui-spec/02-words.md) | every sentence a person can read, by surface |
| [03 Chrome](ui-spec/03-chrome.md) | the whole window per platform, the overlay, tab strip, clock, theme, text roles, glyphs |
| [04 Transcript](ui-spec/04-transcript.md) | the conversation: bubble kinds, Markdown, data cards, hide mode, find |
| [05 Prompt entry](ui-spec/05-prompt-entry.md) | the feel of the application: the prompt, the bubbles above it, balance, the prompting and sending table |
| [06 Knight rider bar](ui-spec/06-knight-rider-bar.md) | the feel of the AI: the state cursor and scanner, states, sweep, glow, nudge, feedback without poking |
| [07 Cards](ui-spec/07-cards-menus-bars-a.md) | what every card shares; each card, dialog and modal; the help sheet |
| [07 Menus and bars](ui-spec/07-cards-menus-bars-b.md) | session menu, Load, account menus, pickers, phone list, find bar, key row, attachment tray, voice |
| [08 Indicators, motion, scroll](ui-spec/08-indicators-motion-scroll.md) | connecting pulse, glyph birth, person flash, the overlay's show and hide, scrolling |
| [09 Sound](ui-spec/09-sound.md) | what nexus sounds like, the cue format, every slot, the event-to-cue map, mute |
| [10 Keys](ui-spec/10-keys-behaviour-a.md) | how keys are read, keys by surface, focus and dismissal |
| [10 Commands and behaviour](ui-spec/10-keys-behaviour-b.md) | slash commands, window actions, limits, notifications, launch |
| [11 Toolkit](ui-spec/11-toolkit.md) | what the window relies on from its UI toolkit, described so it can be rebuilt without it |

## Appendices

| Appendix | Holds |
|---|---|
| [Rulings](ui-spec/appendix-rulings.md) | the owner's words, once each, with dates and IDs; the newest on a point wins |
| [Where v1.0.35 differs](ui-spec/appendix-differs.md) | one line per place the live build differs from the target, including stale copies of values |
| [Fixed values index](ui-spec/appendix-fixed-values.md) | every value a person cannot yet change: the remaining work toward the goal |
| [Sources](ui-spec/appendix-sources.md) | the code behind each section |
| [Conformance](ui-spec/appendix-conformance.md) | how to check each section |

## Glossary

These words mean the same in every part, and no part redefines them. Where the code's names differ, the code name
follows in brackets.

### Prompting and sending

The LOCKED "Prompts and sending" table in AGENTS.md wins (R043). Its words, exactly:

- **The prompt**: "the box at the bottom where the person types. Its text is the draft."
- **Queued** (the **held** bubble): "A queued bubble (the held bubble): text the person pressed Enter on. It sits
  above the prompt with an orange dashed, marching outline, not sent. Several Enters add lines to it." Queued and held
  are one thing. It is in the window only, one per session, and is kept on disk (R216, R224).
- **Sent**: "given to the server. A sent bubble has no outline. If the AI is working, what was sent waits on the
  server, unread, until the AI reads it or the person interrupts." There are "exactly two looks, queued and sent".
- **Working**: "the AI's turn is open (the knight rider sweeps)". **Idle**: "it is not". For the keys this is the
  server's state alone, never the pressed look.
- **The nudge**: "the nudge sound plus the knight rider's flash, dark, and sweep from the left. A real nudge also
  interrupts: the server takes what was sent and unread and the AI reads it now. A cosmetic nudge is the sound and the
  animation only, interrupting nothing."

Kinds of sent, which share the sent look:

- **Sending**: a sent message from the press until the server's state holds it. (`View::outgoing`)
- **Sent and unread**: a sent message the server holds while the AI works, not yet taken. This is the server's queue,
  never "queued". (`Tab::queue`)
- **Sent and read**: the person's entry in the transcript.

Never write "queued" for the server's queue. The code's `queue` and the `Queue` action both mean sent.

- **Release** (the policy's `release`): the held bubble, then any draft, is sent: how Enter on an empty prompt sends
  the held bubble, and how a full send sends. **Take** (`take_queue`): the LOCKED table's "the server takes what was
  sent and unread and the AI reads it now"; the real nudge is a take.
- **Full send**: one press that releases, then takes if held or sent-and-unread/in-flight bubbles are waiting
  (`Command-Enter`, PR #1063). **Force full send**: `Command-Shift-Enter`, sending and interrupting with or without a held bubble.

### Windows, cards and menus

- **Modal**: a card centred on the whole window that takes all input until it is dismissed, and that Escape dismisses
  with `sounds.cancel`. The help sheet, every dialog and every picker are modals. (`kModalKinds`)
- **Card**: the rounded box a modal or a notice is drawn in, centred on the whole window. A card with no cancel
  (Disconnected, the lock card, sign-in, a load failure) holds its tab, Escape does not close it, and it is not a modal.
- **Dialog**: a modal with fields or a question to answer: secret, server, account, logout, "Archive {session}?".
- **Picker**: a modal list to choose from (`accountSelector`): model, effort, account, Load (`choice_kind == "load"`). Pressing the model or effort key again steps to the
  next choice.
- **Sheet**: the help sheet, a modal over the whole window.
- **Menu**: a list that drops from its tab (the session menu, the account menu). It takes its keys while open and
  closes silently on Escape, restoring the state from before the preview. A menu is not a modal.

### The conversation

- **Tab**: one page in the tab strip: an AI, a dashboard, a terminal or an extension. **AI tab**: a tab showing one
  AI's conversation, its label the AI's name alone.
- **Session**: one conversation with an AI, kept by the server, with its own transcript, draft and turn. An AI tab
  shows one of its AI's live sessions at a time, chosen in the session menu.
- **Transcript**: the session's entries as the server keeps them: the AI's text, the person's sent messages, notices,
  bus messages and tool lines. The window shows it in the column above the prompt.
- **Run**: entries of one kind next to each other with nothing shown between them. A run of account switches, or of
  compactions, draws as one bubble, the latest. A run of tool entries is a work group. When a part means something
  else (in bubble balancing, a run is a paragraph's wrapped lines), it says so.

### The state cursor

- **State cursor**: the one mark under the last text of an AI tab that shows its session's state, from the server's
  state alone, except where "pending" says otherwise.
- **State cell**: the place the state cursor stands. Its left edge is the AI's text edge. Its row is pinned beside the
  person's bubbles while any wait at the foot.

The cursor states:

- **Idle, or stopped**: the turn is closed and the AI waits on nothing (no pending turn, driver/child work, queued
  turn/wakeable message, self-wake/`wakeRetry`, unreleased `nexus_own`, running/uncollected `nexus_ssh`, or active
  `/goal`). With credits available it draws one solid grey cell. See 6.3 for passive waits and Stop.
- **Busy**: a turn is open, starting, recovering, or stopping, or prompts/continuations/wakeable bus messages await. It
  draws the pulsing blue working strip.
- **Working**: the harness waits on tools or child agents, or any pending session operation (`self-wake` / `wakeRetry`,
  unreleased `nexus_own`, running/uncollected `nexus_ssh`, or active `/goal`, R239). It draws pulsing blue, identical to
  busy.
- **Down**: broken. The driver crashed or will not start, there is no login, the last turn ended in an error, or a
  limit waits on the person's choice. It draws one steady red cell.
- **Lost**: the window has lost its server, or no state holds the session. The transcript cursor is hollow grey.
  The menu keeps the solid grey dot. The link is shared across sessions.
- **Out of credits** means the account has exhausted its available allowance. At rest the cursor and
  session-menu light turn red. A prompt press or retry turns them blue immediately. The credit bubble
  explains the idle state and disappears during a retry.
- **Pending**: the window's own look ahead of the server. A prompt just sent, or a new session just asked for, shows
  busy from the press until the server's state holds it. Pending never shows grey.

### The knight rider bar

- **Knight rider bar**, or **scanner**: the state cursor while the AI works. It is a row of lamps that a light sweeps
  across left to right and back, folding into the single grey cell when the AI stops.
- **Lamp**, or **pip** (the owner's word): one rounded block of the bar, the size and shape of the caret. There is one
  pip per active agent.
- **Head**: where the sweeping light is centred. **Afterglow**: the light a lamp keeps after the head has passed.
- **Caret**: the orange mark in the prompt. It is a one-pip lamp pulsing half a cycle out of phase with the bar.

### Values and customizing

- **Vanilla**: nexus as this repository ships it: `config.json`, the shipped client Starlark, and the C++ defaults
  where neither gives a value. A fork or a person's customization may change any of it.
- **Layer**: one level of what the window draws from, each over the one below:
  1. the packaged rules (vanilla);
  2. an applied bundle, which replaces them whole;
  3. the person's layer of values (`ui-layer.json`), merged over the bundle's config;
  4. the window's own saved preferences (tab order, text scale, quiet, hide mode).
- **Live**: a change in effect with no build, relaunch or restart. The window's policy reader checks for changes every
  250 ms and compiles off the frame thread, and the next frame drawn after that uses the change whole.
- **(fixed)**: a value in the C++ that no key changes yet. **configurable: `key`**: the key that changes it.
- **k**: the text scale. It is `1 + steps × ui_style.zoom_step`, held between `zoom_min` and `zoom_max`, where steps
  are the person's zoom and the start is `default_zoom_desktop` or `default_zoom_mobile`. Every length written
  "× k" is multiplied by it.
- **Role**: a named text style (Body, Strong, Title, Meta, Mono and others), each with a size, line height, weight and
  face.
- **Tone**: a named ink a role is drawn in: chat, person, notice or status.
