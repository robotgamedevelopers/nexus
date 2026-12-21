# 09 Sound

This part describes every sound the vanilla nexus window makes: what nexus sounds like, how a cue is described and
made into samples, each cue (a "slot") in words and then in values, which event plays which slot, how a cue is played
on each platform, and the switches that silence it. Keys, menus, modals and the prompt belong to other parts (05, 07,
10); they are named here by key or by part. Every `sounds.*` value of the spec is written here and nowhere else.

**Terms.** A **cue** is one short sound, described by numbers (pitches, length, level) and computed when it plays;
nothing is recorded or read from a sound file. A **slot** is the named place the window looks a cue up, such as
`sounds.tab`; each slot plays on its own events. A **glide** is a tone whose pitch moves in a straight line (in Hz).
**Struck** is a tapped-note level shape: a fast rise over the first tenth of the cue, then a fall to nothing at its end,
loudest (0.81 of the gain) a tenth of the way in. **Gain** is a cue's level, 0 to 1 of full scale; 0 is silent, 0.1 is
-20 dBFS. The **voice** is the one player that sounds every cue (9.6).

## 9.0 What nexus sounds like

Nexus is mostly quiet. It makes no sound while an AI works, thinks or answers, and none when a reply arrives. Its
sounds answer the person's own hands: a press, a click, a tab change, a send, a close. Three sound without a press: a
slow swell when the window launches on the desktop, a bright rising fanfare when an account finishes signing in, and the
send blip when a prompt the person sent from another device shows in the transcript.

Every cue is short and soft, 24 to 320 ms but for the 850 ms launch swell. Levels run from gain 0.012
(the step tick, about -38 dBFS) to 0.12 (the sign-in fanfare, about -18 dBFS), well under a system alert. Each cue is a
synthesized tone, mono, the same on both speakers, pitched in the middle of the keyboard (185 to 1660 Hz). Rising means
"yes, something happened or opened" (confirm, open, dialog, send, ready, startup, nudge, new session). Falling means
"away, back, gone" (close, tab, discard, copy, step). The close of a session is a high bell then a low tone; backing
out (cancel) is a thin flat tone that never lands, because nothing was done (R178, R181).

A new cue never waits: it starts on the press, before the work it starts (R022, R023), and the cue still sounding fades
out under it in 5 ms. One press makes one sound. A held session-menu arrow can move through several rows, with a step for
each move (9.5). A burst of presses is ducked to avoid crackle (R175, 9.6).

The system's notification sound is the platform's own, never a nexus cue (9.9).

## 9.1 How a cue's value reaches the window

The shipped policy hands the window the config's `sounds` object whole, so the cue the window plays for a slot is the
`config.json` entry of that name, or a person's layer over it (01). Changes are live; `sounds` is not locked (01).

The window resets every slot to its built-in default, then reads each slot by name. A slot the object leaves out keeps
its default; a field a slot leaves out keeps the field's default (9.2). Names the window does not know (another slot,
another field) are ignored, so a misspelt slot silences nothing. A value out of range, a `sounds` that is not an
object, or a slot that fails to resolve to an object invalidates the answer. The window keeps its last good policy (01).
A slot can name another entry directly when that entry is an object. Alias chains are invalid.
The built-in default of every slot is silent (gain 0), except `copy` (9.4); if `sounds.select` is omitted from
`sounds`, it falls back to `sounds.tab` (`window_app.cpp:859`). The desktop reads the policy once before the
window runs, so even the launch cue uses `config.json`.

Build this: `config.json` carries `sounds.copy` with the values in 9.4, so no cue's shape lives only in the binary
(R191, R193).

## 9.2 The cue format

A cue is one **part**, or two to four parts played in a row. A part's fields:

- `from_hz`, `to_hz`: the pitch at the start and at the end.
- `duration_ms`: the length.
- `gain`: the level, 0 to 1. A gain of 0 plays nothing and opens no output.
- `notes`: 1 for one glide. With 2 to 4 the part is that many equal notes in a row instead, each struck on its own, the
  pitch stepping evenly from `from_hz` (first note) to `to_hz` (last); the level is 0 at every note's edge, so steps
  never click. Two equal pitches make a double tap.
- `synth`: false for a pure sine; true for the bell-like synth timbre (9.3).
- `attack_ms`, `decay_ms`, `sweep_ms`, `noise`: any of these makes the part **shaped** (9.3); a shaped part has one
  note.
- `gap_ms`: silence before the part.

A cue of several parts is an object with `parts` alone: a list of 2 to 4 parts, each an object or the name of another
`sounds` entry that is one part, so two cues can share a part. Every part must be audible.

| key | value |
|---|---|
| (fixed) field defaults when left out | `from_hz` 440, `to_hz` 440, `duration_ms` 50, `gain` 0, `synth` false, `notes` 1, shape fields 0 or false |
| (fixed) `from_hz`, `to_hz` range | 40 to 8000 |
| (fixed) `duration_ms` range | 5 to 1500 |
| (fixed) `notes` range | 1 to 4, a whole number |
| (fixed) `gain` range | 0 to 1 |
| (fixed) `attack_ms` range | 0 to 100 (kept to tenths of a ms) |
| (fixed) `decay_ms` range | 0 to 4000 |
| (fixed) `sweep_ms`, `gap_ms` range | 0 to 1000 each |
| (fixed) parts in a cue | 2 to 4 |

On the way to the voice each part is packed into two 64-bit words: pitches round to whole Hz, lengths to whole ms, the
attack to 0.1 ms, the gain to 1/65535 (a gain above 0 never rounds to 0) (fixed). A part's length in samples is
`(gap_ms + duration_ms) * rate / 1000`, at least 1.

## 9.3 The synth

`t` runs from 0 to 1 over a part; the oscillator's phase starts at 0 for each part.

- **Plain** (`synth` false, `notes` 1, not shaped): a sine gliding linearly from `from_hz` to `to_hz` with the strike
  as its level: sample = `sin(phase) * strike(t) * gain`.
- **Notes** (2 to 4): the part is cut into equal notes, each with its own strike and its own fixed pitch.
- **Synth**: the sine becomes four partials. The ones at 1.501 and 2.008 times the pitch sit slightly off whole ratios,
  which gives the soft bell colour. A one-note synth part swells and fades (`sin(pi t)^2`, loudest at the middle) in
  place of the strike; with several notes each keeps its strike.
- **Shaped**: the level rises linearly over `attack_ms`, then falls exponentially to -60 dB `decay_ms` after the attack
  ends, and fades out over the part's last millisecond so it never clicks off. Without `sweep_ms` the pitch glides
  linearly; with it the pitch moves from `from_hz` towards `to_hz` exponentially, nearly there by `sweep_ms`, then holds
  (a drum's kick). With `noise` the part is seeded white noise, the same samples every time, and its pitches do
  nothing (a tick; Build this: pass `position - tone.gap` into `noiseAt` instead of `position` including `gap`,
  `ui_audio_cue.cpp:91`). `synth` gives a shaped part the partials too.

| key | value |
|---|---|
| (fixed) strike | `min(1, 10t) * (1 - t)^2` |
| (fixed) synth partials | `0.55 sin(p) + 0.25 sin(1.501 p) + 0.14 sin(2.008 p) + 0.06 sin(3 p)` |
| (fixed) one-note synth swell | `sin(pi t)^2` |
| (fixed) shaped fall | `exp(-6.907755 * s / decay)` (-60 dB at `decay`), end fade 1 ms |
| (fixed) sweep | `from + (to - from) * (1 - exp(-4 s / sweep))` |

## 9.4 The slots

The window has 21 slots (`tab` names `select`, so 20 sounds); what plays each one is in 9.5. In words, then values (every value below is configurable at its key):

- **`startup`**: a synth swell from F#3 up 19 semitones to about C#5 over 850 ms, loudest at the middle, so it has no
  attack click. Warm and soft.
- **`open`**: a struck sine from D#4 up almost an octave and a half to G#5 in 145 ms: quick, bright, upward.
- **`close`**: the mirror of `open`, longer and lower: F5 falling 18 semitones to B3 in 165 ms.
- **`select`**: the generic selection sound, the "bloop": a short struck tap falling F5 to C5 in 42 ms (R217).
- **`tab`**: the name `"select"`: a tab selected plays the generic selection sound (R217).
- **`step`**: the smallest cue: G#6 falling a little to F#6 in 24 ms at about -38 dBFS.
- **`confirm`**: a struck sine rising a minor sixth, D5 to A#5, in 80 ms: "done".
- **`cancel`**: a thin flat 285 Hz tone of 30 ms (an octave under the middle of the new-session note) that rises over
  12 ms and dissolves, softer than every other press cue, so backing out never sounds like something was done (R178).
- **`dialog`**: like `confirm` but lower and shorter, A#4 to D#5 in 70 ms: "look here".
- **`send`**: a quiet struck blip rising C5 to F5 in 65 ms.
- **`hold`**: silent as shipped; only its gain is set, so a person can give it a sound.
- **`nudge`**: two struck sine notes of 110 ms, E5 then B5, a rising "hey, look" double knock (`scanner_nudge_seconds`
  `0.3` + `scanner_nudge_dark_seconds` `0.055` in 06 totals 355 ms; `0.22` is only the unused fallback default on
  `struct ScannerNudge` in `scanner_glow.h`).
- **`discard`**: the shortest flick, F#5 falling to B3 in 24 ms, quiet: a swipe away.
- **`ready`**: the loudest and widest: C#4 rising two octaves to C#6 over 320 ms, heard across the room.
- **`copy`**: a quiet struck flick falling 21 semitones, G6 to B4, in 32 ms.
- **`session_close`**: iconic and distinct from every other cue, never the overlay's `close` (R180): a short soft synth
  bell at 590 Hz (50 ms), then a plain tone an octave down falling 300 to 270 Hz (60 ms), 110 ms in all, high then
  unmistakably low (R181).
- **`session_new`**: one short rising note, 500 to 650 Hz over 60 ms with a 6 ms rise, and no click before it (R182,
  R183).
- **`modal_open`**: the close cue's first part, so backing out of the question has something to answer.
- **`session_menu_open`**: the step tick's values, so the menu opens with the tink, never the overlay's open (R184).
- **`menu_open`**, **`menu_close`**: no entry, so silent (R187).

| key | value |
|---|---|
| `sounds.startup` | `from_hz` 185, `to_hz` 555, `duration_ms` 850, `gain` 0.11, `synth` true |
| `sounds.open` | 310, 820, 145 ms, 0.11 |
| `sounds.close` | 680, 245, 165 ms, 0.09 |
| `sounds.select` | 710, 510, 42 ms, 0.07 |
| `sounds.tab` | `"select"` (the same sound by name) |
| `sounds.step` | 1660, 1440, 24 ms, 0.012 |
| `sounds.confirm` | 580, 920, 80 ms, 0.09 |
| `sounds.cancel` | 285, 285, 30 ms, 0.05, `attack_ms` 12, `decay_ms` 15 |
| `sounds.dialog` | 465, 620, 70 ms, 0.07 |
| `sounds.send` | 520, 690, 65 ms, 0.045 |
| `sounds.hold` | `gain` 0 |
| `sounds.nudge` | 660, 990, 220 ms, 0.053, `notes` 2, `synth` false |
| `sounds.discard` | 750, 250, 24 ms, 0.045 |
| `sounds.ready` | 285, 1140, 320 ms, 0.12 |
| `sounds.copy` | 1600, 480, 32 ms, 0.04 |
| `sounds.session_close` | `parts`: {590, 590, 50 ms, 0.0207, `synth` true, `attack_ms` 1, `decay_ms` 45}, {300, 270, 60 ms, 0.0292, `attack_ms` 3, `decay_ms` 70} |
| `sounds.session_new` | 500, 650, 60 ms, 0.08, `attack_ms` 6, `decay_ms` 90 |
| `sounds.modal_open` | 590, 590, 50 ms, 0.0207, `synth` true, `attack_ms` 1, `decay_ms` 45 |
| `sounds.session_menu_open` | 1660, 1440, 24 ms, 0.012 |
| `sounds.menu_open`, `sounds.menu_close` | no entry (silent) |
| `sounds.chick` | `noise` true, 8 ms, 0.09, `attack_ms` 0.2, `decay_ms` 5: a tick no slot plays, kept as a part a cue may name |

Values without names are `from_hz`, `to_hz`, `duration_ms`, `gain`, in that order.

## 9.5 The event-to-cue map

Which event plays which slot. Each distinct event has its own slot, so a person can re-voice or silence any of them by
its slot. The window plays a cue once per action. Server echoes are silent (R022, R175).
Key repeats are silent except when they move the session-menu light. Every row is also silenced by its gain 0 and by 9.8.

**Overlay and launch** (desktop; their look is 08):

| event | condition | slot |
|---|---|---|
| launch | the overlay window was made and its hotkey registered (on Linux, or the `--toggle` listener started); a failed registration, and `--windowed`, play nothing | `startup` |
| the overlay shows | every show, a show that turns back a hide still fading out included; not `--windowed` | `open` |
| the overlay hides | it had been shown to the person; not `--windowed` | `close` |

**Prompt and sending** (the LOCKED table, 05):

| event | condition | slot |
|---|---|---|
| every nudge: empty Enter (real or cosmetic), Command-Enter on nothing (`queued == 0`) or `queued > 0` (`#1063`), every full send (`held` or `queued > 0`) and force full send | an AI tab; every press; never a send blip as well (R047, R053) | `nudge` |
| Enter on text joins the held bubble | `hold_on_enter` on | `hold` (silent) |
| a send that goes: empty Enter with a held bubble; Command-Enter with text (nothing held and nothing sent and unread); a send with `hold_on_enter` off; `/goal <text>`; ready attachments alone | an AI tab, not a nudge, and the window did not refuse it | `send` |
| a person's prompt shows in the transcript | connected; not already blipped on this window's press, and not the merged prompt of a take | `send` |
| the composer is cleared (`clear_draft_keys`) | the draft, held bubble or attachments were not empty | `discard` |

Window commands (`/quiet`, `/loud`, `/help`, `/name` and the rest, 10) and a refused send make no sound. Each prompt
this window sends is counted so its echo is silent; after a take, the merged prompt that follows is silent too, the
nudge having been its sound.

**Tabs and sessions:**

| event | condition | slot |
|---|---|---|
| the person changes the selected tab: a tab key, a number, a click, the touch tab list | the selection moved, including wrapping past either end, and the tab left still exists (R185, 3.7.3) | `tab` |
| a tab closes: Command-W on a terminal's or another closable tab | once, on the press, before the close; the tab then selected plays no `tab` | `session_close` |
| Enter on "Archive <session name>?" (the card has no buttons; R221) | once, on the press; its `accept_cue` `"select"`, alone: no `session_close`, `confirm` or other cue beside it (R217) | `select` |
| an AI session closes without a question: a clean session archived at once, or Command-W on a new session's page | once, on the press (R180) | `session_close` |
| "Archive <session name>?" shows | its `open_cue`; asking is otherwise silent | `modal_open` |
| Command-N (also from the open session menu) or `/new` makes a new session | once before creating. Repeats, a second press during creation and server echoes are silent (R182) | `session_new` |
| `/close` in an AI tab with two or more live sessions | once before closing, even when dirty. On the last session use the `/clear` path instead | `session_close` |
| an account finishes signing in | it needed sign-in in the last state and does not now | `ready` |

Not determined: whether `/close confirm` (a server command the server may refuse) plays the close cue; R180 names every
session close.

**Copy:**

| event | condition | slot |
|---|---|---|
| copy an image | on successful copy, together with the white flash (#1098) | `select` |
| copy of the selected AI text, the transcript's pointer selection, a quote in the prompt (copy or cut), or `copy_message_keys` | the clipboard write succeeded; not a repeat | `copy` |

**Modals** (07). Build this: every modal plays the same pair of cues, chosen by no modal (R179), and every selection
dialog sounds as the model picker does (R229). (In v1.0.35, `dismissModal` on Escape ignores `cancel_cue: false`;
outside/close clicks on `askCard`, `secretDialog`, `serverDialog` and `accountDialog` omit `sounds.cancel`; `login:`
and `accountRows` popover picks and current-row `accountDialog` picks omit `sounds.confirm`; and `VaultPage::Names`
and `accountDialog` omit `sounds.step`/`dialog`.)

| event | condition | slot |
|---|---|---|
| back out of any modal: Escape, or a press outside a rounded modal (the help sheet; the selection dialogs: selector cards, pickers, Load, the accounts list, the vault's names; the rounded modals: ask card, the vault's other pages, server dialog, policy modals) | a modal with a cancel; not a repeat; no input method composing (R177) | `cancel` |
| accept in any modal: Enter on a policy modal (/logout's question), the server dialog's Enter, a secret given; a pick in any selection dialog (a load in Load, a vault name opened, a pick in the accounts list, a model, effort or `/account` pick); an account popover pick | a modal whose `accept_cue` is `"select"` (archive) plays `select` instead (R217); an action with its own cue (`own_cue`) plays only that | `confirm` |
| a selection dialog (selector card, picker, Load, accounts list, vault names), the account popover or the ask card appears | the first frame it shows | `dialog` |
| the lit row of a selection dialog or the account popover moves | the card was already showing and the light moved (R185) | `step` |

The help sheet opening, the lock card and the Disconnected card play nothing; a card with no cancel plays nothing on
Escape.

**Menus under an AI's tab** (07):

| event | condition | slot |
|---|---|---|
| the session menu opens: a click on the selected AI tab with two live sessions or more, or Command-Up/Down | not when it follows a Command tab key (that key's own cue is the one) | `session_menu_open` (R184) |
| its light moves, by key or pointer | the light moved (R185), including held Up or Down when `ui_flags.session_menu_repeats` is true. The keys wrap at the ends (R227), so only a one-row menu or the pointer staying on its row moves nothing | `step` |
| a pick: Enter, a click or a lift on a row | every pick, the shown session and a one-row menu included (R186) | `confirm` |
| Escape out of it | | `menu_close` (silent, R187) |
| the touch account menu opens (double-tap) | iOS and Android (silent unless configured; never the overlay's `sounds.open`, `view.cpp:10377`) | `menu_open` |
| its lit row changes | the finger moved to a new row | `step` |
| another account picked | a key's row plays its binding's cue; the sign-in row opens the `/account` card | `confirm` |

The session menu opens with the tink, steps only on a move, sounds every pick and is silent on Escape (R184 to
R187). A key the open session menu passes on (Command-N, Command-W, tab keys) plays its own cue.

**Silent events** include AI turn changes, arriving replies, repeats without a menu step, window commands without
a mapped cue, refused sends, Command-W where nothing closes and opening the help sheet.

## 9.6 Playing a cue

**The path.** A call site asks the view to play a cue; the lock screen check comes first (9.8), then the one sound
player all clients share: it drops the cue during a desktop restart's hand-over, sets the voice's quiet from the
selected conversation (9.8), and hands the cue on. The voice drops a cue whose gain is 0 or while quiet, else packs it
and wakes its worker thread (started on the first cue), which opens the platform output if none is open; the output's
render callback plays it.

**The voice.** One voice plays every cue:

- **Newest wins.** A cue asked for while another still waits to start replaces it.
- **Never waits.** A new cue starts at the next render callback (about every 10 ms); the cue sounding fades out under
  it over 5 ms (R175; Build this: preserve the interrupted cue's `duck_` gain during the 5 ms fade-out, omitted at
  `ui_audio.cpp:168-172`).
- **Ducking.** A cue that starts on silence plays at full level; one that starts while another sounds plays at 0.7 of
  the last start's level, down to 0.35: a burst plays at 1, 0.7, 0.49, 0.35, 0.35.
- **Mono**, the same sample on every channel, clamped to -1..1.
- **Stays open.** The output stays open after a cue ends, so the next press sounds at once (R176). It closes only on
  `/quiet` or when lost (a device change, sleep), and opens again on the next cue.
- **Lost output.** When no render comes for the stall time with a cue in hand, the output is let go and the newest cue
  not yet played goes to a fresh output, at most twice in a row, then it is dropped.
- **Refused output.** An output that will not start drops its cue; the next cue tries again. The first refusal of a
  streak and the recovery are each logged once to nexus.log.
- **Playback only.** Nothing touches audio input, so the system never asks for the microphone.

| key | value |
|---|---|
| (fixed) requested format | 48000 Hz, 2 channels |
| (fixed) cut fade | 5 ms (`rate / 200` samples) |
| (fixed) duck | 0.7 per overlap, floor 0.35 |
| (fixed) worker wait | 150 ms |
| (fixed) stall time | 300 ms |
| (fixed) replays | 2 |

Not determined: the delay from a cue's request to sound at the speaker (each platform's audio path; not measured).

## 9.7 Platforms

| platform | output |
|---|---|
| macOS | AudioQueue, 32-bit float, 3 buffers of 512 frames (about 32 ms at 48 kHz), at the default output's volume; chosen over the default-output unit, which made macOS ask for the microphone |
| iOS, iPadOS | the same AudioQueue; the audio session is Ambient, so cues mix with other apps' audio and follow the Ring/Silent switch (if setting it fails, one log line, and a cue may pause other audio) |
| Windows | the toolkit's WASAPI output: shared mode, event-driven, 20 ms buffer, float at 48000 Hz and 2 channels (converted by the system, so always that format), "Pro Audio" thread priority (11.15); at the default output's volume |
| Linux | PulseAudio's simple API (app "nexus", stream "ui sounds"; PipeWire serves it through pipewire-pulse), else ALSA (device "default", `libasound` stderr silenced), both loaded at run time, 480-frame (`kPcmFrames`) 10 ms chunks, target latency 30 ms; with neither, one log line says the sounds need pipewire-pulse, PulseAudio or ALSA |
| Android | AAudio: float, low latency, shared, usage assistance sonification, content sonification (`AAUDIO_ERROR_DISCONNECTED` handled cleanly); the system's own-sounds volume sets the level, silent/vibrate and Do Not Disturb mute it, and no audio focus is taken, so music keeps playing |

| key | value |
|---|---|
| (fixed) AudioQueue buffers | 3 of 512 frames |
| (fixed) Linux latency | 30 ms |
| (fixed) Pulse stream name, ALSA device | "ui sounds", "default" |

Not determined: the rate and channels the macOS, iOS, Linux and Android outputs actually open (48000/2 is asked for;
the voice uses whatever is returned).

Each build names its output in nexus.log ("nexus ui audio output: ..."). The overlay's cues (`startup`, `open`,
`close`) and the restart hand-over exist on the desktop only; iOS and Android play no launch cue. The session menu
opens on the desktop; on iOS and Android a double-tap opens the touch account menu.

## 9.8 Mute and quiet

There is no global volume; each cue's level is its gain, with the platform's volume on top. The switches that silence
cues, widest first:

1. **Silent runs.** With `NEXUS_SILENT=1` in its environment the window opens no audio output at all and posts no
   desktop notification. Every test, screenshot, mock and bench run sets it.
2. **The lock screen** (10): no cue plays while it shows, so no sound tells what an AI did. The overlay's cues and the
   menus under an AI's tab play direct and are not checked; the menus cannot be reached
   while locked, but `startup`, `open` and `close` can play with the lock screen up.
3. **The restart hand-over** (desktop): the old window plays nothing while a restart is in progress.
4. **`/quiet` and `/loud`**, per conversation. `/quiet` (or `/quiet on`) makes the selected AI conversation quiet;
   `/loud` (or `/quiet off`) turns it back. The command clears the draft and plays nothing (its words and help row: 02,
   10).
   - A conversation is the server plus the selected AI tab's session, AI and account, or `local <tab>` without a link.
   - With no AI conversation selected (a terminal or the sprint tab), cues play and `/quiet` is refused with a problem
     line (02).
   - Kept in the client home: `quiet.txt` holds the default ("on" makes every conversation quiet; note `v1.0.35`'s
     `SoundChoices::load` checks exact `"on\n"` LF; Build this: trim CR/LF), `session-quiet.txt` omits entries matching
     the default and keeps one row per conversation that differs. With no files every conversation is loud.
   - The quiet is set from the selected conversation before each cue, so it silences every cue (tab, menu and overlay
     cues included) while that conversation is selected and none while another is. Turning it on drops any waiting cue
     and closes the output.
   - A window with no client home (one that shows a state file) has no `/quiet`: every conversation is loud.
   - `/quiet` does not affect system notifications.
5. **Gain 0** in a slot (`hold`, `menu_open`, `menu_close` as shipped): nothing is opened or played.

| key | value |
|---|---|
| (fixed) `/quiet` scope | server + session + AI + account |
| (fixed) quiet files | `quiet.txt`, `session-quiet.txt` in the client home |

## 9.9 System notification sounds

When nexus posts a system notification (when: 10), the platform plays its own notification sound, never a nexus cue.
`ui_flags.notification_sound` decides whether it sounds; while nexus is the active app and
`ui_flags.notification_when_active` is off, the notice has neither banner nor sound (both flags' values: 10).

| platform | with sound | without |
|---|---|---|
| macOS, iOS | the default notification sound | none |
| Linux | hint `sound-name` "message-new-instant" (fixed) | hint `suppress-sound` |
| Windows | balloon without the no-sound flag | with `NIIF_NOSOUND` |
| Android | no system notification is posted | |
