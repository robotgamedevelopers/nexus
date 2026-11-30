------------------------- MODULE WResumeOnDriverExit -------------------------
\* Reversed witness: a driver's own exit, with the server running, writes the prompt in as a stop would. Only a
\* stop of the server tells an AI to go on: NeverIdleTold must reject it.
EXTENDS ResumeInterrupted
BrokenSpec == Init /\ [][NextWith(Restore, LAMBDA s : DriverExitWith(s, TRUE), Stop)]_vars
=============================================================================
