------------------------------ MODULE WClaudeGreyMain ------------------------------
\* Reversed witness: the Claude driver as it was before busy. It counts no shell, writes no busy and ignores a stop with
\* no turn open, so the server shows the AI grey while a background shell it started runs, or while Claude has a
\* result it is about to begin a turn of its own for. GreyMeansStopped must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
