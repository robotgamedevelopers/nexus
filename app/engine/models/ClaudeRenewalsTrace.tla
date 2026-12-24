-------------------------- MODULE ClaudeRenewalsTrace --------------------------
\* Trace check: claude_renewals_walk drives the real ClaudeRenewals and records its own view, whether anything waits,
\* and what it told, after every step.
EXTENDS ClaudeRenewals, ClaudeRenewalsTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "refused"   -> Refused
      [] r.op = "ended"     -> EndedToken
      [] r.op = "start"     -> Start
      [] r.op = "run"       -> Run
      [] r.op = "minute"    -> Minute
      [] r.op = "window"    -> Window
      [] r.op = "renewed"   -> End("good", TRUE)
      [] r.op = "live"      -> End("good", FALSE)
      [] r.op = "bad"       -> End("bad", FALSE)
      [] r.op = "none"      -> End("none", FALSE)
      [] r.op = "signed-in" -> SignedIn
      [] OTHER              -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ running = r.running /\ forced = r.forced /\ asked = r.asked /\ owed = r.owed /\ caught = r.caught
    /\ replaced = r.replaced /\ answers = r.answers /\ then = r.then /\ Waits = r.waits
=============================================================================
