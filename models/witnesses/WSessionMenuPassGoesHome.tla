---------------------- MODULE WSessionMenuPassGoesHome ----------------------
\* Reversed witness: a listed action closes the menu as Escape does, back on the tab it first opened on, so Command-N
\* after Right makes the new session in the first AI, not the one the menu was under. PassClosesOnTheAI must reject it.
EXTENDS SessionMenu

BrokenPass == \E a \in Passes :
    /\ phase = "open"
    /\ chosen' = None
    /\ Close /\ keyed' = FALSE /\ menuAI' = None
    /\ ai' = home
    /\ IF a = "new_session" THEN shownOf' \in {[shownOf EXCEPT ![home] = r] : r \in Rows} ELSE UNCHANGED shownOf
    /\ UNCHANGED <<moving, home>>
    /\ Did(a, "off")

BrokenSpec == Init /\ [][NextWithPass(Press, Move, Lift, Key, Command, AIStep, Follow, BrokenPass)]_vars
=============================================================================
