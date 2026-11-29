--------------------------- MODULE LoginPreparation ---------------------------
EXTENDS Naturals
VARIABLES phase, last
vars == <<phase, last>>
Inputs == [needsLogin : BOOLEAN, acknowledged : BOOLEAN, ownsOffer : BOOLEAN]
Empty == [needsLogin |-> TRUE, acknowledged |-> FALSE, ownsOffer |-> FALSE]
Init == phase = "pending" /\ last = Empty
Result(i) == IF ~i.needsLogin THEN "verified"
             ELSE IF i.acknowledged /\ ~i.ownsOffer THEN "failed" ELSE "pending"
Step(i) == phase' = Result(i) /\ last' = i
Next == \E i \in Inputs : Step(i)
Spec == Init /\ [][Next]_vars
TypeOK == phase \in {"pending", "verified", "failed"}
VerifiedSlot == phase = "verified" <=> ~last.needsLogin
RefusedSlot == phase = "failed" <=> last.needsLogin /\ last.acknowledged /\ ~last.ownsOffer
=============================================================================
