------------------------- MODULE WLoopSummaryNever -------------------------
\* Reversed witness: the server starting again owes no return summary (OwesOnRestart <- NeverOwes), so the AI resuming
\* its conversation is not told the server started again. SummaryAfterReturn must reject it.
EXTENDS MCLoopPass
=============================================================================
