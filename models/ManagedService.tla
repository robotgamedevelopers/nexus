-------------------------- MODULE ManagedService --------------------------
EXTENDS Naturals, FiniteSets

\* One configured service name. A replacement nexus-server can start before
\* the previous server's helper has finished terminating the old process group.
\* A group remains live until its descendants have exited. Expire abstracts a
\* scheduled interval or keepalive retry deadline passing while the job is idle.
\*
\* The lease marker names the last group by number (src/server/service_process.cpp markGroup). Once that group has
\* ended, an unrelated process may take the number as its own group (foreign). The helper waits only for its own
\* group: a leader that started at another time than the marker says is not ours (ourGroupPresent). Fault "number"
\* is the code before 2026-11-30, which judged by the number alone, and so never started beside a stranger's group
\* (audit SWAP-20): NoFalseWedge is violated (witnesses/WManagedServiceNumber.cfg).
CONSTANT Fault
Owners == {1, 2}
Modes == {"off", "keep", "timer"}
VARIABLES mode, due, groups, claimed, timerRuns, foreign
vars == <<mode, due, groups, claimed, timerRuns, foreign>>

Init == /\ mode = [a \in Owners |-> "off"]
        /\ due = [a \in Owners |-> FALSE]
        /\ groups = {} /\ claimed = FALSE /\ timerRuns = 0 /\ foreign = FALSE

Configure(a, m) == /\ mode' = [mode EXCEPT ![a] = m]
                   /\ due' = IF m = mode[a] THEN due
                             ELSE [due EXCEPT ![a] = (m = "keep")]
                   /\ claimed' = IF Fault = "forget" /\ mode[a] = "off" THEN FALSE ELSE claimed
                   /\ UNCHANGED <<groups, timerRuns, foreign>>

\* A replacement can wake from its own deadline while the previous server's
\* durable timer claim still covers the interval. Only expiry of that claim
\* permits a second successful launch. timerRuns independently counts executions.
Expire(a, newInterval) ==
    /\ mode[a] # "off" /\ a \notin groups
    /\ due' = [due EXCEPT ![a] = TRUE]
    /\ claimed' = IF newInterval THEN FALSE ELSE claimed
    /\ timerRuns' = IF newInterval THEN 0 ELSE timerRuns
    /\ UNCHANGED <<mode, groups, foreign>>

Launch(a) == /\ mode[a] # "off" /\ (due[a] \/ Fault = "early")
             /\ a \notin groups /\ (groups = {} \/ Fault = "overlap")
             /\ (~foreign \/ Fault # "number")
             /\ (mode[a] # "timer" \/ ~claimed)
             /\ groups' = groups \cup {a}
             /\ due' = [due EXCEPT ![a] = FALSE]
             /\ claimed' = (claimed \/ mode[a] = "timer")
             /\ timerRuns' = IF mode[a] = "timer" THEN timerRuns + 1 ELSE timerRuns
             /\ foreign' = FALSE
             /\ UNCHANGED mode

Reap(a) == /\ a \in groups /\ groups' = groups \ {a}
           /\ UNCHANGED <<mode, due, claimed, timerRuns, foreign>>

\* With no group of ours left, another process takes the marker's number as its group, and later ends.
Reuse == /\ groups = {} /\ ~foreign /\ foreign' = TRUE
         /\ UNCHANGED <<mode, due, groups, claimed, timerRuns>>
ForeignEnds == /\ foreign /\ foreign' = FALSE
               /\ UNCHANGED <<mode, due, groups, claimed, timerRuns>>

Next == \E a \in Owners : \/ \E m \in Modes : Configure(a, m)
                           \/ \E newInterval \in BOOLEAN : Expire(a, newInterval)
                           \/ Launch(a) \/ Reap(a)
        \/ Reuse \/ ForeignEnds
Spec == Init /\ [][Next]_vars
\* A helper tried again (the server's retry) launches a service that is due once nothing of its own runs.
FairSpec == Spec /\ \A a \in Owners : WF_vars(Launch(a))

OneProcessGroup == Cardinality(groups) <= 1
OneRunPerInterval == timerRuns <= 1
OnlyWhenDue == [][\A a \in groups' \ groups : mode[a] # "off" /\ due[a]]_vars
\* A kept-alive service that is due, with no group of its own (or of the other owner) present, is started: a stranger's
\* group under the marker's old number never wedges it.
NoFalseWedge == \A a \in Owners :
    [](mode[a] = "keep" /\ due[a] /\ groups = {} => <>(groups # {} \/ mode[a] # "keep" \/ ~due[a]))
=============================================================================
