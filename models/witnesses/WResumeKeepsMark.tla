--------------------------- MODULE WResumeKeepsMark ---------------------------
\* Reversed witness: the restore writes the prompt in but leaves the mark, so the next stop tells the AI again
\* though it was idle. Debt must reject it.
EXTENDS ResumeInterrupted
BrokenSpec == Init /\ [][NextWith(LAMBDA s : RestoreWith(s, FALSE), DriverExit, Stop)]_vars
=============================================================================
