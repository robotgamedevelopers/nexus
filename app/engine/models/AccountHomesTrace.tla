--------------------------- MODULE AccountHomesTrace ---------------------------
\* A trace of the real engine (app/tests/account_homes_walk.cpp): what is on the disk, and which drivers run where, after
\* each step.
EXTENDS AccountHomes, AccountHomesTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "signin"  -> SignIn(r.b)
      [] r.op = "prompt"  -> Prompt(r.t)
      [] r.op = "answer"  -> Answer(r.t)
      [] r.op = "renew"   -> Renew(r.t)
      [] r.op = "store"   -> Store(r.t)
      [] r.op = "switch"  -> Switch(r.t, r.b)
      [] r.op = "goes-on" -> SwitchGoesOn(r.t, r.b)
      [] r.op = "ended"   -> Ended(r.t)
      [] r.op = "restart" -> Restart
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN acct = r.acct /\ run = r.run /\ old = r.old /\ files = r.files
=============================================================================
