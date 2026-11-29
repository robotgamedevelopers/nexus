------------------------------ MODULE UiAudio ------------------------------
(***************************************************************************)
(* The UI voice: nexus::UiAudioSession (src/ui_audio_session.h) and the    *)
(* worker of nexus::UiAudio (src/ui_audio.cpp) that runs it.               *)
(*                                                                         *)
(* A cue waits (`queued`) until the worker opens an output for it. The     *)
(* output is opened afresh per burst on the default device, which may      *)
(* refuse to start (`device` "refuses": Core Audio out of wired memory,    *)
(* 2026-11-29), start and never render ("stops"), or work ("ok"). An open  *)
(* output that renders (`alive`) takes the cue handed to it (`inHand`) and *)
(* plays it (`playing`); it may die under the worker mid-burst (its device *)
(* gone, a sleep, coreaudiod restarted). The worker lets the output go     *)
(* when the burst has drained, when the voice turns quiet, and, with       *)
(* Watchdog, when it has work in hand and no render comes (the session's   *)
(* kUiAudioStallMs, abstracted: an alive output always renders in time).   *)
(* The cue a lost output never took goes to the next output, at most       *)
(* Replays times in a row, then it is dropped.                             *)
(*                                                                         *)
(* `last` is a ghost: what became of the newest cue the person asked for.  *)
(* The environment (requests, device changes and deaths, quiet toggles) is *)
(* bounded, so every behaviour comes to rest and the liveness properties   *)
(* need weak fairness on the worker's and the output's steps only.         *)
(*                                                                         *)
(* NoLatch is the bug this replaces: without the watchdog (Watchdog =      *)
(* FALSE, WUiAudioNoWatchdog.cfg) an output that dies with a tone in hand  *)
(* is held for ever, and every cue after it goes to a dead device.         *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    Requests,   \* how many cues the person asks for
    Faults,     \* how many times the device changes or an output dies
    Toggles,    \* how many times quiet is turned on or off
    Replays,    \* kUiAudioReplays
    Watchdog    \* the stall check (FALSE: the code before it)

VARIABLES phase, queued, inHand, playing, alive, quiet, device, replays, last, requests, faults, toggles

vars == <<phase, queued, inHand, playing, alive, quiet, device, replays, last, requests, faults, toggles>>

Devices == {"ok", "refuses", "stops"}

TypeOK ==
    /\ phase \in {"closed", "open"}
    /\ queued \in BOOLEAN /\ inHand \in BOOLEAN /\ playing \in BOOLEAN /\ alive \in BOOLEAN /\ quiet \in BOOLEAN
    /\ device \in Devices
    /\ replays \in 0 .. Replays
    /\ last \in {"none", "waiting", "played", "dropped"}
    /\ requests \in 0 .. Requests /\ faults \in 0 .. Faults /\ toggles \in 0 .. Toggles

Init ==
    /\ phase = "closed" /\ queued = FALSE /\ inHand = FALSE /\ playing = FALSE /\ alive = FALSE /\ quiet = FALSE
    /\ device \in Devices /\ replays = 0 /\ last = "none"
    /\ requests = Requests /\ faults = Faults /\ toggles = Toggles

\* The person asks for a cue (UiAudio::play): dropped while quiet; the newest wins over one waiting.
Request ==
    /\ requests > 0 /\ requests' = requests - 1
    /\ IF quiet
       THEN UNCHANGED <<queued, last>>
       ELSE queued' = TRUE /\ last' = "waiting"
    /\ UNCHANGED <<phase, inHand, playing, alive, quiet, device, replays, faults, toggles>>

\* /quiet or /loud (UiAudioSession::setQuiet): quiet drops what waits.
Toggle ==
    /\ toggles > 0 /\ toggles' = toggles - 1
    /\ quiet' = ~quiet
    /\ IF ~quiet
       THEN queued' = FALSE /\ last' = IF queued THEN "dropped" ELSE last
       ELSE UNCHANGED <<queued, last>>
    /\ UNCHANGED <<phase, inHand, playing, alive, device, replays, requests, faults>>

\* The default device changes, or comes back, or stops working, between bursts or during one.
DeviceChange ==
    /\ faults > 0 /\ faults' = faults - 1
    /\ device' \in Devices \ {device}
    /\ UNCHANGED <<phase, queued, inHand, playing, alive, quiet, replays, last, requests, toggles>>

\* The open output dies under the worker: its device gone, a sleep, the audio service restarted.
Die ==
    /\ faults > 0 /\ faults' = faults - 1
    /\ phase = "open" /\ alive
    /\ alive' = FALSE
    /\ UNCHANGED <<phase, queued, inHand, playing, quiet, device, replays, last, requests, toggles>>

\* The worker opens an output for a waiting cue (UiAudioSession::wantsOpen, opened). A refusal drops the cue.
Open ==
    /\ phase = "closed" /\ queued /\ ~quiet
    /\ IF device = "refuses"
       THEN /\ queued' = FALSE /\ replays' = 0 /\ last' = "dropped"
            /\ UNCHANGED <<phase, alive>>
       ELSE /\ phase' = "open" /\ alive' = (device = "ok")
            /\ UNCHANGED <<queued, replays, last>>
    /\ UNCHANGED <<inHand, playing, quiet, device, requests, faults, toggles>>

\* The worker hands the waiting cue to the open output (take): the newest replaces one not yet taken.
Take ==
    /\ phase = "open" /\ queued /\ ~quiet
    /\ queued' = FALSE /\ inHand' = TRUE
    /\ UNCHANGED <<phase, playing, alive, quiet, device, replays, last, requests, faults, toggles>>

\* The output's render takes the cue in hand once the tone before it has ended, and plays it.
StartTone ==
    /\ phase = "open" /\ alive /\ inHand /\ ~playing
    /\ inHand' = FALSE /\ playing' = TRUE /\ replays' = 0
    /\ last' = IF last = "waiting" /\ ~queued THEN "played" ELSE last
    /\ UNCHANGED <<phase, queued, alive, quiet, device, requests, faults, toggles>>

EndTone ==
    /\ phase = "open" /\ alive /\ playing
    /\ playing' = FALSE
    /\ UNCHANGED <<phase, queued, inHand, alive, quiet, device, replays, last, requests, faults, toggles>>

Close ==
    /\ phase' = "closed" /\ inHand' = FALSE /\ playing' = FALSE /\ alive' = FALSE

\* The burst has drained: nothing in hand, nothing playing, nothing waiting (check, Drained).
Drain ==
    /\ phase = "open" /\ ~inHand /\ ~playing /\ ~queued
    /\ Close
    /\ UNCHANGED <<queued, quiet, device, replays, last, requests, faults, toggles>>

\* Quiet lets the output go (check, Quiet); what it held is not played.
QuietClose ==
    /\ phase = "open" /\ quiet
    /\ Close
    /\ last' = IF inHand /\ last = "waiting" THEN "dropped" ELSE last
    /\ UNCHANGED <<queued, quiet, device, replays, requests, faults, toggles>>

\* No render with work in hand (check, Lost): the output is let go, and the newest cue not yet played (one waiting, else
\* the one it never took) goes to the next output, at most Replays times without a render, then is dropped; nothing goes
\* if the voice has turned quiet since the look (the worker lets the lock go to destroy the output) (closed).
Lost ==
    /\ Watchdog
    /\ phase = "open" /\ ~alive /\ (inHand \/ playing \/ queued)
    /\ Close
    /\ IF (queued \/ inHand) /\ ~quiet /\ replays < Replays
       THEN queued' = TRUE /\ replays' = replays + 1 /\ UNCHANGED last
       ELSE /\ queued' = FALSE /\ replays' = 0
            /\ last' = IF (queued \/ inHand) /\ last = "waiting" THEN "dropped" ELSE last
    /\ UNCHANGED <<quiet, device, requests, faults, toggles>>

Worker == Open \/ Take \/ Drain \/ QuietClose \/ Lost
Output == StartTone \/ EndTone
Environment == Request \/ Toggle \/ DeviceChange \/ Die

\* Every input given: the machine may rest.
Rest == requests = 0 /\ faults = 0 /\ toggles = 0 /\ UNCHANGED vars

Next == Worker \/ Output \/ Environment \/ Rest

Spec == Init /\ [][Next]_vars /\ WF_vars(Worker) /\ WF_vars(Output)

---------------------------------------------------------------------------
\* Nothing is in hand or playing on a closed output; nothing waits while quiet.
Shut == phase = "closed" => ~inHand /\ ~playing /\ ~alive
QuietHoldsNothing == quiet => ~queued
\* A tone plays only on an output that renders.
PlaysAlive == playing => alive \/ phase = "open"

\* Every output opened is let go: none is held for ever (the latch of 2026-11-29).
NoLatch == phase = "open" ~> phase = "closed"
\* Every waiting cue is handed to an output or dropped, never left waiting.
CueServed == queued ~> ~queued
\* Once the device works and nothing more goes wrong, the newest cue asked for plays: no fault or quiet before it
\* leaves the voice silent.
PlaysWhenHealthy ==
    (last = "waiting" /\ phase = "closed" /\ device = "ok" /\ faults = 0 /\ toggles = 0 /\ ~quiet) ~> last = "played"
=============================================================================
