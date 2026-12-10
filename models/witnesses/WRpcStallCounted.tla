--------------------------- MODULE WRpcStallCounted ---------------------------
\* Reversed witness: the driver before child_stall_ms, which kept counting a sub-agent Antigravity reported running
\* while it showed no step (Emma, 2026-12-08: 17 minutes, a live pip until killed by hand). CountIsLive must reject it.
EXTENDS RpcChildAgents
=============================================================================
