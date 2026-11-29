------------------------- MODULE WRpcZeroOnSuccess -------------------------
\* Reversed witness (the driver before this model): it writes zero only when the parent's turn completes, so a turn
\* that fails or is stopped with an agent counted leaves the server's count above zero until the driver exits.
\* ZeroWhenIdle must reject it.
EXTENDS RpcChildAgents
=============================================================================
