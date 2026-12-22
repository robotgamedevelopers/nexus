------------------------- MODULE WStopGreyUnknownHeld -------------------------
\* Reversed witness: a job its machine has no record of held, and asked again every sweep, for ever (Stella's 18 jobs on intel and vision, 2026-12-18: run as one login, asked as another; 2,579 refused waits). FinishedReleased must reject it.
EXTENDS StopGrey
=============================================================================
