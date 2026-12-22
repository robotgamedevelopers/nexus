----------------------- MODULE EngineChannelLinesTrace -----------------------
\* Binds EngineChannelLines to the real ChannelLines: app/tests/engine_channel_lines_walk.cpp feeds a
\* ChannelLines(3) seeded reads of one channel, closes it when a feed says too_long and erases it as the loop's sweep
\* does, and records after each step what the object holds of the channel and every line it delivered.
EXTENDS EngineChannelLines, EngineChannelLinesTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "feed"  -> Feed(r.chunk)
      [] r.op = "erase" -> Erase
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
    /\ closed = r.closed
    /\ out = r.out
=============================================================================
