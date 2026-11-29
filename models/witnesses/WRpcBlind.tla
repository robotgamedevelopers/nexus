------------------------------ MODULE WRpcBlind ------------------------------
\* Reversed witness (the driver before this model): it reads only Codex's collabAgentToolCall items, so the starts
\* Codex 0.16x reports as subAgentActivity items pass it by, and a turn with three agents shows the AI alone.
\* NeverUnder must reject it.
EXTENDS RpcChildAgents
=============================================================================
