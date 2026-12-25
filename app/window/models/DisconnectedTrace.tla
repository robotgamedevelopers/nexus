------------------------- MODULE DisconnectedTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real "Disconnected"  *)
(* card's notice (app/window/disconnected.h, as src/frame_host.cpp and       *)
(* src/view.cpp drive it) is a behaviour of Disconnected.tla.              *)
(*                                                                         *)
(* app/window/tests/disconnected_walk.cpp drives the code with a seeded random   *)
(* walk and writes DisconnectedTraceData.tla beside this module. It        *)
(* defines Trace: one record per step of the walk, the state after it:     *)
(* net, seen and tab from the walk's world, and notice, waited and popup   *)
(* read from the code (DisconnectNotice::state, grace_over, and shown()     *)
(* with disconnect_covers of the tab).                                      *)
(*                                                                         *)
(* Each record after the first must be one step of Disconnected's Next     *)
(* from the one before, or no change at all. Every safety property of      *)
(* Disconnected is checked on the trace.                                   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, DisconnectedTraceData

VARIABLES net, seen, notice, waited, tab, popup, l

D == INSTANCE Disconnected

specVars == <<net, seen, notice, waited, tab, popup>>
traceVars == <<net, seen, notice, waited, tab, popup, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ net = s.net
    /\ seen = s.seen
    /\ notice = s.notice
    /\ waited = s.waited
    /\ tab = s.tab
    /\ popup = s.popup

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ net' = s.net
    /\ seen' = s.seen
    /\ notice' = s.notice
    /\ waited' = s.waited
    /\ tab' = s.tab
    /\ popup' = s.popup

TraceInit == l = 1 /\ D!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ D!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == D!TypeOK
PopupIffShown == D!PopupIffShown
TerminalsFree == D!TerminalsFree
ShownOnlyDown == D!ShownOnlyDown
NoBlink == D!NoBlink
NoFlash == D!NoFlash

=============================================================================
