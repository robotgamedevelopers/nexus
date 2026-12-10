--------------------------- MODULE WEndedWorkOneStep ---------------------------
\* Reversed witness: the send's commit is taken as the delivery (the code at 8a59cd09: the facts cleared in the step
\* that writes the send, the payload only in the pipe write after it), so a crash between them loses the facts.
\* ClearedWasReceived must reject it.
EXTENDS EndedWork
Yes == TRUE
=============================================================================
