-------------------------- MODULE MuseGrantTrace --------------------------
\* drivers/rpc/muse_grant_walk.py drives a provider outage, one explicit
\* recheck, then a new sign-in. That last choice opens a fresh browser
\* flow without checking the same stage a third time.
EXTENDS Naturals, Sequences, MuseGrantTraceData
VARIABLES i, checks, attempts
vars == <<i, checks, attempts>>
Init == i = 1 /\ checks = 0 /\ attempts = 0
Next ==
    IF i > Len(Trace) THEN UNCHANGED vars
    ELSE /\ i' = i + 1
         /\ IF Trace[i] = "check"
               THEN /\ checks' = checks + 1 /\ UNCHANGED attempts
               ELSE /\ checks' = 0 /\ attempts' = attempts + 1
Spec == Init /\ [][Next]_vars
SingleCheck == checks <= 1
CheckReached ==
    IF i > Len(Trace) THEN checks = 0 /\ attempts >= 3
    ELSE IF attempts < 2 /\ Trace[i] # "check"
         THEN checks = 1 /\ Trace[i] = (IF attempts = 0 THEN "25" ELSE "26")
         ELSE TRUE
FreshOffered == IF i <= Len(Trace) /\ attempts >= 2 THEN Trace[i] = "fresh" ELSE TRUE
=============================================================================
