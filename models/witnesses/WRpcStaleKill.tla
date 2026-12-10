---------------------------- MODULE WRpcStaleKill ----------------------------
\* Reversed witness: a tracker that ignores reported sub-agent kills/lists (AntigravityAgents before v1.0.39, which
\* accumulated killed 1-card workers until the parent turn ended). NoPhantomEnded must reject it.
EXTENDS RpcChildAgents
=============================================================================
