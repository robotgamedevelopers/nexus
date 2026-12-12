----------------------- MODULE IosNotificationsTrace ------------------------
EXTENDS IosNotifications, IosNotificationsTraceData, Sequences, Naturals
VARIABLE row
traceVars == <<vars, row>>
Do(t) == CASE t.op = "post" -> Post(t.s)
           [] t.op = "withdraw" -> Withdraw(t.s)
           [] t.op = "grant" -> Answer(TRUE)
           [] t.op = "deny" -> Answer(FALSE)
TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Do(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars
TraceMatches == /\ check = Trace[row].check
                /\ delivered = Trace[row].delivered
=============================================================================
