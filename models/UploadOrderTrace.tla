--------------------- MODULE UploadOrderTrace ---------------------
EXTENDS UploadOrder, UploadOrderTraceData
VARIABLE pos
allVars == <<vars, pos>>
Start == Init /\ pos = 1
Step == /\ pos < Len(Trace)
        /\ pos' = pos + 1
        /\ CASE Trace[pos + 1].op = "goal" -> Enter("goal")
             [] Trace[pos + 1].op = "stop" -> Stop
             [] Trace[pos + 1].op = "fresh" -> Fresh
             [] Trace[pos + 1].op = "return" -> Return
TraceSpec == Start /\ [][Step \/ (pos = Len(Trace) /\ UNCHANGED allVars)]_allVars
TraceMatches == Trace[pos].sent = delivered /\ Trace[pos].blocked = Blocked
===================================================================
