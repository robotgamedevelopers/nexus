--------------------------- MODULE DriverEndTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the server's own driver  *)
(* end and quiet point (src/server/driver_jobs.h track, planEnd and        *)
(* holdsWork, drain.h drainVerdict, as Drivers calls them) is a behaviour  *)
(* of DriverEnd.tla.                                                       *)
(*                                                                         *)
(* tests/server/driver_end_walk drives them with a seeded random walk of a *)
(* driver's process table and writes DriverEndTraceData.tla beside this    *)
(* module: one record per step, the state after it. Each record after the  *)
(* first must be one step of DriverEnd's Next from the one before, or no   *)
(* change at all (a deadlock otherwise).                                   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, DriverEndTraceData

CONSTANTS Procs, Jobs, Inst, Det, Bug

VARIABLES drv, started, live, attached, seen, led, known, turn, srv, cut, hit, l

S == INSTANCE DriverEnd

specVars == <<drv, started, live, attached, seen, led, known, turn, srv, cut, hit>>
traceVars == <<drv, started, live, attached, seen, led, known, turn, srv, cut, hit, l>>

Is(k) ==
    LET r == Trace[k] IN
    /\ drv = r.drv /\ started = r.started /\ live = r.live /\ attached = r.attached /\ seen = r.seen
    /\ led = r.led /\ known = r.known
    /\ turn = r.turn /\ srv = r.srv /\ cut = r.cut /\ hit = r.hit

Becomes(k) ==
    LET r == Trace[k] IN
    /\ drv' = r.drv /\ started' = r.started /\ live' = r.live /\ attached' = r.attached /\ seen' = r.seen
    /\ led' = r.led /\ known' = r.known
    /\ turn' = r.turn /\ srv' = r.srv /\ cut' = r.cut /\ hit' = r.hit

TraceMatches == Is(l)

TraceInit == l = 1 /\ S!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ S!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
NoGhost == S!NoGhost
QuietMeansNoJobs == S!QuietMeansNoJobs
Spared == S!Spared

=============================================================================
