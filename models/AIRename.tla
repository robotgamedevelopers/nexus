----------------------------- MODULE AIRename -----------------------------
\* ConfigRepo commits ais.json once. The session, preferences, draft and bus
\* key stay "a" through every rename. The server may stop before publishing
\* its committed change and a window may miss arbitrarily many updates.
EXTENDS Integers, Sequences

CONSTANT Fault
VARIABLES committed, published, shown, preserved
vars == <<committed, published, shown, preserved>>
Names == {"a", "c", "d"}

Init == /\ committed = "a" /\ published = "a" /\ shown = "a" /\ preserved = TRUE

\* A failed keep must not publish the hand edit.
Refuse(n) == /\ published' = IF Fault = "early" THEN n ELSE published
             /\ UNCHANGED <<committed, shown, preserved>>
\* Commit and take normally. Alternatively, stop just after the durable
\* commit. The next server reads the committed record before publishing.
Save(n, stop) == /\ committed' = n
                 /\ published' = IF stop THEN "" ELSE n
                 /\ UNCHANGED <<shown, preserved>>
Recover == /\ published' = committed
           /\ UNCHANGED <<committed, shown, preserved>>
\* Both a live strip and a cold window take a complete roster.
Take == /\ shown' = published
        /\ preserved' = (preserved /\ (Fault # "rekey" \/ shown = published))
        /\ UNCHANGED <<committed, published>>

Step(op, n) ==
    IF published = "" THEN op = "recover" /\ Recover
    ELSE \/ op = "refuse" /\ Refuse(n)
         \/ op \in {"commit", "stop"} /\ Save(n, op = "stop")
         \/ op \in {"show", "reopen"} /\ Take
Next == \E op \in {"refuse","commit","stop","recover","show","reopen"}, n \in Names : Step(op,n)
Spec == Init /\ [][Next]_vars
OnlyCommitted == published = "" \/ published = committed
IdentityKept == preserved
==========================================================================
