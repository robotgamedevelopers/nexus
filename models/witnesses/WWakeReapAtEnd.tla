--------------------------- MODULE WWakeReapAtEnd ---------------------------
\* Reversed witness (the driver before #214): every turn's end reaps the harness, so a sub-agent still running when
\* the AI's reply ends is ended with it and its result never reaches the AI. ResultsKept must reject it.
EXTENDS RpcWake
=============================================================================
