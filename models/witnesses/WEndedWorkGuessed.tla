--------------------------- MODULE WEndedWorkGuessed ---------------------------
\* Reversed witness: a server that never saw a driver end says its work ended (the "harness started fresh, so its
\* programs have ended" of before 2026-12-05). UnseenOnce must reject it.
EXTENDS EndedWork
Never == FALSE
=============================================================================
