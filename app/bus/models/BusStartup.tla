------------------------------ MODULE BusStartup ------------------------------
EXTENDS BusStartupData

\* The first durable write installs both defaults. Later writes reconcile
\* existing sessions. An interrupted write leaves the last commit intact.
VARIABLES i, commits, ready
vars == <<i, commits, ready>>

Init == /\ i = 1 /\ commits = 0 /\ ready = FALSE
Next ==
    IF i < Len(Trace)
    THEN /\ i' = i + 1
         /\ ready' = ~Trace[i'].failed
         /\ commits' = IF ready' THEN commits + 1 ELSE commits
    ELSE UNCHANGED vars
Spec == Init /\ [][Next]_vars

Matches ==
    LET r == Trace[i]
        count == IF commits = 0 THEN 0 ELSE 2
    IN /\ r.ready = ready
       /\ r.commits = commits
       /\ r.ais = count
       /\ r.sessions = count
       /\ r.notices = IF commits < 2 THEN 0 ELSE 2
=============================================================================
