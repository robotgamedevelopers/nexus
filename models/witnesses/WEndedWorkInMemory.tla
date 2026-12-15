-------------------------- MODULE WEndedWorkInMemory --------------------------
\* Reversed witness: what ended is kept in the server's memory only (the code before 2026-12-05): a stop loses the
\* facts owed. SeenOnce must reject it.
EXTENDS EndedWork
Dropped(f) == [s \in S |-> 0]
=============================================================================
