------------------------------ MODULE BusStartup ------------------------------
EXTENDS BusStartupData

\* The first durable write installs both defaults. A recovery records notices for
\* existing sessions. An interrupted write leaves the last commit intact.
VARIABLES i, commits, ready
vars == <<i, commits, ready>>

Init == /\ i = 1 /\ commits = 0 /\ ready = FALSE
Next ==
    IF i < Len(Trace)
    THEN /\ i' = i + 1
         /\ ready' = ~Trace[i'].failed
         /\ commits' = IF ~ready' THEN commits
                        ELSE CASE Trace[i'].op = "install" -> 1
                               [] Trace[i'].op = "recover" -> commits + 1
                               [] Trace[i'].op = "expand" -> IF commits = 2 THEN 3 ELSE commits
    ELSE UNCHANGED vars
Spec == Init /\ [][Next]_vars

Matches ==
    LET r == Trace[i]
        count == CASE commits = 0 -> 0 [] commits = 3 -> 3 [] OTHER -> 2
    IN /\ r.ready = ready
       /\ r.commits = commits
       /\ r.ais = count
       /\ r.sessions = count
       /\ r.notices = IF commits < 2 THEN 0 ELSE 2
=============================================================================
