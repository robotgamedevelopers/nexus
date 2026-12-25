-------------------------- MODULE AppOwedWorkTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ session manager,   *)
(* its server stopped and opened again over one store, is a behaviour of   *)
(* AppOwedWork.tla. Written by app/drivers/tests/owed_work_walk.cpp. Each  *)
(* record names the step and the code's state after it. `owed` is not     *)
(* recorded (the manager keeps it to itself): a wrong one shows at the    *)
(* next poll. The seam: the fake process host, which refuses a start when  *)
(* the walk says so.                                                       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, AppOwedWorkTraceData

VARIABLES alive, turn, kids, queue, stopped, fails, held, owed, seen, missed, broke, untold, i

M == INSTANCE AppOwedWork WITH MaxQueue <- TraceMaxQueue, MaxFails <- 3, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "person"   -> M!Person
      [] r.op = "peer"     -> M!Peer
      [] r.op = "end"      -> M!EndTurn
      [] r.op = "kids"     -> M!Kids
      [] r.op = "stop"     -> M!Stop
      [] r.op = "restart"  -> M!Restart
      [] r.op = "poll"     -> M!Poll(TRUE)
      [] r.op = "pollfail" -> M!Poll(FALSE)
      [] OTHER             -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ alive = r.alive /\ turn = r.turn /\ kids = r.kids /\ queue = r.queue
             /\ stopped = r.stopped /\ fails = r.fails /\ held = r.held

traceVars == <<alive, turn, kids, queue, stopped, fails, held, owed, seen, missed, broke, untold, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
OwedStarts == M!OwedStarts
StoppedOpensNothing == M!StoppedOpensNothing
ToldOnce == M!ToldOnce
CutIsTold == M!CutIsTold
StartsBounded == M!StartsBounded
=============================================================================
