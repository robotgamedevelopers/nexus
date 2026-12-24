-------------------------- MODULE AppComposerTrace --------------------------
(***************************************************************************)
(* Trace validation: a walk over the real prompt, written by                *)
(* tests/composer_walk.cpp as AppComposerTraceData.tla, is a behaviour of   *)
(* AppComposer.tla with no fault. Real: DraftState and the functions of     *)
(* composer.h, SentPrompts, PressedPrompts, and the handover's encoding a   *)
(* new window reads. The walk plays the person and the server.              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets, TLC, AppComposerTraceData

VARIABLES n, draft, held, back, order, sent, server, applied, shown, cleared, bubbleless, i

C == INSTANCE AppComposer WITH MaxText <- TraceMaxText, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "type"    -> C!Type
      [] r.op = "hold"    -> C!Hold
      [] r.op = "release" -> C!Release
      [] r.op = "upload"  -> C!Upload
      [] r.op = "land"    -> C!Land
      [] r.op = "fail"    -> C!Fail
      [] r.op = "take"    -> C!Take
      [] r.op = "refuse"  -> C!Refuse
      [] r.op = "apply"   -> C!Apply
      [] r.op = "hear"    -> C!Hear
      [] r.op = "clear"   -> C!Clear
      [] r.op = "reopen"  -> C!Reopen
      [] OTHER            -> FALSE

\* The code's own state after the step.
IsNext(r) == draft' = r.draft /\ held' = r.held /\ back' = r.back /\ C!Texts(sent)' = r.sent

traceVars == <<n, draft, held, back, order, sent, server, applied, shown, cleared, bubbleless, i>>
TraceInit == C!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

InOnePlace == C!InOnePlace
HeldInOrder == C!HeldInOrder
NeverOffScreen == C!NeverOffScreen
NeverTwiceOnScreen == C!NeverTwiceOnScreen
=============================================================================
