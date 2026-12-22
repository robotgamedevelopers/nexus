--------------------------- MODULE BusGrantsTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of app/bus/bus_grants.h,       *)
(* driven for real by app/bus/tests/bus_grants_walk.cpp, is a behaviour   *)
(* of BusGrants.tla. The walk runs the real BusGrants with a fake query:  *)
(* refresh starts it through the injected submit (or the submit refuses), *)
(* the walk reads its fake registry while the query runs, and ends it     *)
(* with that roster, or a failure, through complete. After each step it  *)
(* writes the code's own state as BusGrants::inspect and sender report   *)
(* it; the registry, the snapshot and seen are the walk's (the            *)
(* environment).                                                           *)
(*                                                                         *)
(* Each record after the first must be one step of BusGrants's Next from *)
(* the one before. Deadlock checking stays on: a step the spec cannot     *)
(* take (a delivery that waits for the query already in flight, a pending *)
(* sender taken for an AI) is a deadlock.                                  *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusGrantsTraceData

VARIABLES reg, flips, inflight, read, snap, started, completed, hasRoster, rosterHas, problem, active, dId, dRequired,
          decision, seen, l

R == INSTANCE BusGrants WITH MaxQueries <- TraceMaxQueries, MaxOffers <- TraceMaxOffers, MaxFlips <- TraceMaxFlips,
                             Mode <- "ok"

traceVars == <<reg, flips, inflight, read, snap, started, completed, hasRoster, rosterHas, problem, active, dId,
               dRequired, decision, seen, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ reg = s.reg /\ flips = s.flips /\ inflight = s.inflight /\ read = s.read /\ snap = s.snap
    /\ started = s.started /\ completed = s.completed /\ hasRoster = s.hasRoster /\ rosterHas = s.rosterHas
    /\ problem = s.problem /\ active = s.active /\ dId = s.dId /\ dRequired = s.dRequired
    /\ decision = s.decision /\ seen = s.seen

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ reg' = s.reg /\ flips' = s.flips /\ inflight' = s.inflight /\ read' = s.read /\ snap' = s.snap
    /\ started' = s.started /\ completed' = s.completed /\ hasRoster' = s.hasRoster /\ rosterHas' = s.rosterHas
    /\ problem' = s.problem /\ active' = s.active /\ dId' = s.dId /\ dRequired' = s.dRequired
    /\ decision' = s.decision /\ seen' = s.seen

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
Sound == R!Sound
=============================================================================
