---------------------- MODULE WAppSessionMenuUnlistedPasses ----------------------
\* Reversed witness: every window binding passes through the open menu and closes it, not only the listed ones (a menu
\* that is modal for no key). OnlyListedLeave must reject it.
EXTENDS AppSessionMenu

BrokenPass == \E a \in Actions : PassWith(a, TRUE)

BrokenSpec == Init /\ [][NextWithPass(Press, Move, Lift, Key, Command, TabStep, Follow, BrokenPass)]_vars
=============================================================================
