-------------------------- MODULE ClaudeRenewalsTrace --------------------------
\* Trace check: claude_renewals_walk drives the real ClaudeRenewals and records its own view, whether anything waits,
\* and what it told, after every step.
EXTENDS ClaudeRenewals, ClaudeRenewalsTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "refused"   -> Refused
      [] r.op = "ended"     -> EndedToken
      [] r.op = "look"      -> Look
      [] r.op = "nobody"    -> NobodyWaits
      [] r.op = "start"     -> Start
      [] r.op = "run"       -> Run
      [] r.op = "minute"    -> Minute
      [] r.op = "window"    -> Window
      [] r.op \in {"renewed", "live", "bad", "none"} -> End(r.op)
      [] r.op = "signed-in" -> SignedIn
      [] OTHER              -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) /\ looked' = Trace[cursor'].looked
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ running = r.running /\ forced = r.forced /\ asked = r.asked /\ owed = r.owed /\ caught = r.caught /\ start = r.start
    /\ startNow = r.startNow /\ looked = r.looked
    /\ replaced = r.replaced /\ answers = r.answers /\ then = r.then /\ Waits = r.waits
=============================================================================
