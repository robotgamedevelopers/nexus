-------------------------- MODULE WWakeNeverTaken --------------------------
\* Reversed witness: a server that skips every wake (one older than the wake, sequence rule 8). Finished results then
\* wait on the kept host until the person happens to type again: they depend on someone remembering to check back.
\* Woken must reject it.
EXTENDS RpcWake
=============================================================================
