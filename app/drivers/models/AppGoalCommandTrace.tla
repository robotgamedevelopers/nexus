------------------------ MODULE AppGoalCommandTrace ------------------------
(* Trace validation: a seeded walk over the real session manager with a Claude
   driver (app/drivers/tests/goal_command_walk.cpp) is a behaviour of
   AppGoalCommand.tla. `turn` is read from the line the driver was written. *)
EXTENDS Naturals, Sequences, AppGoalCommandTraceData

VARIABLES q, cutoff, turn, wait, told, cut, held, shown, stopped, owed, dead, stops, exits, i

M == INSTANCE AppGoalCommand WITH MaxQueue <- 8, MaxStops <- 100000, MaxExits <- 100000, Fault <- "none"

Step(r) ==
    CASE r.op = "give"    -> M!Give(r.what)
      [] r.op = "say"     -> M!Say
      [] r.op = "done"    -> M!Done
      [] r.op = "stop"    -> M!Stop
      [] r.op = "exit"    -> M!Exit
      [] r.op = "restart" -> M!Restart
      [] OTHER            -> FALSE

traceVars == <<q, cutoff, turn, wait, told, cut, held, shown, stopped, owed, dead, stops, exits, i>>
TraceInit == M!Init /\ i = 1
TraceNext ==
    \/ /\ i <= Len(Trace)
       /\ LET r == Trace[i]
          IN /\ Step(r)
             /\ q' = r.q /\ turn' = r.turn /\ wait' = r.wait /\ shown' = r.shown /\ stopped' = r.stopped /\ owed' = r.owed
       /\ i' = i + 1
    \/ i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

TraceTypeOK == M!TypeOK
TraceShownIsHeld == M!ShownIsHeld
TraceStopEndsIt == M!StopEndsIt
=============================================================================
