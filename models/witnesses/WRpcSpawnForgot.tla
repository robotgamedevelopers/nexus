--------------------------- MODULE WRpcSpawnForgot ---------------------------
\* Reversed witness: the driver of this change's third round, which tied only spawn calls open at once. A call is
\* answered before its child's item is reported; a second call of the same task name starts; the first call's item
\* then starts inside the second's window; the second fails having made none, and its failure stalls the first's
\* healthy child. OwnChildOnly must reject it.
EXTENDS RpcChildAgents
=============================================================================
