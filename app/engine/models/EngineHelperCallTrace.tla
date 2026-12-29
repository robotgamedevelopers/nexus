------------------------ MODULE EngineHelperCallTrace ------------------------
\* Binds EngineHelperCall to the real WalledProcessRunner, its HelperPins and AsyncJobCoordinator:
\* app/tests/engine_helper_call_walk.cpp replaces the helper's file, submits, runs the worker and drains by hand, and
\* records after each step what the file holds, what each call started and how often it was answered.
EXTENDS EngineHelperCall, EngineHelperCallTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "replace" -> Replace(r.arg)
      [] r.op = "submit"  -> Submit
      [] r.op = "work"    -> Work
      [] r.op = "drain"   -> Drain
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters only after the end of Trace; a step the model does not allow deadlocks (never run with -deadlock).
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ file = r.file
    /\ next = r.next
    /\ \A c \in Calls : ran[c] = r.ran[c] /\ answers[c] = r.answers[c]
=============================================================================
