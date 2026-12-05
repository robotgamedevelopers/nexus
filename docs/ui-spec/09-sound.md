# 09 Sound

This part describes every sound the vanilla nexus window makes: what nexus sounds like overall, each cue (a "slot")
in words and then in values, how a cue is made into samples and played on each platform, the switches that silence
it, the sound of a system notification, and the event-to-cue map (which press or event plays which slot). Keys,
menus, modals, the prompt and notifications themselves belong to other parts; they are named here by key or by part
only. Every `sounds.*` value in the spec is written here and nowhere else.

Line numbers: v1.0.19 (tag 8ed00239, the build installed on the owner's machine). Where origin/main has merged a
change that is not in v1.0.19, a "Merged, not yet live" note follows the item.

Paths: `view.cpp` is `src/view.cpp`, `view.h` is `src/view.h`, `frame_host.cpp` is `src/frame_host.cpp`,
`main.cpp` is `src/main.cpp`, `window_app.*` is `src/window_app.*`, `window.star` is `policy/rules/client/window.star`,
`config.json` is `policy/rules/config.json`. Other parts: 05 (prompt entry), 06 (scanner), 07a/07b (cards, menus,
bars), 08 (indicators and the overlay's motion), 10 (keys and behaviour), 02 (words), 01 (customizing).

## Terms

- **Cue**: one short sound the window plays, described by numbers (pitches, length, level). Nothing is recorded or
  read from a sound file; every cue is computed when it plays.
- **Slot**: a named place the window looks up a cue, such as `sounds.tab`. Each slot plays on its own events.
- **Glide**: a tone whose pitch moves in a straight line (in Hz) from a start pitch to an end pitch.
- **Struck**: a level shape like a plucked or tapped note: a fast rise over the first tenth of the cue, then a fall to
  nothing at its end. Its loudest point, at a tenth of the way through, is 0.81 of the cue's `gain`.
- **Synth timbre**: four sine partials layered for a soft, bell-like colour (9.3).
- **Voice**: the one player that sounds every cue (9.6).
- **Gain**: a cue's level, 0 to 1 of full scale. 0 is silent.
- **dBFS**: decibels relative to full scale; gain 0.1 is -20 dBFS.
- **Direct**: a call site that plays through `View::playChirp` or `App::play`, not muted by the lock screen. **Chirp**:
  a call site that plays through `View::chirp`, which the lock screen mutes (9.7).
- **Configurable**: "configurable: this key" means the row's own `sounds.*` key changes it live, from the shipped
  policy or a person's layer (01). "not yet configurable" names the C++ that holds it.

## 9.0 What nexus sounds like

Nexus is mostly quiet. It makes no sound while an AI works, thinks or answers, and none when a reply arrives in the
window. Its sounds answer the person's own hands: a press, a click, a tab change, a send. Three exceptions sound
without a press: a short fanfare when the window launches on the desktop, a bright rising sweep when an account
finishes signing in, and the send blip when a prompt the person sent from another device shows in the transcript.

Every cue is short and soft. Most last 24 to 220 ms; the longest is the 850 ms launch swell. Levels run from gain
0.012 (the menu tick, about -38 dBFS) to 0.12 (the sign-in fanfare, about -18 dBFS), well under a system alert. Each
cue is a single synthesized sine glide or a pair of struck notes, mono, the same on both speakers. Rising glides mean
"yes, something happened or opened" (confirm, open, dialog, send, ready, startup, nudge). Falling glides mean "away,
back, gone" (close, tab, cancel, discard, copy, step). Pitches sit in the middle of the keyboard (185 to 1660 Hz).

A new cue never waits: it starts on the press, and the cue still sounding fades out under it in 5 ms. Pressing fast
makes each new cue a little quieter, so a burst never stacks into a loud crackle (9.6).

Nexus is silent:
- for every cue whose gain is 0 (as shipped: `sounds.hold`, the sound of Enter adding to the queued bubble);
- while the lock screen shows (except the overlay's own cues and the menu cues, 9.7);
- in a conversation the person made quiet with `/quiet`;
- on the old window while a restart hands over to the new one (desktop);
- before the policy first answers, for every slot but `copy` (9.1);
- when the system has no working audio output (the cue is dropped, a line goes to nexus.log, 9.6).

The system's own notification sound (when nexus posts a notification for a session that needs the person) is the
platform's default sound, never a nexus cue (9.8).

## 9.1 How a cue's value reaches the window

The shipped policy hands the window its `sounds` object whole: `"sounds": config.get("sounds", {})`
(`window.star:905`). So the cue the running window plays for a slot is the `config.json` entry of the same name, or a
person's layer over it (01).

The window reads the object in `readSurface` (`window_app.cpp:614-634`). It first resets every slot to its C++
default (`surface = {}`, `:615`), then reads each of the 14 slots by name. A slot the object leaves out keeps its C++
default. A field a slot leaves out keeps the C++ default for that field (the `Chirp` initialiser, `src/ui_audio_cue.h:17-21`).
Names the window does not know (another slot name, another field) are ignored.

- C++ default of every slot but `copy`: gain 0, so silent.
- C++ default of `copy`: an audible cue (`window_app.h:106`; 9.4). `config.json` has no `copy` entry, so the shipped
  window plays this C++ value.
- Nothing is generated for `sounds` by `cmake/ui_defaults.cmake`. The desktop reads the policy's answer once before
  the window runs (`main.cpp:1840`), so the launch cue already uses `config.json`.
- A `sounds` value out of range (9.2), a non-object `sounds`, or a slot that is not an object makes the whole window
  answer invalid: `readSurface` returns false and the window refuses the answer with the "invalid UI settings, ..."
  reason (`window_app.cpp:985-986`; what the window does with a refused answer is in 01).
- Configurable: `sounds.<slot>.<field>` for every slot and field below, live. `sounds` is not on the locked list
  (01).

## 9.2 The cue format

A cue is one glide. Its fields:

- `from_hz`, `to_hz`: the pitch at the start and at the end. The pitch moves in a straight line in Hz.
- `duration_ms`: the length.
- `gain`: the level, 0 to 1. A gain of 0 plays nothing: no output is opened for it (`src/ui_audio.cpp:27`).
- `notes`: 1 for one glide. With 2 to 4, the cue is that many equal notes in a row instead of a glide. Note `k` holds
  one pitch, stepping evenly from `from_hz` (first note) to `to_hz` (last note); each note is struck on its own, so
  the level is 0 at every note's start and end and the steps never click. Two equal pitches make a double tap.
- `synth`: false for a pure sine; true for the synth timbre (9.3).

Values a field takes when left out, and the ranges the window accepts:

| key | value | source | configurable |
|---|---|---|---|
| `const:src/ui_audio_cue.h:18:Chirp.startHz` (field `from_hz` left out) | 440 | src/ui_audio_cue.h:18 | not yet configurable (C++ at src/ui_audio_cue.h:18) |
| `const:src/ui_audio_cue.h:18:Chirp.endHz` (field `to_hz` left out) | 440 | src/ui_audio_cue.h:18 | not yet configurable (C++ at src/ui_audio_cue.h:18) |
| `const:src/ui_audio_cue.h:18:Chirp.durationMs` (field `duration_ms` left out) | 50 | src/ui_audio_cue.h:18 | not yet configurable (C++ at src/ui_audio_cue.h:18) |
| `const:src/ui_audio_cue.h:18:Chirp.gain` (field `gain` left out) | 0 | src/ui_audio_cue.h:18 | not yet configurable (C++ at src/ui_audio_cue.h:18) |
| `const:src/ui_audio_cue.h:19:Chirp.synth` (field `synth` left out) | false | src/ui_audio_cue.h:19 | not yet configurable (C++ at src/ui_audio_cue.h:19) |
| `const:src/ui_audio_cue.h:20:Chirp.notes` (field `notes` left out) | 1 | src/ui_audio_cue.h:20 | not yet configurable (C++ at src/ui_audio_cue.h:20) |
| `const:src/ui_audio_cue.h:23:kChirpMostNotes` | 4 | src/ui_audio_cue.h:23 | not yet configurable (C++ at src/ui_audio_cue.h:23) |
| `const:src/window_app.cpp:621:from_hz range` | 40 to 8000 | src/window_app.cpp:621 | not yet configurable (C++ at src/window_app.cpp:621) |
| `const:src/window_app.cpp:622:to_hz range` | 40 to 8000 | src/window_app.cpp:622 | not yet configurable (C++ at src/window_app.cpp:622) |
| `const:src/window_app.cpp:623:duration_ms range` | 5 to 1500 | src/window_app.cpp:623 | not yet configurable (C++ at src/window_app.cpp:623) |
| `const:src/window_app.cpp:625:notes range` | 1 to kChirpMostNotes, a whole number | src/window_app.cpp:625 | not yet configurable (C++ at src/window_app.cpp:625) |
| `const:src/window_app.cpp:626:gain range` | 0 to 1 | src/window_app.cpp:626 | not yet configurable (C++ at src/window_app.cpp:626) |

Precision on the way to the voice (`src/ui_audio_cue.cpp:9-20`): the cue is packed into one 64-bit word. Pitches round
to whole Hz, the length to whole milliseconds, the gain to 1/65535 (a gain above 0 never rounds to 0). The length in
samples is `duration_ms * rate / 1000`, at least 1 (`:26`).

**Merged, not yet live:** #996 (21ec30c5) adds shaped parts and multi-part cues: fields `attack_ms` (0-100),
`decay_ms` (0-4000), `sweep_ms` (0-1000), `gap_ms` (0-1000), `noise`, and `parts` (2 to 4 parts played in a row, each
an object or the name of another entry). A v1.0.19 window ignores these fields.

## 9.3 The synth

How the voice turns a cue into samples (`src/ui_audio_cue.cpp:33-57`). `t` runs from 0 to 1 over the cue. The phase of
the oscillator starts at 0 for each cue.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/ui_audio_cue.cpp:37:strike` | `min(1, 10t) * (1 - t)^2` | src/ui_audio_cue.cpp:37 | not yet configurable (C++ at src/ui_audio_cue.cpp:37) |
| `const:src/ui_audio_cue.cpp:49:synth partials` | `0.55 sin(p) + 0.25 sin(1.501 p) + 0.14 sin(2.008 p) + 0.06 sin(3 p)` | src/ui_audio_cue.cpp:49 | not yet configurable (C++ at src/ui_audio_cue.cpp:49) |
| `const:src/ui_audio_cue.cpp:51:synth single-note swell` | `sin(pi t)^2` | src/ui_audio_cue.cpp:51-52 | not yet configurable (C++ at src/ui_audio_cue.cpp:51) |

- **Plain cue** (`synth` false, `notes` 1): a sine whose pitch moves linearly from `from_hz` to `to_hz`, with the
  strike as its level. Sample = `sin(phase) * strike(t) * gain`.
- **Notes** (`notes` 2 to 4): the cue is cut into equal notes; each note has its own strike and holds its own pitch
  (`:39-46`).
- **Synth** (`synth` true): the sine is replaced by the four partials. The partials at 1.501 and 2.008 times the
  pitch are slightly out of tune with whole ratios, which gives the soft bell colour. A synth cue of one note swells
  and fades (`sin(pi t)^2`, loudest at the middle) instead of striking. A synth cue of several notes keeps the strike
  per note (`:48-54`).

## 9.4 The slots

The window has 14 slots (`window_app.cpp:628-634`): `copy`, `tab`, `confirm`, `open`, `close`, `dialog`, `cancel`,
`startup`, `step`, `discard`, `hold`, `send`, `nudge`, `ready`. `config.json` (lines 134-213) defines 13 of them; `copy`
takes its C++ default.

Summary (the values are in the tables below; what plays each one is in 9.5):

| slot | in words | plays on |
|---|---|---|
| `startup` | slow, warm bell swell rising over almost a second | desktop launch |
| `open` | quick bright rising sweep | the overlay shows; a menu under an AI's tab opens |
| `close` | longer falling sweep | the overlay hides |
| `tab` | short falling tap | the selected tab changes |
| `step` | tiny, very soft high tick | a lit row in a menu or picker moves |
| `confirm` | short rising chirp | a pick or an accept |
| `cancel` | short falling chirp, softer than confirm | Escape backs out of a modal or a menu |
| `dialog` | short rising chirp, lower than confirm | a selector card, the account picker or the secret card appears |
| `send` | quiet short rising blip | a prompt goes |
| `hold` | silent | Enter adds text to the queued bubble |
| `nudge` | two struck notes, the second a fifth higher | the nudge (empty Enter, full send) |
| `discard` | very short falling flick | the composer is cleared |
| `ready` | long, loud, two-octave rising sweep | an account finishes signing in |
| `copy` | very short high falling flick | text copied |

### `startup`

The launch cue. A slow swell in the synth timbre: it starts low (F#3), rises 19 semitones to about C#5 over 850 ms,
and swells to its loudest at the middle before fading out, so it has no attack click. Warm and soft, the longest cue.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.startup.duration_ms` | 850 | config.json:195 | configurable: this key |
| `sounds.startup.from_hz` | 185 | config.json:196 | configurable: this key |
| `sounds.startup.gain` | 0.11 | config.json:197 | configurable: this key |
| `sounds.startup.synth` | true | config.json:198 | configurable: this key |
| `sounds.startup.to_hz` | 555 | config.json:199 | configurable: this key |

### `open`

The overlay appearing, and (in v1.0.19) a menu under an AI's tab opening. A struck sine sweep from D#4 up almost an
octave and a half to G#5 in 145 ms: quick, bright, upward.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.open.duration_ms` | 145 | config.json:177 | configurable: this key |
| `sounds.open.from_hz` | 310 | config.json:178 | configurable: this key |
| `sounds.open.gain` | 0.11 | config.json:179 | configurable: this key |
| `sounds.open.to_hz` | 820 | config.json:180 | configurable: this key |

### `close`

The overlay hiding. The mirror of `open`, longer and lower: a struck sine falling from F5 down 18 semitones to B3 in
165 ms.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.close.duration_ms` | 165 | config.json:142 | configurable: this key |
| `sounds.close.from_hz` | 680 | config.json:143 | configurable: this key |
| `sounds.close.gain` | 0.09 | config.json:144 | configurable: this key |
| `sounds.close.to_hz` | 245 | config.json:145 | configurable: this key |

### `tab`

The selected tab changes. A short struck tap falling a fourth-and-a-bit (F5 to C5) in 42 ms.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.tab.duration_ms` | 42 | config.json:208 | configurable: this key |
| `sounds.tab.from_hz` | 710 | config.json:209 | configurable: this key |
| `sounds.tab.gain` | 0.07 | config.json:210 | configurable: this key |
| `sounds.tab.to_hz` | 510 | config.json:211 | configurable: this key |

### `step`

A lit row moves in a menu, a selector or a picker. The smallest cue: a very soft, very short high tick, G#6 falling a
little to F#6 in 24 ms, at about -38 dBFS.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.step.duration_ms` | 24 | config.json:202 | configurable: this key |
| `sounds.step.from_hz` | 1660 | config.json:203 | configurable: this key |
| `sounds.step.gain` | 0.012 | config.json:204 | configurable: this key |
| `sounds.step.to_hz` | 1440 | config.json:205 | configurable: this key |

### `confirm`

Accepting: a pick in a menu or picker. A struck sine rising a minor sixth (D5 to A#5) in 80 ms: "done".

| key | value | source | configurable |
|---|---|---|---|
| `sounds.confirm.duration_ms` | 80 | config.json:148 | configurable: this key |
| `sounds.confirm.from_hz` | 580 | config.json:149 | configurable: this key |
| `sounds.confirm.gain` | 0.09 | config.json:150 | configurable: this key |
| `sounds.confirm.to_hz` | 920 | config.json:151 | configurable: this key |

### `cancel`

Backing out: Escape out of any modal and out of the session menu. A struck sine falling a fourth (A#4 to E4) in 65 ms,
a little softer than `confirm`.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.cancel.duration_ms` | 65 | config.json:136 | configurable: this key |
| `sounds.cancel.from_hz` | 455 | config.json:137 | configurable: this key |
| `sounds.cancel.gain` | 0.075 | config.json:138 | configurable: this key |
| `sounds.cancel.to_hz` | 335 | config.json:139 | configurable: this key |

**Merged after v1.0.19; may be live by client hot reload (cannot tell):** #996 (21ec30c5) changes `sounds.cancel` to
a flat 285 Hz tone, `duration_ms` 30, `gain` 0.05, `attack_ms` 12, `decay_ms` 15 (a thin tone that fades in and
dissolves). A v1.0.19 window that has reloaded it reads only the fields it knows: a plain struck 285 Hz tone of 30 ms
at gain 0.05.

### `dialog`

A card asks for a choice: the account selector card (also the model and effort pickers, and the account slot
picker), the account picker popover, or the secret ask card appears. A struck sine rising a fourth (A#4 to D#5) in
70 ms: like `confirm`, but lower and shorter, "look here".

| key | value | source | configurable |
|---|---|---|---|
| `sounds.dialog.duration_ms` | 70 | config.json:154 | configurable: this key |
| `sounds.dialog.from_hz` | 465 | config.json:155 | configurable: this key |
| `sounds.dialog.gain` | 0.07 | config.json:156 | configurable: this key |
| `sounds.dialog.to_hz` | 620 | config.json:157 | configurable: this key |

### `send`

A prompt goes to the AI. A quiet struck blip rising a fourth (C5 to F5) in 65 ms.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.send.duration_ms` | 65 | config.json:189 | configurable: this key |
| `sounds.send.from_hz` | 520 | config.json:190 | configurable: this key |
| `sounds.send.gain` | 0.045 | config.json:191 | configurable: this key |
| `sounds.send.to_hz` | 690 | config.json:192 | configurable: this key |

### `hold`

Enter puts the draft into the queued bubble. Silent as shipped: the slot exists so a person can give it a sound. Only
its gain is set; the other fields keep the C++ defaults (9.2).

| key | value | source | configurable |
|---|---|---|---|
| `sounds.hold.gain` | 0 | config.json:166 | configurable: this key |

### `nudge`

The nudge, real or cosmetic, and the full send (05). Two struck sine notes of 110 ms each, E5 then B5 (a fifth up): a
"hey, look" double knock that rises. Its length (220 ms) is also the length the scanner's nudge flash is tuned to
outlast (06).

| key | value | source | configurable |
|---|---|---|---|
| `sounds.nudge.duration_ms` | 220 | config.json:169 | configurable: this key |
| `sounds.nudge.from_hz` | 660 | config.json:170 | configurable: this key |
| `sounds.nudge.gain` | 0.053 | config.json:171 | configurable: this key |
| `sounds.nudge.notes` | 2 | config.json:172 | configurable: this key |
| `sounds.nudge.synth` | false | config.json:173 | configurable: this key |
| `sounds.nudge.to_hz` | 990 | config.json:174 | configurable: this key |

### `discard`

The composer is cleared. The shortest flick: a struck sine falling a fourth-plus-an-octave (F#5 to B3) in 24 ms, quiet.
It sounds like a swipe away.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.discard.duration_ms` | 24 | config.json:160 | configurable: this key |
| `sounds.discard.from_hz` | 750 | config.json:161 | configurable: this key |
| `sounds.discard.gain` | 0.045 | config.json:162 | configurable: this key |
| `sounds.discard.to_hz` | 250 | config.json:163 | configurable: this key |

### `ready`

An account finishes signing in. The loudest and widest cue: a struck sine rising two full octaves (C#4 to C#6) over
320 ms, a small fanfare that is heard from across the room.

| key | value | source | configurable |
|---|---|---|---|
| `sounds.ready.duration_ms` | 320 | config.json:183 | configurable: this key |
| `sounds.ready.from_hz` | 285 | config.json:184 | configurable: this key |
| `sounds.ready.gain` | 0.12 | config.json:185 | configurable: this key |
| `sounds.ready.to_hz` | 1140 | config.json:186 | configurable: this key |

### `copy`

Text copied to the clipboard. A quiet, very short struck flick falling 21 semitones (G6 to B4) in 32 ms. Its value is
in C++ only; the slot is read from `sounds.copy`, so a layer can change it.

| key | value | source | configurable |
|---|---|---|---|
| `const:src/window_app.h:106:copyChirp` | `{1600, 480, 32, 0.04f}` (from_hz, to_hz, duration_ms, gain) | src/window_app.h:106 | configurable: `sounds.copy` (no entry in config.json; default in C++ at src/window_app.h:106) |

**Merged after v1.0.19; may be live by client hot reload (cannot tell) for the `config.json` part; C++ part not
live:** #996 (21ec30c5) adds the slots `session_close` (the close cue: a synth bell at 590 Hz, then a plain tone
falling 300 to 270 Hz), `session_new` (one rising note 500 to 650 Hz), `modal_open` (the bell alone),
`session_menu_open` (the same values as `step`), `menu_open` and `menu_close` (C++ only, silent), and the entry
`chick` (a noise tick no slot reads). A v1.0.19 window ignores all of them.

## 9.5 The event-to-cue map

Every call site in v1.0.19 that plays a cue, by surface. "Keys" gives the keyboard path; the key values are owned by
05 and 10 and named here by key. Every cue below is also silenced by its gain 0, `/quiet` in the selected conversation,
and the restart hand-over (9.7). "chirp" sites are also muted by the lock screen; "direct" sites are not.

The mapping itself (which event plays which slot) is C++: a customizer can change or silence any slot's sound, but
cannot move a cue to another event. Every row is "not yet configurable" for its mapping (listed at the end).

### Overlay and launch (desktop: macOS, Windows, Linux)

What the overlay's show and hide look like is in 08.

| event | keys | condition | slot | via | source |
|---|---|---|---|---|---|
| launch | none (launching the app) | the overlay window was made and its hotkey registered (on Linux: or the `--toggle` listener started); a failed registration plays nothing | `startup` | direct (`App::play`) | main.cpp:1034-1045 |
| overlay shows | `overlay_hotkey` (10) | its revealed frame is ready, overlay mode; with the keyboard focus | `open` | direct | main.cpp:1277 |
| overlay hides | `overlay_hotkey`, Escape at the top level (10) | the window was visible | `close` | direct | main.cpp:334 |

A window opened with `--windowed` (not an overlay) plays none of the three (`main.cpp:995-996`).

**Merged, not yet live:** #996 (21ec30c5) plays `open` also when a show turns back a hide that is still fading out,
and `close` only when the window had been shown to the person (`shown`), with the new zoom and fade (08).

### Prompt and sending (05; the LOCKED table)

`window.star`'s prompt rule turns the key into a plan; the view plays the cue on the press, before any work. The
full key table is in 05.

| event | keys | condition | slot | via | source |
|---|---|---|---|---|---|
| any nudge: empty Enter (real or cosmetic), Command-Enter with nothing, the full send, the force full send | `ui_keys.submit`, `ui_keys.queue`, `ui_keys.force_send` (05) | the plan says nudge and the tab is an AI's; every press | `nudge` | chirp | view.cpp:5776-5785 |
| Enter on text joins the queued bubble | `ui_keys.submit` | `hold_on_enter` on (05) and the draft joined | `hold` (silent) | chirp | view.cpp:5884-5886 |
| release: empty Enter sends the queued bubble; Command-Enter with a bubble and no nudge | `ui_keys.submit`, `ui_keys.queue` | not a nudge plan, something to send (held text or ready attachments), and the window did not refuse the send | `send` | chirp | view.cpp:5888-5897 |
| send or queue of the draft | `ui_keys.submit` (with `hold_on_enter` off), `ui_keys.queue` | an AI tab; the text is not empty and does not start with `/`, or is `/goal <text>`; or ready attachments; not refused | `send` | chirp | view.cpp:5913-5926 |
| a person's prompt shows in the server's transcript | none (another device, or a queued prompt the AI took) | connected; the window did not already blip it on the press, and it is not the merged prompt of a take-queue | `send` | chirp | frame_host.cpp:674-690 |

- Window commands (`/quiet`, `/loud`, `/help`, `/logout` and the rest, 10) return before any send cue: silent.
- Each prompt this window sends is counted (`frame_host.cpp:1794`) so its later echo is silent. A take-queue clears
  the count and marks the session (`:1914-1915`): the merged prompt that follows makes no blip; the nudge was its
  sound.
- A refused send is decided before the cue, so it makes no sound.

### Tabs, composer, sign-in

| event | keys | condition | slot | via | source |
|---|---|---|---|---|---|
| the selected tab changes | `tab_navigation` (Command-Left/Right), `window_keys` tab numbers, a click on a tab, or anything else that selects another tab (10) | the selected tab's id differs from the one at the end of the last frame | `tab` | chirp | view.cpp:7545-7550 |
| clear the composer | `clear_draft_keys` (05) | the draft, the queued bubble or the attachments of the tab are not empty | `discard` | chirp | view.cpp:7882-7892 |
| sign-in finished | none | an account that needed sign-in in the last state does not now | `ready` | chirp | frame_host.cpp:659-662 |

- The tab cue plays on any change, including the neighbour selected when Command-W closes a terminal tab
  (`view.cpp:8001-8030`). Command-W itself plays nothing; on an AI's or the sprint's tab it does nothing (10).
- Command-N (`new_session`) plays nothing (`view.cpp:8043-8047`).
- The selected id starts as "none" (`view.h:946`), so the first frame that has a tab counts as a change (see
  Undetermined).

**Merged, not yet live:** #996 (21ec30c5): the tab cue no longer plays when the previous tab is gone (a close), so it
never cuts the close cue; Command-W on a closable tab plays `session_close` on the press; Command-N plays
`session_new` once before the create; Command-W on a new session's page plays `session_close`. #944 (04523ae9) and
#996: Command-W on an AI's tab with two live sessions or more archives the session (asking first when it is dirty),
with `session_close` once.

### Copy

| event | keys | condition | slot | via | source |
|---|---|---|---|---|---|
| copy of a selected AI text | Command-C (the output copy chord, 10) | not a key repeat; the clipboard write succeeded | `copy` | chirp | frame_host.cpp:2589-2597 |
| copy from the transcript's pointer selection | the selection's copy chord (10) | the write succeeded | `copy` | chirp | frame_host.cpp:2658-2663 |
| copy or cut of a quote in the prompt | `ui_keys.copy`, `ui_keys.cut` (05) | a quote is selected in the prompt; the write succeeded | `copy` | chirp | view.cpp:6657-6662 |
| copy message | `copy_message_keys` (10) | an AI tab with a message (the selected one, else the last AI entry); the write succeeded | `copy` | chirp | view.cpp:7851-7864, :945-948 |

### Modals and dialogs (07a)

In v1.0.19 there are no policy modals. /logout's question is a Prax dialog (Prax: the UI toolkit; its dialog is a
card with a title bar and close box, 07a).

| event | keys | condition | slot | via | source |
|---|---|---|---|---|---|
| Escape out of any modal kind: help sheet, secret card, server dialog, account dialog (including /logout's), account slot picker, account selector, model and effort pickers, account picker popover | `ui_keys.dismiss` (Escape); a key the policy binds to a selector's cancel; the help sheet's esc key tapped on a touch screen | a modal shows (`openModal`, view.cpp:9589-9596); not a key repeat; no input method composing in a field | `cancel` | chirp | view.cpp:9599-9603; frame_host.cpp:2545-2556; view.cpp:1344-1346, :9667-9668, :9704-9705 |
| a model or effort picked | Enter on the lit value (`window.star:993`), or a click | a picker is open | `confirm` | chirp | view.cpp:1367-1368 |
| an account picked in the account picker popover | its confirm key (Enter), or a click | a select or sign-in of a listed account | `confirm` | chirp | frame_host.cpp:1557-1558 |
| a row picked in the account dialog's list | a click (keyboard: undetermined, see below) | a signed-in account that is not current | `confirm` | direct | view.cpp:7465-7468 |
| a selector card, the account picker popover or the secret ask card appears | whatever opened it (10) | it shows this frame and did not last frame | `dialog` | chirp | view.cpp:7560-7564 |
| the lit row of the account selector or a model/effort picker moves | `account_picker_keys` / the picker's ArrowUp/ArrowDown (`window.star:902-903`, `:993`) | the card was already showing and the lit row changed | `step` | chirp | view.cpp:1536-1541 |
| the lit account of the account picker popover moves | the same keys | the popover was already showing and the lit account changed | `step` | chirp | view.cpp:1921-1924 |

- These play nothing: the /logout dialog's two buttons (`view.cpp:7417-7424`), the server dialog's Enter, a secret
  submitted, a name picked in the vault's names page, the Disconnected card and the lock screen (no modal kind).
- A selector card's first appearance plays `dialog`, not `step`: `step` needs the card already showing.

**Merged, not yet live:** #996 (21ec30c5): one pair of modal cues through `modalCue`: `confirm` on the server dialog's
Enter, a submitted secret, a vault name pick and the account dialog's pick, `cancel` on Escape or a press outside;
policy modals (`window.star` `_modals`, with `own_cue`, `cancel_cue`, `open_cue`; the Starlark is merged after
v1.0.19 and may be live by client hot reload, cannot tell, but a v1.0.19 window draws no policy modal) such as
"Archive session?" (`modal_open` when it shows, `session_close` on yes) and /logout's question.

### Menus under an AI's tab (07b)

In v1.0.19 the session menu (the list of an AI's live sessions) opens only by one click on the AI's tab when that tab
is already selected and the AI has two live sessions or more, on a desktop. On a touch screen a double-tap on the AI's
tab opens the account menu instead.

| event | keys | condition | slot | via | source |
|---|---|---|---|---|---|
| session menu opens | none (click only) | one click (not a double-click) on the selected AI's tab, 2 or more live sessions, no other modal open; not on a touch screen | `open` | direct | view.cpp:9352-9387 |
| session menu light moves by key | plain Up, plain Down (hard-coded, view.cpp:9323-9324) | every press while the menu is open, not a repeat; plays even when the light stays at an end | `step` | direct | view.cpp:9340-9345 |
| session menu light moves by pointer | none (pointer) | the hovered row changed to a row | `step` | direct | view.cpp:9404-9408 |
| session menu pick | plain Enter on the lit row, or a click or a lift on a row | the row is not the session already shown (a pick of the shown session is silent) | `confirm` | direct | view.cpp:9307-9315 |
| Escape out of the session menu | plain Escape | the menu is open | `cancel` | chirp | view.cpp:9346-9347 |
| touch account menu opens | none (double-tap) | a double-tap on the selected AI's tab with rows; touch screens (iOS, Android) | `open` | direct | view.cpp:9441-9474 |
| touch account menu row hovered | none (finger) | the hovered row changed to a row | `step` | direct | view.cpp:9490-9492 |
| touch account menu account picked | none (lift on a row) | a signed-in account that is not current; a key row runs its binding (that binding's cue); a sign-in row opens the account dialog | `confirm` | direct | view.cpp:9494-9510 |

- The session menu's step cue plays on every Up/Down, but the light stops at the ends (`src/session_menu.h:144-155`).
  The first Up or Down after a click lights the top row.
- Enter with no lit row closes the menu with nothing picked and no cue.
- Any other key closes the menu with nothing picked and no cue, and goes on (`view.cpp:9327-9337`).

**Merged, not yet live:** #996 (21ec30c5): Command-Up/Down open the session menu by keyboard; the menu opens with
`session_menu_open` (never the overlay's `open`); a step plays only when the light moves; every pick plays `confirm`,
the shown session and a one-row menu included; Escape plays `menu_close` (silent as shipped), never `cancel`; with
`ui_flags.session_menu_repeats` a held Up/Down steps on repeat; the touch account menu opens with `menu_open` (silent
as shipped), never `open`.

### No cue

These make no sound in v1.0.19: an AI's turn starting, working, finishing or failing in the window; a reply
arriving; Command-N; Command-W; `/close`; `/name`; a window command; a refused send; key repeats (every site above is
press-only, the copy chord checks the repeat flag); the help sheet opening.

## 9.6 Playing a cue

### The path

1. A call site asks `View::chirp(cue)` (`view.h:488-490`), or calls `View::playChirp` directly, or, on the desktop,
   `App::play` (`main.cpp:186`) for the overlay's cues.
2. `View::chirp` plays nothing while the lock screen shows (`lockScreen`). `playChirp` and `App::play` do not check it.
3. `playChirp` is `UiSounds::play` (`src/ui_sounds.cpp:11`, `:41-45`), the one path for every client (desktop
   `main.cpp:819-820`, iOS `src/main_ios.cpp:764`, Android `src/main_android.cpp:811`). It plays nothing while `held`
   says so (desktop only, during a restart's hand-over). It sets the voice's quiet from the selected conversation's
   /quiet choice, then hands the cue to the voice.
4. `UiAudio::play` (`src/ui_audio.cpp:26-33`) drops the cue when its gain is 0 or the voice is quiet. Otherwise it
   packs the cue and wakes the worker thread, starting it on the first cue.
5. The worker opens the platform output if none is open; the output's render callback plays the cue.

### The voice

One voice plays every cue (`src/ui_audio.h:14-41`).

- **Newest wins.** A cue asked for while another still waits to start replaces it (`src/ui_audio_session.cpp:5-7`).
- **Never waits.** A new cue starts at the next render callback (every ~10 ms), never waiting for the cue playing.
  The cue playing fades out under it over 5 ms (`src/ui_audio.cpp:112-127`).
- **Ducking.** A cue that starts on silence plays at full level. A cue that starts while another still sounds plays at
  0.7 of the level the last one started at, down to a floor of 0.35: a burst of presses plays at 1, 0.7, 0.49, 0.35,
  0.35 (`:121`).
- **Mono.** The same sample on every channel, clamped to -1..1 (`:148-149`).
- **Stays open.** The output stays open after a cue ends ("Drained" keeps it, `:93`), so the next press sounds at
  once. It closes only on /quiet or when it is lost (a device change, sleep), and opens again on the next cue.
- **Lost output.** When no render has come for the stall time with a cue in hand, the output is let go and the newest
  cue not yet played goes to a fresh output, at most twice in a row, then it is dropped (`src/ui_audio_session.cpp:35-65`).
- **Refused output.** An output that does not start drops its cue; the next cue tries again. The first refusal of a
  streak and the recovery are logged once each to nexus.log (`src/ui_audio.cpp:37-52`).
- **Playback only.** No backend touches audio input, so the system never asks for the microphone
  (`src/ui_audio_output.h:1-10`).

| key | value | source | configurable |
|---|---|---|---|
| `const:src/ui_audio.cpp:65:requested format` | `{48000, 2}` (Hz, channels) | src/ui_audio.cpp:65 | not yet configurable (C++ at src/ui_audio.cpp:65) |
| `const:src/ui_audio.cpp:119:cut fade` | `rate / 200` samples (5 ms) | src/ui_audio.cpp:119 | not yet configurable (C++ at src/ui_audio.cpp:119) |
| `const:src/ui_audio.cpp:121:duck` | `sounding ? max(0.35f, duck * 0.7f) : 1.0f` | src/ui_audio.cpp:121 | not yet configurable (C++ at src/ui_audio.cpp:121) |
| `const:src/ui_audio.cpp:90:worker wait` | 150ms | src/ui_audio.cpp:90 | not yet configurable (C++ at src/ui_audio.cpp:90) |
| `const:src/ui_audio_session.h:28:kUiAudioStallMs` | 300 | src/ui_audio_session.h:28 | not yet configurable (C++ at src/ui_audio_session.h:28) |
| `const:src/ui_audio_session.h:29:kUiAudioReplays` | 2 | src/ui_audio_session.h:29 | not yet configurable (C++ at src/ui_audio_session.h:29) |

### Per platform

| platform | output | notes |
|---|---|---|
| macOS | AudioQueue, 32-bit float, 3 buffers of 512 frames (about 32 ms at 48 kHz) (`src/ui_audio_queue.cpp:10-11`) | Chosen over Core Audio's default-output unit, which asked macOS for the microphone (`src/ui_audio_output.h:3-7`). Plays at the default output's volume. |
| iOS, iPadOS | the same AudioQueue | At launch the app sets the audio session category to Ambient (`src/platform_ios.mm:31-36`, called at `src/main_ios.cpp:763`): cues mix with other apps' audio and follow the Ring/Silent switch. If that fails, one line is logged and a cue may pause other audio. |
| Windows | Prax's WASAPI backend, asked for by name (`src/ui_audio_prax.cpp:1-25`) | Plays at the default output's volume. |
| Linux | PulseAudio simple API (`libpulse-simple.so.0`, stream name "ui sounds"), else ALSA (`libasound.so.2`, device "default"), loaded at run time (`src/ui_audio_pcm.h:48-52`, `src/ui_audio_pcm.cpp:136`, `:166`) | Target latency 30 ms. PipeWire serves the Pulse API through pipewire-pulse. With neither, one line says the sounds need pipewire-pulse, PulseAudio or ALSA (`src/ui_audio_linux.cpp:26-32`). |
| Android | AAudio: output, float, low latency, shared, usage ASSISTANCE_SONIFICATION, content SONIFICATION (`src/ui_audio_aaudio.cpp:47-56`) | The system's volume for its own sounds sets the level; ringer silent/vibrate and Do Not Disturb mute it; no audio focus is taken, so music keeps playing (`src/ui_audio_aaudio.h:9-13`). |

| key | value | source | configurable |
|---|---|---|---|
| `const:src/ui_audio_queue.cpp:10:kBuffers` | 3 | src/ui_audio_queue.cpp:10 | not yet configurable (C++ at src/ui_audio_queue.cpp:10) |
| `const:src/ui_audio_queue.cpp:11:kFramesPerBuffer` | 512 | src/ui_audio_queue.cpp:11 | not yet configurable (C++ at src/ui_audio_queue.cpp:11) |
| `const:src/ui_audio_pcm.h:52:kPcmLatencyMs` | 30 | src/ui_audio_pcm.h:52 | not yet configurable (C++ at src/ui_audio_pcm.h:52) |
| `const:src/ui_audio_pcm.cpp:136:Pulse stream name` | "ui sounds" | src/ui_audio_pcm.cpp:136 | not yet configurable (C++ at src/ui_audio_pcm.cpp:136) |
| `const:src/ui_audio_pcm.cpp:166:ALSA device` | "default" | src/ui_audio_pcm.cpp:166 | not yet configurable (C++ at src/ui_audio_pcm.cpp:166) |

Each build names its output in nexus.log as "nexus ui audio output: ..." (`src/ui_audio_queue.cpp:64`,
`src/ui_audio_prax.cpp:25`, `src/ui_audio_linux.cpp:13`, `src/ui_audio_android.cpp:72`).

## 9.7 Mute and quiet

There is no global volume setting. Each cue's level is its `gain`; the platform's volume applies on top. The switches
that silence cues, from widest to narrowest:

1. **The lock screen** (10). `View::chirp` plays nothing while `lockScreen` is set (`view.h:487-490`): no sound says
   what an AI did. The direct sites (overlay cues, the menus under an AI's tab, the account dialog's pick) do not check
   it; the menus cannot be reached while locked in normal use, but the overlay's `open`, `close` and `startup` can play
   with the lock screen up.
2. **The restart hand-over** (desktop). The old window plays nothing while a restart is in progress; the new window
   plays from then on (`main.cpp:818-820`).
3. **/quiet and /loud**, per conversation. The person types `/quiet` (or `/quiet on`) and Enter to make the selected
   AI conversation quiet, and `/loud` (or `/quiet off`) to turn it back on (`window.star:1098-1099`; listed in the
   help sheet's Sound section, `window.star:317`; the commands themselves are owned by 10). The command clears the
   draft and plays nothing (`view.cpp:5870-5873`).
   - A conversation is the server's name plus the sound scope of the selected AI tab: its session id, AI name and
     account, or `local <tab>` without a link (`frame_host.cpp:1457-1464`, `src/sound_choices.h:5-7`).
   - With no AI conversation selected (a terminal or the sprint tab), cues play at the default and /quiet is refused
     with a problem line (the C++ literal at `src/ui_sounds.cpp:31`; words: 02).
   - The choice is kept in the client home: `quiet.txt` holds the default ("on" makes every conversation quiet by
     default; nothing in the window writes it), `session-quiet.txt` one row per conversation whose choice differs
     from the default (`src/sound_choices.h:9-10`, `src/ui_sounds.cpp:15-24`). With no files every conversation is
     loud.
   - Before each cue the voice's quiet is set from the selected conversation (`src/ui_sounds.cpp:43`). So /quiet
     silences every cue while that conversation is selected (tab, menu and overlay cues included), and none while
     another is. Turning quiet on drops any waiting cue and closes the output (`src/ui_audio_session.cpp:9-12`).
   - A client with no home (a window that shows a state file) never wires /quiet: every conversation is loud
     (`src/ui_sounds.h:27-29`).
   - /quiet does not affect system notifications.
4. **Gain 0** in a slot (as shipped, `sounds.hold`): nothing is opened or played for it.

**Merged, not yet live:** #992 (8ce20b85): `NEXUS_SILENT=1` in the environment silences the window entirely (the voice
never opens an output) and stops desktop system notifications; every test, screenshot, mock and bench run sets it.
v1.0.19 has no such switch.

## 9.8 System notification sounds

When nexus posts a system notification (a session that needs the person; when is owned by 10), the platform plays its
own notification sound, never a `sounds` cue. Whether it sounds is `ui_flags.notification_sound` (copied per notice at
`frame_host.cpp:2079`), and `ui_flags.notification_when_active`: while nexus is the active app and that flag is off,
the notice has neither banner nor sound (`src/notice_look.h:18-21`). Both flags' values are owned by 10.

| platform | with sound | without sound |
|---|---|---|
| macOS | `UNNotificationSound.defaultSound` (`src/platform_mac.mm:565`) | `nil` |
| iOS | `UNNotificationSound.defaultSound` (`src/platform_ios.mm:146`) | `nil` |
| Linux | hint `sound-name` with the value below (freedesktop sound naming) | hint `suppress-sound` true (`src/desktop_notify.cpp:413-414`) |
| Windows | balloon flags without `NIIF_NOSOUND` | with `NIIF_NOSOUND` (`src/notice_tray.h:27-30`) |
| Android | no system notification is posted (`main_android.cpp` sets no `host.notify`) | |

| key | value | source | configurable |
|---|---|---|---|
| `const:src/desktop_notify.cpp:413:Linux notification sound-name` | "message-new-instant" | src/desktop_notify.cpp:413 | not yet configurable (C++ at src/desktop_notify.cpp:413) |

## 9.9 The owner's rulings about sounds

The newest ruling on each point, quoted with its date. Where v1.0.19 differs, the Disagreement number follows.

- **Instant feedback** (Glenn, 2026-12-02): "it should immediately correspond (as with all sound effects) to the input
  event" / "play it *first*". v1.0.19 plays every press cue on the press, before the work (AGENTS.md "Prompts and
  sending", rule 3).
- **One sound per press** (Glenn, 2026-12-02, LOCKED): "One sound per press, never on key repeat. A new sound cuts the
  one playing with a 5 ms fade, and repeated presses are ducked" ("i get stacking sounds, which clip"). Met (9.6).
- **Keep the output open** (Glenn, 2026-12-02): "keep the stuff open." / "don't close it every time you play a
  sound". Met (9.6).
- **Prompting sounds locked** (Glenn, 2026-12-02): "the design is now locked. no more changes to prompting and
  queing, knight rider, sounds, interrupt, nudge, and full send OK?". The table (05) names hold, send and nudge per
  key; "no send sound" on every nudge. Met.
- **Escape out of a modal** (Glenn, 2026-12-03): "Feels like we should have a consistent sound when you esc backout of
  a modal popup". Met (`dismissModal`). Its character (Glenn, 2026-12-04): "the escape sound is too solid", "it feels
  too much like something was done. whereas, it was selected that something is NOT done", "cancel-c5 but lower
  pitched", "octave below new". Not met (Disagreement 1).
- **One pair of dialog cues** (Glenn, 2026-12-04): "there should be a standard sound when pressing enter on the accept
  close session, and the esc close session, shared across all dialogs when you go enter, vs. esc". Partly met
  (Disagreement 2).
- **Close cue** (Glenn, 2026-12-04): "we should have a sound for cmd-w, same for on tabs when closed, and AI session
  when closed. iconic, for closing a session, and distinct from other sounds."; "please don't play the close overlay
  sound when i go cmd-w on an ai session", "that's really confusing."; "for the cmd-w sound, the second sound should
  be lower than the first ok". Not met (Disagreement 3).
- **New session cue** (Glenn, 2026-12-04): "cmd-n should have a sound too", "rising in tone"; later "remove the high
  click from the cmd-n session. rest is ok". Not met (Disagreement 4).
- **Session menu** (Glenn, 2026-12-04): "play the up/down tink when you first open the session menu"; "if i go
  up/down in the menu, but no selection is change, do not play the tink sound. this applies to all up/down menus. and
  all left/right tab selection :)"; "If there is only one session, and even if it is the saem one as current in an
  AI, play the select sound."; "Please no sound when I esc out of the session menu", "esc can continue to be silent".
  Not met (Disagreements 5 to 8).
- **Configuration** (Glenn, 2026-12-04): "all of this ui stuff should be configurable and setup via starlark.". The
  sounds are; the event-to-cue map is not (Disagreement 9).

## 9.10 Platform differences

- The overlay's cues (`startup`, `open`, `close`) exist on the desktop only. On Linux `startup` also plays when the
  `--toggle` listener stands in for the hotkey (`main.cpp:1020-1045`). iOS and Android play no launch cue.
- The session menu opens by click on the desktop only; on iOS and Android a double-tap opens the touch account menu
  (both play `open` in v1.0.19).
- The restart hand-over mute is desktop only.
- iOS mixes with other audio and obeys the Ring/Silent switch; Android plays as system sonification; macOS, Windows
  and Linux play at the default output's volume.
- System notifications sound on macOS, iOS, Linux and Windows; Android posts none.

## Disagreements

1. `sounds.cancel` character: live is a struck falling glide 455 to 335 Hz, 65 ms, gain 0.075 (config.json:135-140);
   the newest ruling (Glenn, 2026-12-04: "the escape sound is too solid", "cancel-c5 but lower pitched", "octave below
   new") asks for a thin tone that does not land. origin/main has it (#996).
2. One dialog accept cue: live plays no accept cue on the server dialog's Enter, a submitted secret, a vault name pick
   or the /logout dialog's Log out button (view.cpp:7417-7424; no chirp in the server/secret/vault code), while
   pickers and the account popover play `confirm`; ruling (Glenn, 2026-12-04): "a standard sound when pressing enter
   ... shared across all dialogs".
3. Close cue: Command-W closing a terminal tab plays no close cue, only the `tab` cue of the neighbour selected
   (view.cpp:8001-8030, :7545-7550); ruling (Glenn, 2026-12-04): "we should have a sound for cmd-w, same for on tabs
   when closed". AGENTS.md (origin/main:97) adds that the tab a close leaves selected plays no tab blip; live plays it.
4. Command-N plays no cue (view.cpp:8043-8047); ruling (Glenn, 2026-12-04): "cmd-n should have a sound too".
5. Session menu open cue: live plays the overlay's `open` (view.cpp:9386; touch account menu view.cpp:9473); ruling
   (Glenn, 2026-12-04): "play the up/down tink when you first open the session menu".
6. Session menu step at an end: live plays `step` on every Up/Down, even when the light stays (view.cpp:9344-9345);
   ruling (Glenn, 2026-12-04): "if i go up/down in the menu, but no selection is change, do not play the tink sound".
7. Session menu pick of the shown session: silent in live (view.cpp:9311-9312); ruling (Glenn, 2026-12-04): "If there
   is only one session, and even if it is the saem one as current in an AI, play the select sound."
8. Session menu Escape: live plays `cancel` (view.cpp:9347); ruling (Glenn, 2026-12-04): "Please no sound when I esc out
   of the session menu", "esc can continue to be silent".
9. Event-to-cue map in C++: which event plays which slot is fixed at each call site (9.5); ruling (Glenn, 2026-12-04):
   "all of this ui stuff should be configurable and setup via starlark."
10. `sounds.copy` default lives only in C++ (window_app.h:106), not in config.json; AGENTS.md (origin/main:98) says cue
    shapes are "configured in `policy/rules/config.json`, never in C++".
11. Keyboard first (Glenn, 2026-12-05: "Everything being keyboard navigable FIRST"): the session menu, and with it its
    `open` cue, opens only by a click (view.cpp:9352-9387); the touch account menu only by a double-tap
    (view.cpp:9441-9474). (#996 adds Command-Up/Down for the session menu; not live.)

No square edges: sound has no shapes; nothing to report.

## Merged, not yet live

Inline notes above; in short:

- #996 (21ec30c5): shaped and multi-part cue format (9.2); new `cancel` values (9.4, `cancel`; config only, may be
  live by hot reload); new slots `session_close`, `session_new`, `modal_open`, `session_menu_open`, `menu_open`,
  `menu_close` and entry `chick` (9.4, `copy`); overlay `open` on a reversed hide (9.5 Overlay); tab cue skipped after
  a close, close and new-session cues (9.5 Tabs); policy modals and `modalCue` (9.5 Modals); session menu cues and
  Command-Up/Down (9.5 Menus).
- #944 (04523ae9): Command-W asks, then archives (9.5 Tabs; its cues come with #996).
- #992 (8ce20b85): `NEXUS_SILENT=1` (9.7).
- PR #986 (Command-L, "Load" a session): in progress (open, unmerged); no cue in it is described here.

## Not yet configurable

Every item is C++; a customizer can change a slot's sound but not these.

1. Which event plays which slot: every call site in 9.5 (view.cpp:947, :1368, :1539, :1924, :5782, :5885, :5897,
   :5926, :6662, :7467, :7548, :7562, :7892, :9313, :9345, :9347, :9386, :9408, :9473, :9492, :9508, :9603;
   frame_host.cpp:662, :688, :1558, :2596, :2662; main.cpp:334, :1044, :1277)
2. Cue field defaults (`Chirp`), src/ui_audio_cue.h:18-20
3. Most notes, src/ui_audio_cue.h:23
4. Field ranges, window_app.cpp:621-626
5. Packing precision (whole Hz, whole ms, 1/65535 gain), src/ui_audio_cue.cpp:11-20
6. Strike envelope, src/ui_audio_cue.cpp:37
7. Note stepping, src/ui_audio_cue.cpp:39-46
8. Synth partials, src/ui_audio_cue.cpp:49
9. Synth single-note swell, src/ui_audio_cue.cpp:51-52
10. `copy` default value, window_app.h:106 (the slot itself is configurable)
11. Requested output format 48000 Hz, 2 channels, src/ui_audio.cpp:65
12. One voice, newest cue wins, src/ui_audio_session.cpp:5-7
13. Cut fade 5 ms, src/ui_audio.cpp:119
14. Ducking 0.7 per overlap, floor 0.35, src/ui_audio.cpp:121
15. Output stays open after a cue, src/ui_audio.cpp:93
16. Worker wait 150 ms, src/ui_audio.cpp:90
17. Stall time and replays, src/ui_audio_session.h:28-29
18. AudioQueue buffers, src/ui_audio_queue.cpp:10-11
19. Linux latency, libraries, stream name, device, src/ui_audio_pcm.h:48-52, src/ui_audio_pcm.cpp:136, :166
20. Android stream usage and content, src/ui_audio_aaudio.cpp:52-56
21. iOS Ambient category, src/platform_ios.mm:33
22. Lock-screen mute, view.h:489
23. Restart hand-over mute, main.cpp:819-820
24. /quiet scope (server + session + AI + account), frame_host.cpp:1457-1464, src/sound_choices.h:5-7
25. /quiet default (`quiet.txt`, written by hand only), src/ui_sounds.cpp:18
26. Tab cue rule (any change of the selected tab id), view.cpp:7546-7548
27. Dialog cue rule (first frame a card shows), view.cpp:7561-7562
28. Session menu step on every Up/Down, view.cpp:9344-9345
29. Session menu keys plain Up/Down/Enter/Escape, view.cpp:9323-9326
30. Send echo rule (blip counts, take-queue), frame_host.cpp:676-689, :1794, :1914-1915
31. Notification sound per platform: macOS/iOS default sound, src/platform_mac.mm:565, src/platform_ios.mm:146
32. Linux notification sound name, src/desktop_notify.cpp:413
33. Windows NIIF_NOSOUND, src/notice_tray.h:27-30
34. No global volume (no setting exists), src/ui_sounds.cpp:41-45

## Undetermined

- The first frame with a tab: `selectedId` starts as "none" (view.h:946), so the first frame that has a tab plays
  `tab` (view.cpp:7546-7548) unless the lock screen is up. Whether the hidden overlay builds frames before its first
  show, and so whether this tick plays at launch, on the first show (cut by `open`), or not at all, was not traced.
  Looked at main.cpp:979-1050, :1262-1280, :1840.
- The account dialog's list (view.cpp:7451-7468): whether Prax's menu items take Enter or arrow keys, so whether its
  `confirm` has a keyboard path. Prax is not in the repository.
- Whether a slash line sent to the AI (other than `/goal <text>`) shows as a Person entry. If it does, its echo blips
  (frame_host.cpp:676-689), since the press did not count it (:1794). Looked at frame_host.cpp:1770-1800; the
  server's entry kinds were not traced.
- The sample rate and channel count each backend actually opens: 48000/2 is requested; WASAPI, AAudio and Pulse may
  return another format, which the voice then uses (src/ui_audio.cpp:68-70). Prax's WASAPI backend was not read.
- Whether WASAPI runs shared or exclusive: inside Prax, not in src/ui_audio_prax.cpp.
- Whether the Prax dialog used for /logout plays any system sound of its own when it opens or closes. Not in the
  repository.
