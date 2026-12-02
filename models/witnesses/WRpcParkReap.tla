---------------------------- MODULE WRpcParkReap ----------------------------
\* Reversed witness (the driver before parking, and #554's, which changed only how the process was ended): Antigravity's
\* host reaped at every turn's end, so every next turn loads the conversation into a new process and agy tells the AI
\* its sub-agents and background tasks were stopped by a server restart (Emma, 2026-12-01). NoFalseRestart must
\* reject it.
EXTENDS RpcChildAgents
=============================================================================
