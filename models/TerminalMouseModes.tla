------------------------ MODULE TerminalMouseModes ------------------------
\* A DECSET list runs from left to right. The last mouse tracking mode wins.
\* X10 (9) has no wire representation. SGR (1006) is independent of tracking.
EXTENDS Naturals, FiniteSets
VARIABLE modes
Tracking == {1000,1002,1003}
Choices == Tracking \cup {9,1006}
Apply(s,m,on) ==
    IF ~on THEN s \ {m}
    ELSE IF m = 1006 THEN s \cup {m}
    ELSE (s \ Tracking) \cup ({m} \cap Tracking)
Init == modes = {}
Step(a,b,on) == modes' = Apply(Apply(modes,a,on),b,on)
Next == \E a,b \in Choices, on \in BOOLEAN : Step(a,b,on)
Spec == Init /\ [][Next]_modes
Exclusive == Cardinality(modes \cap Tracking) <= 1
==========================================================================
