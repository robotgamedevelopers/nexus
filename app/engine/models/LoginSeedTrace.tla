---------------------------- MODULE LoginSeedTrace ----------------------------
EXTENDS LoginSeed, LoginSeedTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "seed"     -> Seed(r.who, r.stop)
      [] r.op = "announce" -> Announce
      [] r.op = "open"     -> OpenSession(r.who)
      [] r.op = "block"    -> Block(r.who)
      [] r.op = "signout"  -> SignOut(r.who)
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ marker = r.marker
    /\ login = r.login
    /\ blocked = r.blocked
    /\ sessions = r.sessions
    /\ logged = r.logged
    /\ told = r.told
    /\ heard = r.heard
=============================================================================
