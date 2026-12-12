------------------------ MODULE TerminalPointer ------------------------
\* A gesture belongs either to the view or to the terminal program. 0 is
\* idle and two pointer identifiers let another finger finish first.
EXTENDS Naturals
CONSTANT Orphan
VARIABLES owner, offered, badRelease
vars == <<owner, offered, badRelease>>
Init == owner = 0 /\ offered = FALSE /\ badRelease = FALSE

Step(kind, id, hit) ==
    LET takes == CASE kind = "press" -> hit /\ owner = 0
                   [] kind = "move" -> IF owner = 0 THEN hit ELSE owner = id
                   [] kind = "wheel" -> hit
                   [] kind = "release" -> owner = id \/ Orphan
    IN /\ offered' = takes
       /\ owner' = CASE kind = "press" /\ takes -> id
                     [] kind = "release" /\ takes -> 0
                     [] OTHER -> owner
       /\ badRelease' = (kind = "release" /\ takes /\ owner # id)
Next == \E k \in {"press","move","wheel","release"}, id \in 1..2, hit \in BOOLEAN : Step(k,id,hit)
Spec == Init /\ [][Next]_vars
OnlyOwnRelease == ~badRelease
========================================================================
