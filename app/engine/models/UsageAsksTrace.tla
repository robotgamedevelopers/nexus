---------------------------- MODULE UsageAsksTrace ----------------------------
\* Trace check: usage_asks_walk drives the real ClaudeUsageAsks and records where each lookup is and who waits. A step the
\* model cannot take is a deadlock.
EXTENDS UsageAsks, UsageAsksTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

\* Several /usage that waited too long go in one call of waited_out.
Gone ==
    /\ waiting' \in [Conversations -> SUBSET Accounts] /\ waiting' # waiting
    /\ \A c \in Conversations : waiting'[c] \subseteq waiting[c]
    /\ UNCHANGED <<at, asked, reset, on, early, soon, unasked>>

Step(r) ==
    CASE r.op = "usage"       -> Usage(r.c) \/ UsageToo(r.c)
      [] r.op = "moves"       -> Moves(r.c, r.a)
      [] r.op = "renewed"     -> Renewed(r.a)
      [] r.op = "end"         -> End(r.a, r.r)
      [] r.op = "waited"      -> Gone
      [] r.op = "minutes"     -> FiveMinutes(r.a)
      [] r.op = "reset"       -> ResetComes(r.a)
      \* Asked with none on its way and none allowed: answered at once.
      [] r.op = "at-once"     -> ~Flying(on[r.c]) /\ ~May(on[r.c]) /\ UNCHANGED vars
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1 /\ on = [c \in Conversations |-> "a"]
TraceNext ==
    IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ waiting' = [c \in Conversations |-> r.waiting[c]]
         /\ Step(r)
         /\ at' = [a \in Accounts |-> r.at[a]]
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
