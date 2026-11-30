--------------------------- MODULE WGreyLostSolid ---------------------------
\* Reversed witness: the window before this fix, which drew a lost link (not heard for kQuietMs, or no state holding
\* the session) as a solid grey cell, the idle square: "nexus does not know" read as "stopped and waiting" (Aurora,
\* 2026-11-30, while she worked). GreyMeansStopped must reject it.
EXTENDS GreyCursor

BrokenGrey == GreyMeansStoppedWith("lost-solid")
=============================================================================
