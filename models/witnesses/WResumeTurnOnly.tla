--------------------------- MODULE WResumeTurnOnly ---------------------------
\* Reversed witness: the mark counts the open turn alone, so an AI whose background agents run with no turn open
\* is not told to go on after a stop. Debt must reject it.
EXTENDS ResumeInterrupted
MarkTurnOnly(t, a) == t
=============================================================================
