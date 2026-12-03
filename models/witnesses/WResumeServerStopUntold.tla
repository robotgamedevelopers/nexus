----------------------- MODULE WResumeServerStopUntold -----------------------
\* Reversed witness: the server stops a turn under a limit tightened by a reload and puts nothing first to tell the AI
\* to go on, as the code did before 2026-11-30 (Stella's turn stayed stopped until she was nudged by hand). Its cfg
\* replaces ServerStopTells with FALSE. ServerStopResumed must reject it.
EXTENDS ResumeInterrupted
Never == FALSE
=============================================================================
