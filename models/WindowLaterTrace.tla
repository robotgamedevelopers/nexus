------------------------- MODULE WindowLaterTrace --------------------------
\* The command's view of SignIn.Need and Claim while a server is running before login.
\* signin_test supplies the server's observed start count and the command's poll results.
\* The scripted clock crosses an entire command budget before login, then crosses the
\* same interval after the first claim. A late disconnect cannot renew that interval.
EXTENDS Naturals, Sequences, WindowLaterTraceData

VARIABLE i
Events == <<"ask", "later", "attach", "claim", "gone", "limit">>
ASSUME Len(Trace) = Len(Events)
Init == i = 1
Next == IF i < Len(Trace) THEN i' = i + 1 ELSE UNCHANGED i
Spec == Init /\ [][Next]_i

WaitForClaim == i < 4 => ~Trace[i].expired
TraceMatches ==
    /\ Trace[i].op = Events[i]
    /\ Trace[i].starts = (IF i < 4 THEN 0 ELSE 1)
    /\ Trace[i].announced = (i = 1)
    /\ Trace[i].expired = (i = 6)
============================================================================
