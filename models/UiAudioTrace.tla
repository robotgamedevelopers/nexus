------------------------------ MODULE UiAudioTrace ------------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real UI voice's        *)
(* session (src/ui_audio_session.h) is a behaviour of UiAudio.tla. The     *)
(* trace is written by tests/model/ui_audio_walk.cpp (a seeded random      *)
(* walk) as UiAudioTraceData.tla beside this module. Each record names the *)
(* step and the state after it: the session's (what waits, whether the    *)
(* output is open, quiet, the replays, the renders heard) and the walk's.  *)
(* Each step is the spec's, by the branch that ends in the code's state; a *)
(* step that no branch of the spec takes there is a deadlock. TraceMatches *)
(* holds on every state, and the model's invariants are checked on the     *)
(* trace.                                                                  *)
(*                                                                         *)
(* The seam: the walk plays the worker of UiAudio::run (src/ui_audio.cpp: *)
(* wantsOpen, opened, take before the wait, check after it, the cue in     *)
(* hand taken back and the output destroyed, closed), the output and its   *)
(* render (UiAudio::render's cue in hand and tone, an alive output         *)
(* rendering between two looks), the default device and the clock. The    *)
(* worker's and the render's own code (threads, Core Audio) is not run.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, UiAudioTraceData

VARIABLES phase, why, queued, inHand, untaken, playing, alive, unheard, quiet, device, replays, last, requests, faults,
          toggles, i

Q == INSTANCE UiAudio WITH Requests <- TraceRequests, Faults <- TraceFaults, Toggles <- TraceToggles,
                           Replays <- TraceReplays, Watchdog <- TRUE

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "request" -> Q!Request
      [] r.op = "toggle"  -> Q!Toggle
      [] r.op = "device"  -> Q!DeviceChange
      [] r.op = "die"     -> Q!Die
      [] r.op = "want"    -> Q!Want
      [] r.op = "opened"  -> Q!Opened
      [] r.op = "take"    -> Q!Take
      [] r.op = "render"  -> Q!Render
      [] r.op = "start"   -> Q!StartTone
      [] r.op = "end"     -> Q!EndTone
      [] r.op = "hear"    -> Q!Hear
      [] r.op = "drain"   -> Q!LookDrained
      [] r.op = "quiet"   -> Q!LookQuiet
      [] r.op = "lost"    -> Q!LookLost
      [] r.op = "closed"  -> Q!Closed
      [] OTHER            -> FALSE

\* The state is the code's in record r.
Is(r) ==
    /\ phase = r.phase /\ why = r.why /\ queued = r.queued /\ inHand = r.inHand /\ untaken = r.untaken
    /\ playing = r.playing /\ alive = r.alive /\ unheard = r.unheard /\ quiet = r.quiet /\ device = r.device
    /\ replays = r.replays

IsNext(r) ==
    /\ phase' = r.phase /\ why' = r.why /\ queued' = r.queued /\ inHand' = r.inHand /\ untaken' = r.untaken
    /\ playing' = r.playing /\ alive' = r.alive /\ unheard' = r.unheard /\ quiet' = r.quiet /\ device' = r.device
    /\ replays' = r.replays

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<phase, why, queued, inHand, untaken, playing, alive, unheard, quiet, device, replays, last, requests,
               faults, toggles, i>>

TraceInit == Q!Init /\ device = TraceDevice /\ i = 1

\* The spec's step, by the one of its branches that ends in the code's state: a step none of whose branches does is a
\* deadlock.
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
Shut == Q!Shut
TakenBackOnClose == Q!TakenBackOnClose
QuietHoldsNothing == Q!QuietHoldsNothing
PlaysAlive == Q!PlaysAlive
=============================================================================
