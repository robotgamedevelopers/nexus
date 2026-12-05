# UI specification: vanilla nexus as it works today

The goal, in the owner's words (Glenn, 2026-12-05 (live, to Rowan)): "The goal for nexus to be a starting point for people to customize
their own UI and workflow exactly how they like it."

This is the specification of vanilla nexus: the client window as this repository ships it, with the defaults in
`policy/rules/config.json`, the shipped client Starlark (`policy/rules/client.star`, `policy/rules/client/*.star`) and
the C++ defaults where nothing else supplies a value. It is the contract for nexus's own defaults and the reference
later changes are checked against. A fork or a person's customization may change any of it freely; nothing here is a
rule a customization keeps.

It describes the build that is live today: tag `v1.0.19` (commit 8ed00239, 2026-12-04). Line numbers are v1.0.19's
unless a line says otherwise. Changes merged to `main` after v1.0.19 are noted under "Merged, not yet live" where they
touch what is described. A Starlark or `config.json` change after v1.0.19 may already be live by the client's hot
reload; where that cannot be told, the spec says so.

## How to read it

- Each part leads with prose: what a thing is, why it exists, what the person sees, hears and does, and which keys
  reach it. Exact values follow in tables with the columns `key | value | source | configurable`.
- Each value is written once, in the part that owns it (the ownership map is in
  [00-principles.md](ui-spec/00-principles.md), "How to read this spec"). Other parts name the key only, or write
  "(value in <part>)". A check can compare every table row against `config.json`, `window.star` and the cited C++
  line mechanically.
- "configurable: <key>" names where a person changes a value. "not yet configurable (C++ at file:line)" marks the work
  that remains toward the goal.
- Owner rulings are quoted with their dates; the newest ruling on a point is the one stated.
- Every part ends with four lists: **Disagreements** (live code against the owner's newest ruling, or copies of one
  value that differ; each states which value the shipped policy supplies), **Merged, not yet live**, **Not yet
  configurable**, and **Undetermined** (what the code in this repository does not say, mostly Prax internals, with
  where it was looked for).

## Parts

| Part | Covers |
|---|---|
| [00 Principles](ui-spec/00-principles.md) | purpose; the rules that hold across the whole window, each with the owner's words and how to check it; the AI vs human colour scheme; why Starlark for the UI; customizability principles |
| [01 Customizing](ui-spec/01-customizing.md) | how an AI changes nexus for its person: the layers, the `nexus ui` verbs, validation, refusal, going live, undo, what is locked, three worked examples |
| [02 Words, part a](ui-spec/02-words-a.md) | every person-visible sentence: sign-in, lock, accounts, model and effort, sessions, prompt, attachments, notices, server lines |
| [02 Words, part b](ui-spec/02-words-b.md) | find, secrets and vault, server and connection, service tabs, dashboard, terminals, phone and voice, notifications, launch errors, commands, help sheet, clock |
| [03 Chrome, part a](ui-spec/03-chrome-roles-glyphs-a.md) | the whole window per platform, the overlay, `--windowed`, phone and tablet, canvas and palette, the tab strip, the clock, corner radii |
| [03 Chrome, part b](ui-spec/03-chrome-roles-glyphs-b.md) | faces and text roles, type and line metrics, glyphs and icons, `src/style.h` |
| [04 Transcript](ui-spec/04-transcript.md) | the conversation column: bubble kinds, Markdown, data cards (`/usage`, `/info`), hide mode and visibility, find matching, whole-window lines |
| [05 Prompt entry](ui-spec/05-prompt-entry.md) | the feel of the application: the prompt box, typing, the bubbles above it (sending, queued, held), balance, the locked prompting and sending table, queue and steering |
| [06 Knight rider bar](ui-spec/06-knight-rider-bar.md) | the feel of the AI: the state cursor and scanner, every state, the sweep, glow, the nudge, feedback without poking |
| [07 Cards, part a](ui-spec/07-cards-menus-bars-a.md) | what every modal shares; every card and dialog, the help sheet |
| [07 Menus and bars, part b](ui-spec/07-cards-menus-bars-b.md) | session menu, account menus, pickers, phone list, find bar, terminal key row, attachment tray, voice controls |
| [08 Indicators, motion, scroll](ui-spec/08-indicators-motion-scroll.md) | connecting pulse, glyph birth, person flash, the overlay's show and hide, scrolling and touch |
| [09 Sound](ui-spec/09-sound.md) | what nexus sounds like, the cue format and synth, every slot, the event-to-cue map, mute, platform audio |
| [10 Keys and behaviour, part a](ui-spec/10-keys-behaviour-a.md) | how keys are read, keys by surface, focus and dismissal |
| [10 Keys and behaviour, part b](ui-spec/10-keys-behaviour-b.md) | slash commands, window actions, limits, notifications, launch and the overlay |
