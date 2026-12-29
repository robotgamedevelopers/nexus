-------------------------- MODULE AppOwedWorkTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ session manager,   *)
(* its driver dying, failing and hanging and its server stopped and opened *)
(* again over one store, is a behaviour of AppOwedWork.tla, with v1's own  *)
(* waits (units of 5 s: 5 s, 30 s, 2 min; 10 min; 10 s). Written by        *)
(* app/drivers/tests/owed_work_walk.cpp. Each record names the step and    *)
(* the code's state after it. What the manager keeps to itself (owed, the  *)
(* recovery and its wait) is not recorded: a wrong one shows at a later    *)
(* poll. `drivers` counts the live processes the host holds. The seam: the *)
(* fake process host, which refuses a start when the walk says so.         *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, AppOwedWorkTraceData

VARIABLES s, i

M == INSTANCE AppOwedWork WITH MaxQueue <- TraceMaxQueue, MaxFails <- 3, Backoff <- <<1, 6, 24>>, Window <- 120,
                               StopWait <- 2, Passes <- {0}, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "person"   -> M!Person
      [] r.op = "personfail" -> M!PersonFail
      [] r.op = "personrefused" -> M!PersonRefused
      [] r.op = "lacks"    -> M!Lacks
      [] r.op = "found"    -> M!Found
      [] r.op = "landed"   -> M!Landed
      [] r.op = "stopover" -> M!StopOver
      [] r.op = "peer"     -> M!Peer
      [] r.op = "end"      -> M!EndTurn
      [] r.op = "fail"     -> M!FailTurn
      [] r.op = "limit"    -> M!LimitNoReset
      [] r.op = "crash"    -> M!Crash
      [] r.op = "kids"     -> M!Kids
      [] r.op = "freshchild" -> M!FreshChild
      [] r.op = "stop"     -> M!Stop
      [] r.op \in {"restart", "shutdown"} -> M!Restart
      [] r.op = "poll"     -> M!Poll(r.n, TRUE)
      [] r.op = "pollfail" -> M!Poll(r.n, FALSE)
      [] OTHER             -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ s.alive = r.alive /\ s.turn = r.turn /\ s.kids = r.kids /\ s.queue = r.queue
             /\ s.stoppedKids = r.stoppedKids
             /\ s.stopped = r.stopped /\ s.fails = r.fails /\ s.held = r.held
             /\ s.err = r.err /\ s.down = r.down /\ (s.refused /\ ~s.alive) = r.refused
             /\ r.drivers = IF s.alive THEN 1 ELSE 0

traceVars == <<s, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
OwedStarts == M!OwedStarts
StoppedOpensNothing == M!StoppedOpensNothing
ToldOnce == M!ToldOnce
CutIsTold == M!CutIsTold
RecoversInTime == M!RecoversInTime
RetrySpaced == M!RetrySpaced
RetriesBounded == M!RetriesBounded
StartsBounded == M!StartsBounded
DownIsOwed == M!DownIsOwed
StopEnds == M!StopEnds
WaitingIsOwed == M!WaitingIsOwed
FailedIsTried == M!FailedIsTried
RefusedCountsNothing == M!RefusedCountsNothing
RefusedWaits == M!RefusedWaits
NothingLost == M!NothingLost
=============================================================================
