---------------------------- MODULE StartDefinitionTrace ----------------------------
\* Binds StartDefinition.tla to app/drivers/sessions.cpp: app/tests/start_definition_walk.cpp drives the real
\* DriverSessionManager on a mock process host and records its own state after every step.
EXTENDS StartDefinition, StartDefinitionTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(e) ==
    CASE e.op = "submit"  -> Submit
      [] e.op = "take"    -> Take
      [] e.op = "ok"      -> LandOk
      [] e.op = "refused" -> LandRefused
      [] e.op = "stop"    -> Stop
      [] e.op = "turn"    -> TurnEnds
      [] e.op = "ends"    -> DriverEnds
      [] e.op = "start"   -> Start
      [] e.op = "restart" -> Restart
      [] e.op = "reopen"  -> Reopen
      [] e.op = "handover" -> Handover
      [] e.op = "clear"   -> Clear
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET e == Trace[cursor] IN
    /\ wait = e.wait /\ alive = e.alive /\ down = e.down /\ stopped = e.stopped /\ turn = e.turn
    /\ q = e.q /\ sent = e.sent /\ spawns = e.spawns /\ owed = e.owed /\ carried = e.carried /\ untold = e.untold
=============================================================================
