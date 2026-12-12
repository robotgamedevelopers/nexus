------------------------------- MODULE Reexec -------------------------------
\* Refinement of the serving edge of Supervision!SupWatch. The server swapped
\* from build 1 to 2, which has already crashed once. Build 3 remains shunned.
\* A watch crosses exec as a direct child (73) or an observed server (0).
EXTENDS Naturals
CONSTANT Bug
VARIABLES s, initial
vars == <<s, initial>>

Init == /\ initial \in {0, 73}
        /\ s = [phase |-> "watch", image |-> 1, child |-> initial,
                 owners |-> 1, crashes |-> 1, shunned |-> TRUE,
                 bad |-> FALSE, active |-> 2]

Prepare == /\ s.phase = "watch"
           /\ s' = [s EXCEPT !.phase = "handoff",
                              !.owners = IF Bug = "unlock" THEN 2 ELSE 1]
Replace == /\ s.phase = "handoff"
           /\ s' = [s EXCEPT !.phase = "resumed", !.image = s.active,
                              !.child = IF Bug = "forget" THEN 0 ELSE s.child,
                              !.crashes = IF Bug = "reset" THEN 0 ELSE s.crashes]
Refuse == /\ s.phase = "handoff"
          /\ s' = [s EXCEPT !.phase = "refused"]
\* The next crash reaches the rollback limit. Reap, Rollback and selection
\* (checked separately by Supervision) retire the failed child before the new spawn.
Crash == /\ s.phase \in {"resumed", "refused"}
         /\ s.crashes + 1 = 2
         /\ s' = [s EXCEPT !.phase = "rollback", !.active = 1,
                            !.bad = TRUE, !.crashes = 0, !.child = 0]
Next == /\ UNCHANGED initial
        /\ (Prepare \/ Replace \/ Refuse \/ Crash)
Spec == Init /\ [][Next]_vars
OneSupervisor == s.owners = 1
ChildKept == s.phase # "rollback" => s.child = initial
RollbackIntact == /\ s.shunned
                  /\ IF s.phase = "rollback"
                     THEN s.active = 1 /\ s.bad /\ s.crashes = 0
                     ELSE s.active = 2 /\ ~s.bad /\ s.crashes = 1
=============================================================================
