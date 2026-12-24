------------------------ MODULE ClaudeLoginWaitTrace ------------------------
\* Trace check: claude_login_wait_walk drives two Claude sessions of the real DriverSessionManager under the real book,
\* and records after every step what the sessions show (the turn open and what opened it, the queue, whether a driver
\* runs) and the book's three words.
EXTENDS ClaudeLoginWait, ClaudeLoginWaitTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "person"  -> Submit(r.s, "p")
      [] r.op = "mail"    -> Submit(r.s, "m")
      [] r.op = "refused" -> Refused(r.s)
      [] r.op = "done"    -> Done(r.s)
      [] r.op = "go-on"   -> GoOn(r.s)
      [] r.op = "restart" -> Restart(r.s)
      [] r.op = "look"    -> Look
      [] r.op = "ends"    -> TokenEnds
      [] r.op = "renewed" -> Renewed
      [] r.op = "live"    -> Live
      [] r.op = "free"    -> Free(r.w1, r.o1, r.b1)
      [] r.op = "reset"   -> Reset
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Shows(x, y) == x.open = y.open /\ x.q = y.q /\ (x.drv # "none") = y.alive /\ x.sp = y.stopped /\ x.wait = y.waits
Matches ==
    LET r == Trace[cursor] IN
    /\ Shows(st.s1, r.s1) /\ Shows(st.s2, r.s2)
    /\ st.w = r.w /\ st.o = r.o /\ st.b = r.b /\ st.tok = r.tok
=============================================================================
