# 6. Sound

This part specifies the window's sounds: the cues (type S1, what each sound is) and the event-to-cue map (type S2,
which sound plays when). It also covers how a cue is synthesised and played on each platform, the mute switches, and
the sound of a system notification. Keys, menus, modals, the prompt and notifications themselves are other parts; they
are named here by key only.

Line numbers are from the worktree at `origin/main` 9e91ef29 (UI-spec skeleton commit 31317a96).

## 6.0 How a cue's value reaches the window

- The shipped policy answers the window with `sounds`, passed through whole: `"sounds": config.get("sounds", {})`
  (`window.star:992`). So every cue the running window plays is the `config.json` `sounds` entry of the same name.
- The window reads the answer in `readSurface` (`src/window_app.cpp:708-766`). It first resets every slot to the C++
  default (`surface = {}`), then reads each slot by name. A slot the answer leaves out keeps the C++ default.
- The C++ default of a slot is the `Chirp` initialiser (`src/ui_audio_cue.h:26-30`): its gain is 0, so the slot is
  silent. The one exception is `copy`, whose C++ default is audible (`src/window_app.h:138`).
- `cmake/ui_defaults.cmake` generates nothing for `sounds`. Before the policy first answers, and in a window with no
  policy, every slot but `copy` is silent.
- A `sounds` value the window cannot read (a field out of range, a bad `parts`) makes the whole window answer invalid:
  `readSurface` returns false and the window refuses the answer with "invalid UI settings, ..."
  (`src/window_app.cpp:1128-1130`).
- Configurable: `sounds.<slot>` for every slot below, live, through a person's layer.

## 6.1 S1 Cues

### The cue format

A cue is one part, or 2 to 4 parts played one after another as one cue. Each part has the fields below. A field left
out keeps the `Chirp` default.

| key | value | source |
|---|---|---|
| `const:src/ui_audio_cue.h:26:Chirp.startHz` (field `from_hz`) | 440 | src/ui_audio_cue.h:26 |
| `const:src/ui_audio_cue.h:26:Chirp.endHz` (field `to_hz`) | 440 | src/ui_audio_cue.h:26 |
| `const:src/ui_audio_cue.h:26:Chirp.durationMs` (field `duration_ms`) | 50 | src/ui_audio_cue.h:26 |
| `const:src/ui_audio_cue.h:26:Chirp.gain` (field `gain`) | 0 | src/ui_audio_cue.h:26 |
| `const:src/ui_audio_cue.h:27:Chirp.synth` (field `synth`) | false | src/ui_audio_cue.h:27 |
| `const:src/ui_audio_cue.h:28:Chirp.notes` (field `notes`) | 1 | src/ui_audio_cue.h:28 |
| `const:src/ui_audio_cue.h:29:Chirp.attackMs/decayMs/sweepMs/gapMs` (fields `attack_ms`, `decay_ms`, `sweep_ms`, `gap_ms`) | 0 | src/ui_audio_cue.h:29 |
| `const:src/ui_audio_cue.h:30:Chirp.noise` (field `noise`) | false | src/ui_audio_cue.h:30 |
| `const:src/ui_audio_cue.h:34:kChirpMostNotes` | 4 | src/ui_audio_cue.h:34 |
| `const:src/ui_audio_cue.h:35:kChirpMostParts` | 4 | src/ui_audio_cue.h:35 |
| `const:src/window_app.cpp:715:from_hz range` | 40 to 8000 | src/window_app.cpp:715 |
| `const:src/window_app.cpp:716:to_hz range` | 40 to 8000 | src/window_app.cpp:716 |
| `const:src/window_app.cpp:717:duration_ms range` | 5 to 1500 | src/window_app.cpp:717 |
| `const:src/window_app.cpp:719:notes range` | 1 to kChirpMostNotes, a whole number | src/window_app.cpp:719-720 |
| `const:src/window_app.cpp:721:gain range` | 0 to 1 | src/window_app.cpp:721 |
| `const:src/window_app.cpp:722:attack_ms range` | 0 to 100 | src/window_app.cpp:722 |
| `const:src/window_app.cpp:723:decay_ms range` | 0 to 4000 | src/window_app.cpp:723 |
| `const:src/window_app.cpp:724:sweep_ms range` | 0 to 1000 | src/window_app.cpp:724 |
| `const:src/window_app.cpp:725:gap_ms range` | 0 to 1000 | src/window_app.cpp:725 |

Rules of the format (`src/window_app.cpp:712-757`):

- `from_hz` and `to_hz`: the pitch at the start and the end.
- `duration_ms`: the part's length, not counting `gap_ms`.
- `gain`: the level, 0 to 1. A cue whose first part has gain 0 is silent; nothing is opened or played for it
  (`src/ui_audio.cpp:34`, `src/ui_audio_cue.cpp:12`).
- `notes`: with 2 to 4, the part is that many equal notes instead of one glide.
- `synth`: a layered, bell-like timbre (6.1, "The synth").
- A part is *shaped* when any of `attack_ms`, `decay_ms`, `sweep_ms` or `noise` is set. A shaped part must have
  `notes` 1, or the answer is refused (`src/window_app.cpp:728-729`).
- `parts`: an array of 2 to `kChirpMostParts` parts, and nothing else beside it in the object
  (`src/window_app.cpp:740-741`). Each element is a part object, or the name (a string) of another `sounds` entry that
  is one part with no `parts` of its own. Every part in `parts` must have gain above 0 (`src/window_app.cpp:752`).
- Precision on the way to the voice (`src/ui_audio_cue.cpp:10-29`): pitches are rounded to whole Hz, durations,
  decays, sweeps and gaps to whole milliseconds, attack to tenths of a millisecond, gain to 1/65535 (a non-zero gain
  never rounds to 0).

### The synth

How the voice turns a part into samples (`src/ui_audio_cue.cpp:78-122`). `t` runs from 0 to 1 over the part (after its
gap); `s` is the sample count since the gap.

| key | value | source |
|---|---|---|
| `const:src/ui_audio_cue.cpp:102:strike` | `min(1, 10t) * (1 - t)^2` | src/ui_audio_cue.cpp:102 |
| `const:src/ui_audio_cue.cpp:93:synth partials` | `0.55 sin(p) + 0.25 sin(1.501 p) + 0.14 sin(2.008 p) + 0.06 sin(3 p)` | src/ui_audio_cue.cpp:93, :114 |
| `const:src/ui_audio_cue.cpp:116:synth single-note swell` | `sin(pi t)^2` | src/ui_audio_cue.cpp:116-117 |
| `const:src/ui_audio_cue.cpp:84:sweep curve` | `from + (to - from) * (1 - exp(-4 s / sweep))` | src/ui_audio_cue.cpp:84 |
| `const:src/ui_audio_cue.cpp:86:decay curve` | `exp(-6.907755 * max(0, s - attack) / decay)` | src/ui_audio_cue.cpp:86 |
| `const:src/ui_audio_cue.cpp:87:end fade` | `rate / 1000.0` samples (1 ms) | src/ui_audio_cue.cpp:87-88 |

**A plain part** (not shaped):
- One note: a sine whose pitch moves in a straight line from `from_hz` to `to_hz`. Its level is the strike: a fast
  rise over the first tenth, then a fall to nothing at the end.
- `notes` 2 to 4: the part is cut into that many equal notes. Note `k` holds one pitch, stepping evenly from `from_hz`
  (first note) to `to_hz` (last note). Each note has its own strike, so the level is 0 at every note's start and end and
  the steps never click. Equal pitches make a double tap.
- `synth`: the sine is replaced by the four partials. A single-note synth part swells and fades (`sin(pi t)^2`) instead
  of striking. A synth part with several notes keeps the strike per note.

**A shaped part** (always one note):
- Pitch: a straight line from `from_hz` to `to_hz`; with `sweep_ms`, the sweep curve instead (nearly at `to_hz` by
  `sweep_ms`, then holding), like a drum's kick.
- Level: a linear rise over `attack_ms`; then, with `decay_ms`, an exponential fall that reaches -60 dB `decay_ms`
  after the attack; and always a fade over the last millisecond so it never clicks off.
- `noise`: the wave is seeded white noise, the same samples every time, and the pitch fields do nothing (a tick).
- `synth` applies to a shaped part too (the four partials).

**Gap and parts:** `gap_ms` is silence before the part. The parts of a cue follow one another with no gap but their
own. The oscillator phase restarts at 0 for each part.

### The slots

The window has 20 slots (`src/window_app.cpp:759-765`). `config.json` defines 17 of them and one extra entry,
`chick`, that no slot reads. Three slots (`copy`, `menu_open`, `menu_close`) are not in `config.json`; they take the C++
default.

| key | value | source |
|---|---|---|
| `sounds.cancel.attack_ms` | 12 | config.json |
| `sounds.cancel.decay_ms` | 15 | config.json |
| `sounds.cancel.duration_ms` | 30 | config.json |
| `sounds.cancel.from_hz` | 285 | config.json |
| `sounds.cancel.gain` | 0.05 | config.json |
| `sounds.cancel.to_hz` | 285 | config.json |
| `sounds.chick.attack_ms` | 0.2 | config.json |
| `sounds.chick.decay_ms` | 5 | config.json |
| `sounds.chick.duration_ms` | 8 | config.json |
| `sounds.chick.gain` | 0.09 | config.json |
| `sounds.chick.noise` | true | config.json |
| `sounds.close.duration_ms` | 165 | config.json |
| `sounds.close.from_hz` | 680 | config.json |
| `sounds.close.gain` | 0.09 | config.json |
| `sounds.close.to_hz` | 245 | config.json |
| `sounds.modal_open.attack_ms` | 1 | config.json |
| `sounds.modal_open.decay_ms` | 45 | config.json |
| `sounds.modal_open.duration_ms` | 50 | config.json |
| `sounds.modal_open.from_hz` | 590 | config.json |
| `sounds.modal_open.gain` | 0.0207 | config.json |
| `sounds.modal_open.synth` | true | config.json |
| `sounds.modal_open.to_hz` | 590 | config.json |
| `sounds.session_menu_open.duration_ms` | 24 | config.json |
| `sounds.session_menu_open.from_hz` | 1660 | config.json |
| `sounds.session_menu_open.gain` | 0.012 | config.json |
| `sounds.session_menu_open.to_hz` | 1440 | config.json |
| `sounds.session_close.parts[0].attack_ms` | 1 | config.json |
| `sounds.session_close.parts[0].decay_ms` | 45 | config.json |
| `sounds.session_close.parts[0].duration_ms` | 50 | config.json |
| `sounds.session_close.parts[0].from_hz` | 590 | config.json |
| `sounds.session_close.parts[0].gain` | 0.0207 | config.json |
| `sounds.session_close.parts[0].synth` | true | config.json |
| `sounds.session_close.parts[0].to_hz` | 590 | config.json |
| `sounds.session_close.parts[1].attack_ms` | 3 | config.json |
| `sounds.session_close.parts[1].decay_ms` | 70 | config.json |
| `sounds.session_close.parts[1].duration_ms` | 60 | config.json |
| `sounds.session_close.parts[1].from_hz` | 300 | config.json |
| `sounds.session_close.parts[1].gain` | 0.0292 | config.json |
| `sounds.session_close.parts[1].to_hz` | 270 | config.json |
| `sounds.confirm.duration_ms` | 80 | config.json |
| `sounds.confirm.from_hz` | 580 | config.json |
| `sounds.confirm.gain` | 0.09 | config.json |
| `sounds.confirm.to_hz` | 920 | config.json |
| `sounds.dialog.duration_ms` | 70 | config.json |
| `sounds.dialog.from_hz` | 465 | config.json |
| `sounds.dialog.gain` | 0.07 | config.json |
| `sounds.dialog.to_hz` | 620 | config.json |
| `sounds.discard.duration_ms` | 24 | config.json |
| `sounds.discard.from_hz` | 750 | config.json |
| `sounds.discard.gain` | 0.045 | config.json |
| `sounds.discard.to_hz` | 250 | config.json |
| `sounds.hold.gain` | 0 | config.json |
| `sounds.nudge.duration_ms` | 220 | config.json |
| `sounds.nudge.from_hz` | 660 | config.json |
| `sounds.nudge.gain` | 0.053 | config.json |
| `sounds.nudge.notes` | 2 | config.json |
| `sounds.nudge.synth` | false | config.json |
| `sounds.nudge.to_hz` | 990 | config.json |
| `sounds.open.duration_ms` | 145 | config.json |
| `sounds.open.from_hz` | 310 | config.json |
| `sounds.open.gain` | 0.11 | config.json |
| `sounds.open.to_hz` | 820 | config.json |
| `sounds.ready.duration_ms` | 320 | config.json |
| `sounds.ready.from_hz` | 285 | config.json |
| `sounds.ready.gain` | 0.12 | config.json |
| `sounds.ready.to_hz` | 1140 | config.json |
| `sounds.send.duration_ms` | 65 | config.json |
| `sounds.send.from_hz` | 520 | config.json |
| `sounds.send.gain` | 0.045 | config.json |
| `sounds.send.to_hz` | 690 | config.json |
| `sounds.session_new.attack_ms` | 6 | config.json |
| `sounds.session_new.decay_ms` | 90 | config.json |
| `sounds.session_new.duration_ms` | 60 | config.json |
| `sounds.session_new.from_hz` | 500 | config.json |
| `sounds.session_new.gain` | 0.08 | config.json |
| `sounds.session_new.to_hz` | 650 | config.json |
| `sounds.startup.duration_ms` | 850 | config.json |
| `sounds.startup.from_hz` | 185 | config.json |
| `sounds.startup.gain` | 0.11 | config.json |
| `sounds.startup.synth` | true | config.json |
| `sounds.startup.to_hz` | 555 | config.json |
| `sounds.step.duration_ms` | 24 | config.json |
| `sounds.step.from_hz` | 1660 | config.json |
| `sounds.step.gain` | 0.012 | config.json |
| `sounds.step.to_hz` | 1440 | config.json |
| `sounds.tab.duration_ms` | 42 | config.json |
| `sounds.tab.from_hz` | 710 | config.json |
| `sounds.tab.gain` | 0.07 | config.json |
| `sounds.tab.to_hz` | 510 | config.json |
| `const:src/window_app.h:138:copyChirp` (slot `sounds.copy`, not in config.json) | `{1600, 480, 32, 0.04f}` (from_hz, to_hz, duration_ms, gain) | src/window_app.h:138 |
| `const:src/window_app.h:139:menuOpenChirp` (slot `sounds.menu_open`, not in config.json) | the `Chirp` default (gain 0: silent) | src/window_app.h:139 |
| `const:src/window_app.h:139:menuCloseChirp` (slot `sounds.menu_close`, not in config.json) | the `Chirp` default (gain 0: silent) | src/window_app.h:139 |

What each sounds like, and where it plays (the full conditions are in 6.3):

#### `open`
A plain, struck, rising glide. The overlay showing (desktop only).

#### `close`
A plain, struck, falling glide. The overlay hiding (desktop only). It is never the close of a tab or session
(`src/window_app.h:141-142`).

#### `startup`
A long, slow, rising synth glide that swells and fades. Once at launch, when the overlay's hotkey (or Linux's toggle
listener) is in place (desktop only).

#### `tab`
A short, struck, falling glide. The selected tab changes.

#### `step`
A very quiet, very short, high falling tick. A menu's or picker's lit row moves.

#### `session_menu_open`
The same sound as `step` (identical values, separate slot). The session menu opens.

#### `confirm`
A struck, rising glide. Accepting: a modal's yes, a pick in a menu, a picker or a dialog.

#### `cancel`
A thin, flat, shaped tone: a short rise, then a quick decay. Backing out of a modal.

#### `modal_open`
A shaped synth bell at one pitch with a fast decay. It is the same sound as the first part of `session_close` (identical
values). A modal whose declaration says `open_cue` shows with it.

#### `session_close` (the close cue)
Two shaped parts, high then low: the struck synth bell (as `modal_open`), then a plain tone about an octave lower,
falling a little. A tab or AI session closed.

#### `session_new`
One shaped part: a short rising note with a short attack and an exponential decay; no click before it. Command-N making
a new session.

#### `send`
A quiet, short, struck, rising glide (the send blip). A prompt sent.

#### `hold`
Silent as shipped (gain 0). A draft joining the queued bubble.

#### `nudge`
Two struck sine notes, the second higher (a rising two-note chime). The nudge, real or cosmetic.

#### `discard`
A quiet, very short, struck, falling glide. Command-Delete clearing a non-empty composer.

#### `dialog`
A struck, rising glide. The account selector, the account picker menu or the secret ask card appearing.

#### `ready`
A long, loud, struck, wide rising glide. An account finishing its sign-in.

#### `copy` (C++ only)
A quiet, short, struck, falling glide. Text copied to the clipboard.

#### `menu_open`, `menu_close` (C++ only)
Silent (gain 0). Each call site checks `gain > 0` before playing, so they cost nothing unless a person configures them.
`menu_open` is the touch account menu opening; `menu_close` is Escape out of the session menu.

#### `chick` (no slot)
A shaped noise tick. No slot reads `sounds.chick`; it exists to be named from another cue's `parts`. As shipped no cue
names it, so it never plays (see Disagreements).

## 6.2 Playing a cue

### The path

1. A call site asks `View::chirp(cue)` (`src/view.h:496-498`), or calls `View::playChirp` directly (the menu sites,
   6.3), or, on the desktop, `App::play` (`src/main.cpp:187`) for the overlay's cues.
2. `View::chirp` plays nothing while the lock screen shows (`lockScreen`). `playChirp` and `App::play` do not check
   the lock (see 6.3 notes).
3. `playChirp` is `UiSounds::play` (`src/ui_sounds.cpp:11`, `:41-45`), the one path for every client (desktop
   `main.cpp:874`, iOS `main_ios.cpp:764`, Android `main_android.cpp:811`). It plays nothing while `held` says so (the
   desktop only, while a restart hands the window over to the new process: `src/main.cpp:874-875`). It sets the voice's
   quiet from the selected conversation's /quiet choice, then hands the cue to the voice.
4. `UiAudio::play` (`src/ui_audio.cpp:33-46`) drops the cue when its gain is 0, when `NEXUS_SILENT=1`, or when the
   voice is quiet. Otherwise it packs the cue into a ticket and wakes the worker.
5. The worker opens the platform output if none is open, and the output's render callback plays the cue.

### The voice

| key | value | source |
|---|---|---|
| `const:src/ui_audio.cpp:78:requested format` | `{48000, 2}` (Hz, channels) | src/ui_audio.cpp:78 |
| `const:src/ui_audio.h:34:kSlots` | 8 | src/ui_audio.h:34 |
| `const:src/ui_audio.cpp:132:cut fade` | `rate_ / 200` samples (5 ms) | src/ui_audio.cpp:132 |
| `const:src/ui_audio.cpp:134:duck` | `sounding ? max(0.35f, duck_ * 0.7f) : 1.0f` | src/ui_audio.cpp:134 |
| `const:src/ui_audio.cpp:103:worker wait` | 150ms | src/ui_audio.cpp:103 |
| `const:src/ui_audio_session.h:28:kUiAudioStallMs` | 300 | src/ui_audio_session.h:28 |
| `const:src/ui_audio_session.h:29:kUiAudioReplays` | 2 | src/ui_audio_session.h:29 |

- One voice. A cue asked for while another waits replaces it: the newest wins (`src/ui_audio_session.cpp:5-7`).
- A new cue starts at once, never waiting for the one playing. The one playing fades out under it over the cut fade.
  A cue that starts while another still sounds is ducked, more for each repeat, down to the floor in the table; a cue
  that starts on silence plays at full level (`src/ui_audio.cpp:125-145`).
- Output is mono, the same sample on every channel, clamped to -1..1 (`src/ui_audio.cpp:173-174`).
- The output stays open after a cue ends ("Drained" keeps it open, `src/ui_audio.cpp:106`). It closes only on /quiet
  or when it is lost, and opens again on the next cue.
- Lost output: when no render has come for `kUiAudioStallMs` with a cue in hand, the output is let go and the newest
  untaken cue is handed to a fresh output, at most `kUiAudioReplays` times in a row, then dropped
  (`src/ui_audio_session.cpp:46-71`).
- An output that does not start drops its cue; the next cue tries again. The first refusal of a streak and the
  recovery are each logged once to nexus.log (`src/ui_audio.cpp:50-65`).
- Playback only: no backend touches audio input (`src/ui_audio_output.h:1-10`).

### Per platform

| Platform | Output | Notes |
|---|---|---|
| macOS | AudioQueue, float32, 3 buffers of 512 frames (`src/ui_audio_queue.cpp:10-11`) | Chosen over Core Audio's default-output unit, which asked macOS for the microphone (`src/ui_audio_output.h:3-7`). Log words "apple audioqueue". |
| iOS, iPadOS | the same AudioQueue (`src/ui_audio_queue.cpp`) | At launch the app sets the audio session category to Ambient (`mixSoundsWithOthers`, `src/platform_ios.mm:31-36`, called at `src/main_ios.cpp:763`): cues mix with other apps' audio and follow the Ring/Silent switch. If that fails, a line is logged and a cue may pause other audio. |
| Windows | Prax WASAPI, asked for by name (`src/ui_audio_prax.cpp:28-31`) | Log words "windows wasapi". |
| Linux | PulseAudio simple API (`libpulse-simple.so.0`, stream name "ui sounds"), else ALSA (`libasound.so.2`, device "default"), loaded at run time (`src/ui_audio_pcm.h:48-52`, `src/ui_audio_pcm.cpp:136`, `:166`) | Target latency `kPcmLatencyMs` 30 (`src/ui_audio_pcm.h:52`). PipeWire serves the Pulse API through pipewire-pulse. With neither, one line says the sounds need PipeWire's pipewire-pulse, PulseAudio or ALSA (`src/ui_audio_linux.cpp:26-32`). |
| Android | AAudio, output, float, low latency, shared, usage ASSISTANCE_SONIFICATION, content SONIFICATION (`src/ui_audio_aaudio.cpp:44-60`) | The system's volume for its own sounds sets the level; ringer silent/vibrate and Do Not Disturb mute it; no audio focus is taken, so music keeps playing (`src/ui_audio_aaudio.h:9-13`). |

### Mute and quiet

There are four switches, from widest to narrowest:

1. **`NEXUS_SILENT=1`** in the environment (exactly "1"; `src/ui_audio_output.h:40-43`). The voice never starts and no
   output is ever opened (`src/ui_audio.cpp:34`, `:78`). On the desktop it also stops system notifications
   (`src/main.cpp:2206-2208`). Every test, screenshot, mock and bench run sets it.
2. **The lock screen.** `View::chirp` plays nothing while `lockScreen` is set (`src/view.h:496-498`), so no sound says
   what an AI did. The overlay's own cues and the menu sites do not go through it (6.3 notes).
3. **The restart hand-over** (desktop): the old window plays nothing while a restart is in progress
   (`src/main.cpp:874-875`).
4. **/quiet and /loud**, per conversation. The commands `/quiet`, `/quiet on`, `/quiet off` and `/loud`
   (`window.star:1192-1193`) are window commands (`window.star:194-195`); `/quiet off` and `/loud` turn sound on.
   - The conversation key is the server's name, a space, and the sound scope: the session id, AI name and account of
     the session the selected AI tab shows, or `local <tab>` without a link (`src/frame_host.cpp:1558-1565`,
     `src/sound_choices.cpp:17-19`).
   - No AI conversation selected: the key is empty, the cue plays at the default, and /quiet is refused with the
     problem line "Select a connected AI conversation to change its sound." (`src/ui_sounds.cpp:30-32`; words are T1).
   - The choice is kept in the client home: `quiet.txt` holds the default ("on\n" makes every conversation quiet by
     default; nothing in the window writes it), and `session-quiet.txt` one row per conversation whose choice differs
     from the default (`src/sound_choices.h:9-10`, `src/ui_sounds.cpp:15-24`). Default with no files: loud.
   - Before each cue, the voice's quiet is set from the selected conversation's choice (`src/ui_sounds.cpp:43`). So
     /quiet silences every cue while that conversation is selected (including tab, menu and overlay cues), and none
     while another is.
   - Turning quiet on drops any waiting cue and closes the output (`src/ui_audio_session.cpp:9-12`, `:39`).
   - A client with no home (a window that shows a state file) never wires /quiet: every conversation is loud
     (`src/ui_sounds.h:27-29`).
   - /quiet does not affect system notifications.

There is no global volume setting. Each cue's level is its `gain`. The platform's own volume applies.

### System notification sounds

A system notification (posted for an unseen session that needs the person; the notification part owns when) plays the
platform's own notification sound, never a `sounds` cue.

- Whether it sounds: `ui_flags.notification_sound` (copied per notice at `src/frame_host.cpp:2260`), and
  `ui_flags.notification_when_active`: while nexus is the active app and that flag is off, the notice has neither
  banner nor sound (`src/notice_look.h:18-21`).

| Platform | With sound | Without sound |
|---|---|---|
| macOS | `UNNotificationSound.defaultSound` (`src/platform_mac.mm:611`) | `nil` |
| iOS | `UNNotificationSound.defaultSound` (`src/platform_ios.mm:146`) | `nil` |
| Linux | hint `sound-name` = `"message-new-instant"` (freedesktop sound naming) | hint `suppress-sound` true (`src/desktop_notify.cpp:413-414`) |
| Windows | balloon flags without `NIIF_NOSOUND` | with `NIIF_NOSOUND` (`src/notice_tray.h:29-31`, `src/platform_win.cpp:302`) |
| Android | no system notification is posted (`main_android.cpp` sets no `host.notify`) | |

| key | value | source |
|---|---|---|
| `const:src/desktop_notify.cpp:413:Linux notification sound-name` | "message-new-instant" | src/desktop_notify.cpp:413 |

## 6.3 S2 Event-to-cue map

Every call site that plays a cue. "chirp" means `View::chirp` (muted by the lock screen); "direct" means `playChirp` or
`App::play` (not muted by the lock screen). All are muted by /quiet, `NEXUS_SILENT` and a gain of 0.

### Overlay and launch (desktop only: macOS, Windows, Linux)

| event | condition | slot | source line |
|---|---|---|---|
| overlay hides | the window was shown to the person (`shown`); direct | `close` | src/main.cpp:369 |
| overlay shows, reversing a hide still fading out | direct | `open` | src/main.cpp:413 |
| overlay shows (its revealed frame is ready, overlay mode) | direct | `open` | src/main.cpp:1350 |
| launch | the overlay window exists and the hotkey registered (Linux: or the `--toggle` listener started); not played when registration failed; direct | `startup` | src/main.cpp:1111 |

### Prompt and sending (LOCKED table, AGENTS.md:156-168)

The window.star rule (`window.star:1220-1263`) turns the key into ops; `promptKey` plays the cue on the press.

| event | condition | slot | source line |
|---|---|---|---|
| nudge (empty Enter, nothing held; Command-Enter on nothing; full send; force full send) | the plan has `nudge` and the tab is an AI's; every press; chirp | `nudge` | src/view.cpp:5778 |
| Enter on text (hold) | `hold_on_enter` (shipped on) and the draft was added to the held bubble; chirp | `hold` (silent) | src/view.cpp:5881 |
| release: empty Enter sends the held bubble; Command-Enter with a bubble | not a nudge plan (the full send's one sound is the nudge), something to send (held text or ready attachments), and the window did not refuse the send; chirp | `send` | src/view.cpp:5893 |
| send or queue of the draft | AI tab; the text is not empty and either does not start with `/` or is `/goal <text>` (`View::goalSetText`, `src/view.h:867-879`), or attachments are ready; not refused; chirp | `send` | src/view.cpp:5918-5922 |
| a person's prompt shows in the server's transcript | not already blipped by this window on the press (`blipped_`), not the prompt merged by a take-queue (`takes_`); for example a prompt sent from another device; chirp | `send` | src/frame_host.cpp:676-690 |

Notes:
- Window commands (`/help`, `/clear`, `/logout`, `/restart`, `/stop`, `/close`, `/quit`, `/quiet`, `/loud`,
  `/secrets`, `/model`, `/effort`) return before any send cue: they are silent. Of the slash lines sent to the AI, only
  `/goal <text>` blips; `/goal`, `/goal clear` and `/goal off` do not.
- Every prompt this window sends counts one mark in `blipped_` (`src/frame_host.cpp:1958`), and Command-N's opening
  prompt counts too (`:1093-1097`), so the echo of each is silent. The take-queue clears the marks and sets `takes_`
  (`:2078-2079`): the merged prompt that follows makes no blip.
- A refused send (`sendRefused`) is decided before the cue, so it makes no sound.

### Tabs, sessions and the composer

| event | condition | slot | source line |
|---|---|---|---|
| selected tab changes | the selected tab's id differs from last frame and the previous tab still exists (a tab shown because the selected one closed plays nothing, so it does not cut the close cue); chirp | `tab` | src/view.cpp:7543-7549 |
| close key (CloseTab / CloseTerminal) | a tab exists, it is not the primary chat, and it is closable (`closable` from window.star); on the press, before the close; chirp | `session_close` | src/view.cpp:8178 |
| Command-W archives a session (the modal's yes, or at once when the session is clean) | the tab shows a session that can be archived; before the sends; chirp | `session_close` | src/frame_host.cpp:1632 |
| Command-W on a new session's page before the server made it | the page exists; chirp | `session_close` | src/frame_host.cpp:1644 |
| Command-N | a new session is made (not while one is already being made; not on key repeat); before the create goes; chirp | `session_new` | src/frame_host.cpp:2102 |
| Command-Delete (clear composer) | the draft, the held bubble or the attachments are not empty; chirp | `discard` | src/view.cpp:8051-8054 |
| sign-in finished | a claimed account needed sign-in last state and does not now; chirp | `ready` | src/frame_host.cpp:664 |

Notes:
- Command-W with fewer than 2 live sessions takes the close key's rule (CloseTab, above); with 2 or more and a dirty
  session it opens the `archive_session` modal (`src/view.cpp:8221-8256`), whose cues are below.
- `/close` (Delivery::CloseSession, `src/frame_host.cpp:2118-2125`) plays no cue.

### Copy

| event | condition | slot | source line |
|---|---|---|---|
| copy chord with an AI-text selection | not a key repeat; the clipboard write succeeded; chirp | `copy` | src/frame_host.cpp:2793-2796 |
| copy through the transcript selection (pointer selection's copy) | the clipboard write succeeded; chirp | `copy` | src/frame_host.cpp:2876-2880 |
| copy or cut of a quote in the prompt | `ui_keys.copy` or `ui_keys.cut` over a selected quote; the write succeeded; chirp | `copy` | src/view.cpp:6657-6658 |
| copy_message binding | an AI tab and a message to copy; the write succeeded; chirp | `copy` | src/view.cpp:8013-8025, :941-944 |

### Modals and dialogs

| event | condition | slot | source line |
|---|---|---|---|
| a policy modal opens | its declaration has `open_cue` and `modal_open` has gain above 0; chirp | `modal_open` | src/view.cpp:9506-9508 |
| Enter on a policy modal | not a repeat, no modifiers; the modal's yes; chirp, unless `own_cue` (then the action's own cue) | `confirm` | src/frame_host.cpp:2758, src/view.cpp:9527 |
| a policy modal's yes button | as above | `confirm` | src/view.cpp:7737, :9527 |
| a press outside a policy modal | its no; plays unless the declaration says `cancel_cue` false | `cancel` | src/view.cpp:7697, :9527 |
| Escape out of any modal kind (help sheet, policy modal, secret, server, account dialog or modal, account selector, model and effort pickers) | a modal shows (`openModal`); on the key, before anything else; always (`cancel_cue` is not consulted); chirp | `cancel` | src/view.cpp:10085-10089 |
| a name picked in the vault's names page | click, or confirm key on the selected name; chirp | `confirm` | src/view.cpp:6976 |
| the secret ask card submitted | Enter, or a paste, with a non-empty value; chirp | `confirm` | src/view.cpp:7031-7032 |
| a row picked in the account dialog | a signed-in account that is not current; chirp | `confirm` | src/view.cpp:7462-7463 |
| the server dialog's Enter | chirp | `confirm` | src/view.cpp:7792-7793 |
| the account picker's select or sign_in action | chirp | `confirm` | src/frame_host.cpp:1704-1705 |
| a model or effort picked (`choose:`) | a picker is open; chirp | `confirm` | src/view.cpp:1363-1364 |
| a dialog appears | the account selector card, the account picker menu (`view.accountMenu`) or the secret ask card shows this frame and did not last frame; chirp | `dialog` | src/view.cpp:7562-7563 |

Shipped declarations (`window.star:246-278`); configurable: `modals.<id>.own_cue`, `.cancel_cue`, `.open_cue`.

| key | value | source |
|---|---|---|
| `window.star:_MODAL_DEFAULTS["own_cue"]` | False | window.star:250 |
| `window.star:_MODAL_DEFAULTS["cancel_cue"]` | True | window.star:251 |
| `window.star:_MODAL_DEFAULTS["open_cue"]` | False | window.star:252 |
| `window.star:_modals["archive_session"]["own_cue"]` | True | window.star:265 |
| `window.star:_modals["archive_session"]["open_cue"]` | True | window.star:265 |

So, as shipped: "Archive session?" shows with `modal_open`; its yes plays `session_close` alone (from
`archiveSession`); its no plays `cancel`. "Log out of {account}?" shows silently; yes plays `confirm`; no plays
`cancel`. The Disconnected card and the lock screen are not modal kinds: Escape there plays nothing.

### Menus and pickers

| event | condition | slot | source line |
|---|---|---|---|
| session menu opens by Command-Up/Down | an AI tab with sessions; `session_menu_open` gain above 0; direct | `session_menu_open` | src/view.cpp:9669 |
| session menu opens by a click on the selected AI's tab | one click (not a double-click) on the selected AI tab with 2 or more live sessions; desktop only; direct | `session_menu_open` | src/view.cpp:9871 |
| session menu light moves by key (Command-Up/Down, or `ui_keys.previous`/`next`) | the lit row changed (no cue at an end; with `ui_flags.session_menu_repeats` a held key steps on repeat); direct | `step` | src/view.cpp:9633-9635, :9647, :9831 |
| session menu row hovered by the pointer | the hovered row changed to a row; direct | `step` | src/view.cpp:9892-9893 |
| session menu pick (Enter or click release) | every pick, the shown session and a one-row menu included; direct | `confirm` | src/view.cpp:9737-9738 |
| Escape out of the session menu | `menu_close` gain above 0 (shipped: silent); chirp | `menu_close` | src/view.cpp:9835 |
| session menu follows a Command tab key | no cue of its own; the tab cue plays if the tab changed | `tab` | src/view.cpp:9676-9706 |
| touch account menu opens (double-tap on the AI tab; iOS, Android) | `menu_open` gain above 0 (shipped: silent); direct | `menu_open` | src/view.cpp:9958 |
| touch account menu row hovered | the hovered row changed to a row; direct | `step` | src/view.cpp:9976-9977 |
| touch account menu account picked | a signed-in account that is not current; a key row runs its binding (that binding's cue); a sign-in row opens the account dialog; direct | `confirm` | src/view.cpp:9992-9993 |
| account selector or model/effort picker highlight moves | the card was already showing and the lit row changed; chirp | `step` | src/view.cpp:1539-1542 |
| account picker popover highlight moves | the popover was already showing and the lit account changed; chirp | `step` | src/view.cpp:1925-1927 |

Notes:
- The direct sites (`playChirp`, `App::play`) are not muted by the lock screen. The menus cannot be reached while
  locked in normal use; the overlay's `open`, `close` and `startup` can play while the lock screen is set.
- No cue plays on key repeat except the session menu's step with `ui_flags.session_menu_repeats`.

## 6.4 Owner rules about sounds (AGENTS.md)

- Close cue, AGENTS.md:91 (Glenn, 2026-12-04): "we should have a sound for cmd-w, same for on tabs when closed, and AI
  session when closed. iconic, for closing a session, and distinct from other sounds."; "please don't play the close
  overlay sound when i go cmd-w on an ai session", "that's really confusing."; "for the cmd-w sound, the second sound
  should be lower than the first ok". It is one slot, `sounds.session_close`, requested only through
  `View::chirpClosed`, in place of a dialog's accept cue, never both; the tab a close leaves selected plays no tab blip;
  it is defined in `config.json`, never in C++, and is never the overlay's `close`. Tests keep it distinct:
  `ui_audio_cue_unit` fails when it comes within 3 of 9 margins of another cue, and `session_menu_unit`
  `everyCloseRequestsTheCloseCueOnce`.
- New session, AGENTS.md:92 (Glenn, 2026-12-04): "cmd-n should have a sound too", "rising in tone", "chick-ah", "ah is
  up"; later "remove the high click from the cmd-n session. rest is ok". Once on the press; every shape lives in
  `config.json`, never in C++.
- Escape out of a modal, AGENTS.md:93 (Glenn, 2026-12-03): "Feels like we should have a consistent sound when you esc
  backout of a modal popup"; (2026-12-04) "the escape sound is too solid", "it feels too much like something was done.
  whereas, it was selected that something is NOT done", "cancel-c5 but lower pitched", "octave below new". A popup with
  no cancel plays nothing.
- One pair of modal cues, AGENTS.md:250 (Glenn, 2026-12-04): "there should be a standard sound when pressing enter on
  the accept close session, and the esc close session, shared across all dialogs when you go enter, vs. esc".
- Archive modal shows with a cue (`window.star:262-263`, Glenn, 2026-12-04): "or possibly, play the sound when it
  shows?", "the higher pitched on", "then the exit sound makes sense".
- Prompts and sending, LOCKED, AGENTS.md:145 (Glenn, 2026-12-02): "the design is now locked. no more changes to
  prompting and queing, knight rider, sounds, interrupt, nudge, and full send OK?". The table at AGENTS.md:156-168 names
  the sound of each key (hold, send, nudge; "no send sound" on every nudge). Its rules:
  - Rule 3: sounds play on the input event, first: "it should immediately correspond (as with all sound effects) to
    the input event" / "play it *first*". The server's later echo is silent.
  - Rule 4: "One sound per press, never on key repeat. A new sound cuts the one playing with a 5 ms fade, and repeated
    presses are ducked" ("i get stacking sounds, which clip").
  - Rule 5: "keep the stuff open." / "don't close it every time you play a sound".
  - Cosmetic nudge (window.star:1224-1225): "If there is NOTHING to interrupt the AI for. play the fucking sound and
    thing and make it cosmetic."; "There is no silent full send" (window.star:1247-1250).
- Session menu, AGENTS.md:345 (Glenn, 2026-12-04): "if i go up/down in the menu, but no selection is change, do not
  play the tink sound. this applies to all up/down menus. and all left/right tab selection :)"; "If there is only one
  session, and even if it is the saem one as current in an AI, play the select sound.", "esc can continue to be
  silent". Code comments add "play the up/down tink when you first open the session menu" (`src/view.cpp:9667-9668`) and
  "Please no sound when I esc out of the session menu" (`src/view.cpp:9833`).
- Tab keys, AGENTS.md:346: "the same stops, key repeat and tab cue (none when the selection stays)".
- Configuration, AGENTS.md:349 (Glenn, 2026-12-04): "all of this ui stuff should be configurable and setup via
  starlark."
- Silence in tests, AGENTS.md:369: every run that is not the person's own sets `NEXUS_SILENT=1`; no cue reaches a
  device and no notification is posted.

## 6.5 Platform differences (summary)

- Overlay cues (`open`, `close`, `startup`) exist on the desktop only. On Linux the startup cue also plays when the
  `--toggle` listener stands in for the hotkey (`src/main.cpp:1088-1111`).
- The session menu opens by click on the desktop only; on iOS and Android (touch screens) it opens by Command-Up/Down
  only, and a double-tap opens the touch account menu instead (`src/view.cpp:9712-9726`, `:9918-9921`).
- The restart hand-over mute is desktop only.
- iOS sets the Ambient audio session (mixes, obeys the Ring/Silent switch). Android plays as system sonification
  (system-sounds volume, silent modes, Do Not Disturb). macOS, Windows and Linux play at the default output's volume.
- System notifications: sound on macOS, iOS, Linux and Windows per 6.2; none on Android.
- `NEXUS_SILENT` stops notifications on the desktop only (`src/main.cpp:2206`); the iOS app posts regardless
  (`src/main_ios.cpp:380-383`).

## 6.6 Disagreements

1. `sounds.cancel` length and attack: `config.json` gives `duration_ms` 30, `attack_ms` 12, `decay_ms` 15; AGENTS.md:93
   says "a thin flat 285 Hz tone, 60 ms, that comes in over 25 ms", and docs/policy.md:1385 says "a thin flat 285 Hz
   tone of 60 ms that rises over 25 ms".
2. `sounds.session_new` shape: `config.json` is one shaped part with no click (matching AGENTS.md:92 "no click before
   it"); docs/policy.md:1387 says "the chick, then a short rising note ... 10 ms after it".
3. `sounds.chick`: `config.json` ships it and docs/policy.md:1387 says it is shared by cues by name; no shipped cue names
   it, so it is dead data in the vanilla window.
4. Own-cue slot: the code plays `sounds.session_close` for an archive's yes (`src/frame_host.cpp:1632`); AGENTS.md:250
   says the declaration "plays `sounds.close` instead of the accept cue", and AGENTS.md:353 says a clean archive plays
   "`sounds.close` once". AGENTS.md:91 says the close cue "is never the overlay's `close`".
5. `cancel_cue`: `src/view.cpp:9524-9525` quotes Glenn "Archive session popup, don't play anything on exit (esc)" next
   to `cancel_cue`; but `window.star:265` does not set `cancel_cue` False for `archive_session`, and `dismissModal`
   (`src/view.cpp:10089`) plays `cancel` on Escape without consulting `cancel_cue`. In the vanilla window Escape on
   "Archive session?" plays `cancel` (which matches AGENTS.md:91 "a dialog backed out of plays `sounds.cancel` alone").
   A fork's `cancel_cue: false` silences only the press outside.
6. Session menu cues: AGENTS.md:349 lists its cues as `sounds` (`step`, `confirm`, `cancel`); the code plays
   `session_menu_open` on open and `menu_close` (silent) on Escape, never `cancel` (`src/view.cpp:9669`, `:9835`).
7. Close of a session by `/close`: AGENTS.md:91 says the close cue is called "by any later close of a tab or session";
   `/close` (`src/frame_host.cpp:2118-2125`) plays no cue.
8. Output lifetime: `src/ui_audio_session.h:5-6` says the worker "lets it go once the last tone has drained"; the code
   keeps it open on drain (`src/ui_audio.cpp:106`), as AGENTS.md rule 5 requires.
9. C++ fallback vs config: without a policy every slot but `copy` is silent (`Chirp` gain 0); with the shipped policy
   17 slots are audible or set. The `copy` value lives only in C++ (`src/window_app.h:138`), against AGENTS.md:92
   "every shape configured in `policy/rules/config.json`, never in C++".
10. docs/policy.md:1361 says the window policy's `sounds` has "`tab` and `confirm` cues"; the window reads 20 slots.

## 6.7 Undetermined

- Whether a slash line sent to the AI (other than `/goal <text>`) shows as a Person entry in the server's transcript. If
  it does, its echo blips in `pollLink` (`src/frame_host.cpp:683-690`), since the press did not count it in `blipped_`
  (`:1958`). Looked at `src/frame_host.cpp:1093-1097`, `:1950-1960`; the server's entry kinds were not traced.
- The sample rate and channel count each backend actually opens (48000/2 is requested; WASAPI, AAudio and Pulse may
  return another format, which the voice then uses). Looked at `src/ui_audio_prax.cpp`, `src/ui_audio_aaudio.cpp`,
  `src/ui_audio_pcm.cpp`; Prax's WASAPI backend was not read.
- Whether WASAPI runs shared or exclusive. Not visible in `src/ui_audio_prax.cpp`; it is inside Prax.
- Whether the iOS overlay-less app plays `startup` at all: no call site in `main_ios.cpp` or `main_android.cpp` plays it,
  so the spec says it does not; no test was found that states this.
