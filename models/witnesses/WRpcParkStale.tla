---------------------------- MODULE WRpcParkStale ----------------------------
\* Reversed witness: a park that leaves the count as the turn left it (Antigravity's tracker, which never hears a
\* sub-agent end, not started afresh), so the server shows agents running on an AI that is stopped. ZeroWhenIdle must
\* reject it.
EXTENDS RpcChildAgents
=============================================================================
