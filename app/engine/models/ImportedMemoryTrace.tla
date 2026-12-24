------------------------ MODULE ImportedMemoryTrace ------------------------
EXTENDS ImportedMemory, ImportedMemoryTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"   -> Open(r.arg)
      [] r.op = "home"   -> SetHome(r.arg)
      [] r.op = "other"  -> Other(r.arg)
      [] r.op = "remake" -> Remake
      [] r.op = "remove" -> Remove
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ staged = r.staged
    /\ place = r.place
    /\ record = r.record
    /\ used = r.used
=============================================================================
