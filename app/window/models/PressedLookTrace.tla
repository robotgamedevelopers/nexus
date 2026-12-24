-------------------------- MODULE PressedLookTrace --------------------------
(***************************************************************************)
(* Trace validation: a trace of what the real window shows for a press,     *)
(* written by tests/pressed_look_walk.cpp as PressedLookTraceData.tla, is a *)
(* behaviour of PressedLook.tla with no fault. The window is a real         *)
(* WindowShell over a real WindowSync; the server a real ServerSync, store, *)
(* outbox and session cursor. The walk plays the person, the driver (what   *)
(* it makes of a prompt, its turns), the files' way and the link; for an    *)
(* answer with no place it takes the place out of a real one. What the      *)
(* window heard (hTurn, hApplied) is read from the window's own state.      *)
(*                                                                         *)
(* Each record names a step and the state after it: the server's, what the  *)
(* window heard and holds pressed, and the look of the session's cursor. A  *)
(* step the spec cannot take to that state, or a look not the spec's, is a  *)
(* deadlock.                                                                *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, PressedLookTraceData

VARIABLES sTurn, applied, acts, taken, refused, unplaced, hTurn, hApplied, hGone, outgoing, stopping, i

P == INSTANCE PressedLook WITH MaxAct <- TraceMaxAct, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"  -> P!PressSend
      [] r.op = "files" -> P!PressFiles
      [] r.op = "arrive" -> P!FilesArrive
      [] r.op = "fail"  -> P!FilesFail
      [] r.op = "stop"  -> P!PressStop
      [] r.op = "take"  -> P!Take
      [] r.op = "unplaced" -> P!TakeUnplaced
      [] r.op = "refuse" -> P!Refuse
      [] r.op = "apply" -> P!Apply
      [] r.op = "ends"  -> P!TurnEnds
      [] r.op = "work"  -> P!Work
      [] r.op = "hear"  -> P!Hear
      [] OTHER          -> FALSE

IsNext(r) ==
    /\ sTurn' = r.sTurn /\ applied' = r.applied /\ taken' = r.taken /\ Len(acts') = r.n
    /\ hTurn' = r.hTurn /\ hApplied' = r.hApplied /\ outgoing' = r.outgoing /\ (P!Look)' = r.look

traceVars == <<sTurn, applied, acts, taken, refused, unplaced, hTurn, hApplied, hGone, outgoing, stopping, i>>
TraceInit == P!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == P!TypeOK
GreyFromServerIdle == P!GreyFromServerIdle
PressedIsNeverGrey == P!PressedIsNeverGrey
PressEndsWhenHeld == P!PressEndsWhenHeld
PressEndsNoSooner == P!PressEndsNoSooner
=============================================================================
