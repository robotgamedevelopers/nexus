------------------------ MODULE WLoopSummaryEveryTurn ------------------------
\* Reversed witness: what the server owes after it starts again stays owed once said (KeepsOwed <- YesKeepsOwed), so
\* every later turn opens with the return summary again. SummaryOncePerReturn must reject it.
EXTENDS MCLoopPass
=============================================================================
