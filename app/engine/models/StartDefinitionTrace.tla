---------------------------- MODULE StartDefinitionTrace ----------------------------
\* Binds StartDefinition.tla to app/drivers/sessions.cpp: app/tests/start_definition_walk.cpp drives the real
\* DriverSessionManager on a mock process host and records its own state after every step.
EXTENDS StartDefinition, StartDefinitionTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

TraceInit == Init /\ cursor = 1

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'].op)
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET e == Trace[cursor] IN
    /\ wait = e.wait /\ alive = e.alive /\ down = e.down /\ stopped = e.stopped /\ turn = e.turn
    /\ q = e.q /\ sent = e.sent /\ spawns = e.spawns /\ owed = e.owed /\ carried = e.carried /\ untold = e.untold
=============================================================================
