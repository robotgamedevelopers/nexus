----------------------- MODULE WStopGreyStopDropsQueue -----------------------
\* Reversed witness: a plain stop (Command-Escape, /stop) that dropped the session's queue, as only the blank slate may.
\* StopKeepsQueue must reject it.
EXTENDS StopGrey
=============================================================================
