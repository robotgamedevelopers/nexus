-------------------------- MODULE WSprintRehookAny --------------------------
\* Reversed witness: the helper before 2026-11-30, which hooked the AI in again on any "hook in first", in the role
\* nova-sprint named, whatever the AI had hooked in as through this server (and so an AI that never hooked in, on a
\* nova-sprint before #865, was hooked in as a worker by policy show). RehookOnlyOwn must reject it.
EXTENDS SprintRehook

AnyRehooks(k, a) == a.said = "first" /\ ~(a.role = "worker" /\ k = "coord")

CallAny(k) ==
    /\ Step
    /\ \E a \in Answers :
        IF AnyRehooks(k, a)
        THEN /\ Ev(k, a.said, a.role, TRUE)
             /\ sprint' = a.role /\ fresh' = TRUE
        ELSE Ev(k, a.said, a.role, FALSE) /\ UNCHANGED <<sprint, fresh>>
    /\ UNCHANGED <<record, own>>

BrokenSpec == Init /\ [][Next \/ \E k \in Kinds : CallAny(k)]_vars
=============================================================================
