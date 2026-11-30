------------------------- MODULE ProblemLinesTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real problem lines   *)
(* (src/sync/problem_lines.h, as src/view.cpp and src/frame_host.cpp drive *)
(* them) is a behaviour of ProblemLines.tla.                               *)
(*                                                                         *)
(* tests/sync/problem_lines_walk.cpp drives the code with a seeded random  *)
(* walk and writes ProblemLinesTraceData.tla beside this module: one       *)
(* record per step, the state after it: open, showing and written from the *)
(* walk's world, and line, ptab and away read from the code.               *)
(*                                                                         *)
(* Each record after the first must be one step of ProblemLines's Next    *)
(* from the one before, or no change at all; every property is checked.   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, ProblemLinesTraceData

CONSTANTS Tabs, Texts

VARIABLES open, showing, line, ptab, away, written, l

P == INSTANCE ProblemLines

specVars == <<open, showing, line, ptab, away, written>>
traceVars == <<open, showing, line, ptab, away, written, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ open = s.open
    /\ showing = s.showing
    /\ line = s.line
    /\ ptab = s.ptab
    /\ away = s.away
    /\ written = s.written

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ open' = s.open
    /\ showing' = s.showing
    /\ line' = s.line
    /\ ptab' = s.ptab
    /\ away' = s.away
    /\ written' = s.written

TraceInit == l = 1 /\ P!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ P!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == P!TypeOK
DrawnIsOwn == P!DrawnIsOwn
NoneLost == P!NoneLost
AwayOnlyOpen == P!AwayOnlyOpen

=============================================================================
