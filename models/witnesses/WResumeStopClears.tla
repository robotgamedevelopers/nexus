-------------------------- MODULE WResumeStopClears --------------------------
\* Reversed witness: the stop's own ending of the drivers commits the mark cleared (a supervisor that kept writing
\* it once the server was stopping), so an AI stopped cleanly mid-turn is not told to go on. Debt must reject it.
EXTENDS ResumeInterrupted
BrokenSpec == Init /\ [][NextWith(Restore, DriverExit, StopWith(LAMBDA m : [s \in S |-> FALSE]))]_vars
=============================================================================
