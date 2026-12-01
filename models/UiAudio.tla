------------------------------ MODULE UiAudio ------------------------------
(***************************************************************************)
(* The UI voice: nexus::UiAudioSession (src/ui_audio_session.h) and the    *)
(* worker of nexus::UiAudio (src/ui_audio.cpp) that runs it.               *)
(*                                                                         *)
(* A cue waits (`queued`) until the worker opens an output for it. The     *)
(* worker sees the cue (`phase` "opening"), lets the lock go while it      *)
(* opens the output, and takes the lock again to say how it went: the      *)
(* person may ask for cues or turn quiet on or off meanwhile. The output   *)
(* is opened afresh per burst on the default device, which may refuse to   *)
(* start (`device` "refuses": Core Audio out of wired memory, 2026-11-29), *)
(* start and never render ("stops"), or work ("ok"). An open output that   *)
(* renders (`alive`) takes the cue handed to it (`inHand`) and plays it    *)
(* (`playing`); it may die under the worker mid-burst (its device gone, a  *)
(* sleep, coreaudiod restarted). Every render is counted, and `unheard` is *)
(* a render the worker has not looked at yet; a look that hears one starts *)
(* the replays afresh.                                                     *)
(*                                                                         *)
(* The worker looks at the open output and lets it go (`phase` "closing", *)
(* `why`) when the burst has drained, when the voice turns quiet, and,     *)
(* with Watchdog, when it has work in hand and no render comes (the        *)
(* session's kUiAudioStallMs, abstracted: an alive output always renders   *)
(* in time). The look takes back the cue the output never took             *)
(* (`untaken`); the worker then lets the lock go to destroy the output,    *)
(* and takes it again to say it is closed: the person may act meanwhile.   *)
(* A lost output's cue goes to the next output, at most Replays times      *)
(* without a render heard, then it is dropped.                             *)
(*                                                                         *)
(* `last` is a ghost: what became of the newest cue the person asked for.  *)
(* The environment (requests, device changes and deaths, quiet toggles) is *)
(* bounded, so every behaviour comes to rest and the liveness properties   *)
(* need weak fairness on the worker's and the output's steps only.         *)
(*                                                                         *)
(* NoLatch is the bug this replaces: without the watchdog (Watchdog =      *)
(* FALSE, WUiAudioNoWatchdog.cfg) an output that dies with a tone in hand  *)
(* is held for ever, and every cue after it goes to a dead device.         *)
(*                                                                         *)
(* The code's walk (tests/model/ui_audio_walk.cpp) is checked against     *)
(* this spec by UiAudioTrace.tla.                                          *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    Requests,   \* how many cues the person asks for
    Faults,     \* how many times the device changes or an output dies
    Toggles,    \* how many times quiet is turned on or off
    Replays,    \* kUiAudioReplays
    Watchdog    \* the stall check (FALSE: the code before it)

VARIABLES phase, why, queued, inHand, untaken, playing, alive, unheard, quiet, device, replays, last, requests, faults,
          toggles

vars == <<phase, why, queued, inHand, untaken, playing, alive, unheard, quiet, device, replays, last, requests, faults,
          toggles>>

Devices == {"ok", "refuses", "stops"}

TypeOK ==
    /\ phase \in {"closed", "opening", "open", "closing"}
    /\ why \in {"none", "drained", "quiet", "lost"}
    /\ queued \in BOOLEAN /\ inHand \in BOOLEAN /\ untaken \in BOOLEAN /\ playing \in BOOLEAN /\ alive \in BOOLEAN
    /\ unheard \in BOOLEAN /\ quiet \in BOOLEAN
    /\ device \in Devices
    /\ replays \in 0 .. Replays
    /\ last \in {"none", "waiting", "played", "dropped"}
    /\ requests \in 0 .. Requests /\ faults \in 0 .. Faults /\ toggles \in 0 .. Toggles

Init ==
    /\ phase = "closed" /\ why = "none" /\ queued = FALSE /\ inHand = FALSE /\ untaken = FALSE /\ playing = FALSE
    /\ alive = FALSE /\ unheard = FALSE /\ quiet = FALSE
    /\ device \in Devices /\ replays = 0 /\ last = "none"
    /\ requests = Requests /\ faults = Faults /\ toggles = Toggles

\* The person asks for a cue (UiAudio::play): dropped while quiet; the newest wins over one waiting.
Request ==
    /\ requests > 0 /\ requests' = requests - 1
    /\ IF quiet
       THEN UNCHANGED <<queued, last>>
       ELSE queued' = TRUE /\ last' = "waiting"
    /\ UNCHANGED <<phase, why, inHand, untaken, playing, alive, unheard, quiet, device, replays, faults, toggles>>

\* /quiet or /loud (UiAudioSession::setQuiet): quiet drops what waits.
Toggle ==
    /\ toggles > 0 /\ toggles' = toggles - 1
    /\ quiet' = ~quiet
    /\ IF ~quiet
       THEN queued' = FALSE /\ last' = IF queued THEN "dropped" ELSE last
       ELSE UNCHANGED <<queued, last>>
    /\ UNCHANGED <<phase, why, inHand, untaken, playing, alive, unheard, device, replays, requests, faults>>

\* The default device changes, or comes back, or stops working, between bursts or during one.
DeviceChange ==
    /\ faults > 0 /\ faults' = faults - 1
    /\ device' \in Devices \ {device}
    /\ UNCHANGED <<phase, why, queued, inHand, untaken, playing, alive, unheard, quiet, replays, last, requests, toggles>>

\* The open output dies under the worker: its device gone, a sleep, the audio service restarted.
Die ==
    /\ faults > 0 /\ faults' = faults - 1
    /\ phase = "open" /\ alive
    /\ alive' = FALSE
    /\ UNCHANGED <<phase, why, queued, inHand, untaken, playing, unheard, quiet, device, replays, last, requests,
                   toggles>>

\* The worker sees a cue waiting (UiAudioSession::wantsOpen) and lets the lock go to open an output for it.
Want ==
    /\ phase = "closed" /\ queued /\ ~quiet
    /\ phase' = "opening"
    /\ UNCHANGED <<why, queued, inHand, untaken, playing, alive, unheard, quiet, device, replays, last, requests, faults,
                   toggles>>

\* It says how the opening went (opened): a refusal drops what waits; an output that started renders or not. A
\* started output has rendered each of its buffers once already (src/ui_audio_queue.cpp start), whether or not its
\* device ever runs: the session is told that count (opened's renders), so those renders are not unheard. Heard, they
\* would start the replays afresh at each output (OpenedWith(TRUE), witnesses/WUiAudioPrimedHeard).
OpenedWith(primedHeard) ==
    /\ phase = "opening"
    /\ IF device = "refuses"
       THEN /\ phase' = "closed" /\ queued' = FALSE /\ replays' = 0 /\ last' = IF queued THEN "dropped" ELSE last
            /\ UNCHANGED <<alive, unheard>>
       ELSE /\ phase' = "open" /\ alive' = (device = "ok") /\ unheard' = primedHeard
            /\ UNCHANGED <<queued, replays, last>>
    /\ UNCHANGED <<why, inHand, untaken, playing, quiet, device, requests, faults, toggles>>

Opened == OpenedWith(FALSE)

\* The worker hands the waiting cue to the open output (take): the newest replaces one not yet taken.
Take ==
    /\ phase = "open" /\ queued /\ ~quiet
    /\ queued' = FALSE /\ inHand' = TRUE
    /\ UNCHANGED <<phase, why, untaken, playing, alive, unheard, quiet, device, replays, last, requests, faults,
                   toggles>>

\* A render with no tone to start or end: an idle output, or a tone going on.
Render ==
    /\ phase = "open" /\ alive /\ ~unheard /\ (playing \/ ~inHand)
    /\ unheard' = TRUE
    /\ UNCHANGED <<phase, why, queued, inHand, untaken, playing, alive, quiet, device, replays, last, requests, faults,
                   toggles>>

\* The render that takes the cue in hand once the tone before it has ended, and plays it.
StartTone ==
    /\ phase = "open" /\ alive /\ inHand /\ ~playing
    /\ inHand' = FALSE /\ playing' = TRUE /\ unheard' = TRUE
    /\ last' = IF last = "waiting" /\ ~queued THEN "played" ELSE last
    /\ UNCHANGED <<phase, why, queued, untaken, alive, quiet, device, replays, requests, faults, toggles>>

\* The render that ends the tone.
EndTone ==
    /\ phase = "open" /\ alive /\ playing
    /\ playing' = FALSE /\ unheard' = TRUE
    /\ UNCHANGED <<phase, why, queued, inHand, untaken, alive, quiet, device, replays, last, requests, faults, toggles>>

\* A look that hears renders and keeps the output (check, Keep): the replays start afresh.
Hear ==
    /\ phase = "open" /\ unheard /\ ~quiet
    /\ unheard' = FALSE /\ replays' = 0
    /\ UNCHANGED <<phase, why, queued, inHand, untaken, playing, alive, quiet, device, last, requests, faults, toggles>>

\* A look that lets the output go, for `reason`: what it held is taken back (the cue it never took is `untaken`) and
\* the output is destroyed with the lock let go.
LetGo(reason) ==
    /\ phase' = "closing" /\ why' = reason
    /\ untaken' = inHand /\ inHand' = FALSE /\ playing' = FALSE /\ alive' = FALSE /\ unheard' = FALSE
    /\ UNCHANGED <<queued, quiet, device, last, requests, faults, toggles>>

\* The burst has drained: the wait ran out with nothing in hand, nothing playing, nothing waiting (check, Drained). The
\* look hears what renders came.
LookDrained ==
    /\ phase = "open" /\ ~inHand /\ ~playing /\ ~queued /\ ~quiet
    /\ LetGo("drained")
    /\ replays' = IF unheard THEN 0 ELSE replays

\* Quiet lets the output go (check, Quiet), before the look hears anything.
LookQuiet ==
    /\ phase = "open" /\ quiet
    /\ LetGo("quiet")
    /\ UNCHANGED replays

\* No render heard with work in hand (check, Lost).
LookLost ==
    /\ Watchdog
    /\ phase = "open" /\ ~alive /\ ~unheard /\ ~quiet /\ (inHand \/ playing \/ queued)
    /\ LetGo("lost")
    /\ UNCHANGED replays

\* The worker takes the lock again and says the output is closed (closed). A drained output and a quiet one leave what
\* waits now (asked for since the look) to open again; what a quiet one held is not played. A lost output's newest cue
\* not yet played (one waiting, else the one it never took) goes to the next output, at most Replays times without a
\* render heard, then is dropped; nothing goes if the voice has turned quiet since the look.
Closed ==
    /\ phase = "closing"
    /\ phase' = "closed" /\ why' = "none" /\ untaken' = FALSE
    /\ CASE why = "lost" ->
              IF (queued \/ untaken) /\ ~quiet /\ replays < Replays
              THEN queued' = TRUE /\ replays' = replays + 1 /\ UNCHANGED last
              ELSE /\ queued' = FALSE /\ replays' = 0
                   /\ last' = IF (queued \/ untaken) /\ last = "waiting" THEN "dropped" ELSE last
         [] why = "quiet" ->
              /\ last' = IF untaken /\ ~queued /\ last = "waiting" THEN "dropped" ELSE last
              /\ UNCHANGED <<queued, replays>>
         [] OTHER -> UNCHANGED <<queued, replays, last>>
    /\ UNCHANGED <<inHand, playing, alive, unheard, quiet, device, requests, faults, toggles>>

Worker == Want \/ Opened \/ Take \/ Hear \/ LookDrained \/ LookQuiet \/ LookLost \/ Closed
Output == Render \/ StartTone \/ EndTone
Environment == Request \/ Toggle \/ DeviceChange \/ Die

\* Every input given: the machine may rest.
Rest == requests = 0 /\ faults = 0 /\ toggles = 0 /\ UNCHANGED vars

Next == Worker \/ Output \/ Environment \/ Rest

\* Each of the worker's steps is fair on its own, and the output's tones: an output that renders for ever does not keep
\* the worker from looking (it looks every 150 ms), nor a tone from ending.
Spec == Init /\ [][Next]_vars
    /\ WF_vars(Want) /\ WF_vars(Opened) /\ WF_vars(Take) /\ WF_vars(Hear) /\ WF_vars(LookDrained)
    /\ WF_vars(LookQuiet) /\ WF_vars(LookLost) /\ WF_vars(Closed) /\ WF_vars(StartTone) /\ WF_vars(EndTone)

---------------------------------------------------------------------------
\* Nothing is in hand, playing or rendering on an output not open; nothing waits while quiet.
Shut == phase # "open" => ~inHand /\ ~playing /\ ~alive /\ ~unheard
TakenBackOnClose == untaken => phase = "closing"
QuietHoldsNothing == quiet => ~queued
\* A tone plays only on an output that renders.
PlaysAlive == playing => alive \/ phase = "open"

\* Every output opened is let go: none is held for ever (the latch of 2026-11-29).
NoLatch == phase = "open" ~> phase = "closed"
\* Every waiting cue is handed to an output or dropped, never left waiting.
CueServed == queued ~> ~queued
\* The newest cue asked for is played or dropped, never handed from output to output for ever: on a device that starts
\* and never runs it is dropped after its replays (the startup chirp of a hidden launch, 2026-11-30, reopened every
\* ~450 ms and played late, whenever the device ran).
CueSettles == last = "waiting" ~> last \in {"played", "dropped"}
\* Once the device works and nothing more goes wrong, the newest cue asked for plays: no fault or quiet before it
\* leaves the voice silent.
PlaysWhenHealthy ==
    (last = "waiting" /\ phase = "closed" /\ device = "ok" /\ faults = 0 /\ toggles = 0 /\ ~quiet) ~> last = "played"
=============================================================================
