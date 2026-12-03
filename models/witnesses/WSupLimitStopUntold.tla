------------------------- MODULE WSupLimitStopUntold -------------------------
\* Reversed witness: the server stops a turn under a limit tightened by a reload and writes nothing to tell the AI to
\* go on, as the code did before 2026-11-30 (Stella's turn stayed stopped until someone nudged her). Its cfg replaces
\* LimitStopTells with FALSE. ServerStopTold must reject it.
EXTENDS MCSupervisor
=============================================================================
