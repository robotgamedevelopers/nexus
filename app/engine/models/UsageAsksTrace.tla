---------------------------- MODULE UsageAsksTrace ----------------------------
\* Trace check: usage_asks_walk drives the real ClaudeUsageAsks and records where each lookup is and who waits. A step the
\* model cannot take is a deadlock.
EXTENDS UsageAsks, UsageAsksTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "usage"       -> Usage(r.c) \/ UsageToo(r.c)
      [] r.op = "moves"       -> Moves(r.c, r.a)
      [] r.op = "renewed"     -> Renewed(r.a)
      [] r.op = "end"         -> End(r.a, r.r)
      [] r.op = "waited"      -> WaitedOut(waiting \ Trace[cursor + 1].waiting)
      [] r.op = "minutes"     -> FiveMinutes(r.a)
      [] r.op = "reset"       -> ResetComes(r.a)
      \* Asked with none on its way and none allowed: answered at once.
      [] r.op = "at-once"     -> ~Flying(on[r.c]) /\ ~May(on[r.c]) /\ answered' = {}
                                 /\ UNCHANGED <<at, asked, reset, on, waiting, early, lost, soon, unasked>>
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1 /\ on = [c \in Conversations |-> "a"]
TraceNext ==
    IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ Step(r)
         /\ at' = [a \in Accounts |-> r.at[a]] /\ waiting' = r.waiting /\ answered' = r.answered
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
