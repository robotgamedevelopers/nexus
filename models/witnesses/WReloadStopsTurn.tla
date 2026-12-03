--------------------------- MODULE WReloadStopsTurn ---------------------------
\* Reversed witness: a reload stops the open turn for any change of the limit, a loosening too, as the code stopped a
\* turn for a change of its account's login before 2026-11-30 (Glenn, 2026-11-30: "We aim not to interrupt AIs").
\* Its cfg replaces StopsOnlyWeaker with FALSE. ReloadStopsOnlyWeaker must reject it.
EXTENDS ResumeInterrupted
Never == FALSE
=============================================================================
