------------------------ MODULE EngineLineBufferTrace ------------------------
\* Binds EngineLineBuffer to the real LineBuffer: app/tests/engine_line_buffer_walk.cpp feeds a LineBuffer(3, 2)
\* seeded chunks and resets, and records after each step what the object holds and every line or head it gave.
EXTENDS EngineLineBuffer, EngineLineBufferTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "feed"  -> FeedChunk(r.chunk)
      [] r.op = "reset" -> Reset
      [] OTHER          -> FALSE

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
    /\ partial = r.buffered
    /\ dropping = r.dropping
    /\ out = r.out
=============================================================================
