---------------------------- MODULE WEndedWorkTwice ----------------------------
\* Reversed witness: the send tells what ended but does not clear it in its step, so a later send (or a restart)
\* tells it again. SeenOnce must reject it.
EXTENDS EndedWork
Never == FALSE
=============================================================================
