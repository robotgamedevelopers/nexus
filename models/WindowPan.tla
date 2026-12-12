---------------------------- MODULE WindowPan ----------------------------
\* View::panPage takes a stream from Begin until its page goes away. A different
\* AI may draw the same transcript node. The page includes that AI identity.
\* Glide.tla handles displacement, edge spring and catching within one page.
CONSTANT LoseCapture
Pages == {"first", "second", "help", "picker"}
VARIABLES page, owner, discarded, moved
vars == <<page, owner, discarded, moved>>

Init == /\ page = "first" /\ owner = "none" /\ discarded = FALSE /\ moved = FALSE
Begin == /\ owner' = page /\ discarded' = FALSE /\ moved' = FALSE
         /\ UNCHANGED page
Switch == /\ page' \in Pages \ {page}
          /\ discarded' = IF LoseCapture THEN FALSE ELSE owner # "none"
          /\ moved' = FALSE
          /\ UNCHANGED owner
Delta == /\ owner # "none" /\ moved' = ~discarded
         /\ UNCHANGED <<page, owner, discarded>>
Next == Begin \/ Switch \/ Delta
Spec == Init /\ [][Next]_vars
SamePage == moved => page = owner
==========================================================================
