-------------------------- MODULE WWakeRunningOnly --------------------------
\* Reversed witness (the driver of #217): the host is kept only while an agent runs, and Codex's turn holds no result
\* of an agent that ended inside it, so an agent that finishes before the AI's reply ends, unwaited, has its result
\* reaped with the host. ResultsKept must reject it.
EXTENDS RpcWake
=============================================================================
