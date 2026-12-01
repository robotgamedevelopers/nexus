------------------------- MODULE WSupAgentsCutUntold -------------------------
\* Reversed witness: a tightened limit ends an idle driver whose child agents still run and tells the AI nothing.
\* Its cfg replaces LimitStopTells with FALSE. AgentsCutTold must reject it.
EXTENDS MCSupervisor
=============================================================================
