--------------------------- MODULE WGreyLimitIdle ---------------------------
\* Reversed witness: the server before this fix, which let interrupted work held behind a model limit fall through to
\* idle once the turn's error was forgotten (a restart): grey with work pending. IdleMeansStopped must reject it.
EXTENDS GreyCursor

BrokenSpec == Init /\ [][NextWith("limit-idle")]_vars
BrokenIdle == IdleMeansStoppedWith("limit-idle")
=============================================================================
