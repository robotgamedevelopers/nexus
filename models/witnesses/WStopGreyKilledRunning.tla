------------------------- MODULE WStopGreyKilledRunning -------------------------
\* Reversed witness: a job whose wrapper died before it wrote an exit code read as running for ever (Johnny's own-30 and own-13, 2026-12-09). FinishedReleased must reject it.
EXTENDS StopGrey
=============================================================================
