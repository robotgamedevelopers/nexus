--------------------------- MODULE WWakeIntoTurn ---------------------------
\* Reversed witness: a server that opens a turn for every wake it reads, one that crossed a person's send among them,
\* so two turns are open at once. OneTurn must reject it.
EXTENDS RpcWake
=============================================================================
