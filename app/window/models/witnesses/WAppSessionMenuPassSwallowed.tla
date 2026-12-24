---------------------- MODULE WAppSessionMenuPassSwallowed ----------------------
\* Reversed witness: the open menu takes every key, the listed ones too, so Command-N does nothing while it shows (the
\* menu the owner was using: "even while I have the menu open for the AI session menu, cmd-N should work").
\* PassClosesOnTheAI must reject it.
EXTENDS AppSessionMenu

BrokenPass == \E a \in Actions : PassWith(a, FALSE)

BrokenSpec == Init /\ [][NextWithPass(Press, Move, Lift, Key, Command, TabStep, Follow, BrokenPass)]_vars
=============================================================================
