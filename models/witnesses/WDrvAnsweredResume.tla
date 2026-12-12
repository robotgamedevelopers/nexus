---------------------- MODULE WDrvAnsweredResume ----------------------
\* The old FinishWith left the launch's --resume id in place after an answer.
EXTENDS ClaudeDriver

BrokenResult(k) == \E window \in Windows : ResultWindowWith(k, window, Refuse, NotFound, FALSE)
BrokenSpec == Init /\ [][NextWith(Stop, Apply, BrokenResult, Refuse, NotFound)]_vars
=======================================================================
