------------------------- MODULE WDrvResumeSwitch -------------------------
\* Reversed witness: discovery on a resumed driver sets the freshly discovered first model
\* after launch, before a person has made any selection.
EXTENDS ClaudeDriver

BrokenSpec == Init /\ [][Next \/ S(CheckPassWith([f \in Fields |-> "discovered"]))]_vars
=============================================================================
