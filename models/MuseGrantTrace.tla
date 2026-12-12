-------------------------- MODULE MuseGrantTrace --------------------------
\* The checking phase of EnrollJournal, with the subscription service unavailable.
\* Each helper handles one staged grant. Only a new sign-in may try that grant again.
\* drivers/rpc/muse_grant_walk.py records actual provider calls and helper exits.
EXTENDS Naturals, Sequences, MuseGrantTraceData
VARIABLES i, checks
vars == <<i, checks>>
Init == i = 1 /\ checks = 0
Next ==
    IF i > Len(Trace) THEN UNCHANGED vars
    ELSE /\ i' = i + 1
         /\ CASE Trace[i] = "check" -> checks' = checks + 1
              [] Trace[i] = "end"   -> checks' = 0
Spec == Init /\ [][Next]_vars
SingleCheck == checks <= 1
CheckReached == IF i <= Len(Trace) THEN Trace[i] = "end" => checks = 1 ELSE checks = 0
=============================================================================
