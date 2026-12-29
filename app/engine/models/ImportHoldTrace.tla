-------------------------- MODULE ImportHoldTrace --------------------------
EXTENDS ImportHold, ImportHoldTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "import"  -> Import(r.arg)
      [] r.op = "release" -> Release(r.arg)
      [] r.op = "open"    -> Open(r.arg)
      [] r.op = "tick"    -> Tick(r.arg)
      [] r.op = "refused" -> Refused(r.arg)
      [] r.op = "clear"   -> Clear
      [] r.op = "word"    -> Word
      [] r.op = "compare" -> Compare
      [] r.op = "save"    -> Save
      [] r.op = "close"   -> Close
      [] r.op = "back"    -> Back
      [] r.op = "stop-v1" -> StopV1
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ dir = r.dir
    /\ owed = r.owed
    /\ hold = r.hold
    /\ waiting = r.waiting
    /\ go = r.go
    /\ server = r.server
    /\ May = r.may
=============================================================================
