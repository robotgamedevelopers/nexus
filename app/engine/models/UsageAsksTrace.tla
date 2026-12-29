---------------------------- MODULE UsageAsksTrace ----------------------------
\* Trace check: usage_asks_walk drives the real ClaudeUsageAsks and records where its lookup is and who waits. A step the
\* model cannot take is a deadlock.
EXTENDS UsageAsks, UsageAsksTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "usage"       -> Usage(r.c) \/ UsageToo(r.c)
      [] r.op = "switch"      -> Switch
      [] r.op = "renewed"     -> Renewed
      [] r.op = "end"         -> End(r.r)
      [] r.op = "waited"      -> WaitedOut
      [] r.op = "minutes"     -> FiveMinutes
      [] r.op = "reset"       -> ResetComes
      \* Asked with none on its way and none allowed: answered at once.
      [] r.op = "at-once"     -> ~Flying /\ ~May /\ UNCHANGED vars
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) /\ LET r == Trace[cursor'] IN
         at' = r.at /\ waiting' = [c \in Conversations |-> r.waiting[c]]
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
