--------------------------- MODULE WRpcSpawnUntied ---------------------------
\* Reversed witness: the driver of this change's second round, which tied no spawn calls. Two calls of one task name
\* are open; Muse admits one, whose child's item starts waiting, and refuses the other, which made none; the refused
\* call's window holds its sibling's item, and its failure stalls that healthy child. OwnChildOnly must reject it.
EXTENDS RpcChildAgents
=============================================================================
