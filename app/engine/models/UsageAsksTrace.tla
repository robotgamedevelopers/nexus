---------------------------- MODULE UsageAsksTrace ----------------------------
\* Trace check: usage_asks_walk drives the real ClaudeUsageAsks and records where each lookup is,
\* which cards it will write, and the cards each step drew and wrote. A step the model cannot take is a deadlock.
EXTENDS UsageAsks, UsageAsksTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "usage"       -> Usage(r.c) \/ UsageToo(r.c)
      \* Asked with none on its way and none allowed.
      [] r.op = "alone"       -> UsageAlone(r.c) /\ ~May(on[r.c])
      [] r.op = "moves"       -> Moves(r.c, r.a)
      [] r.op = "renewed"     -> Renewed(r.a)
      [] r.op = "end"         -> End(r.a, r.r, r.f)
      [] r.op = "minutes"     -> FiveMinutes(r.a)
      [] r.op = "reset"       -> ResetComes(r.a)
      [] r.op = "learns"      -> Learns(r.a)
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1 /\ on = [c \in Conversations |-> "a"] /\ known = [a \in Accounts |-> FALSE]
TraceNext ==
    IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ Step(r)
         /\ at' = [a \in Accounts |-> r.at[a]] /\ open' = r.open /\ drew' = r.drew /\ wrote' = r.wrote
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
