---------------------------- MODULE WSupAgentsCut ----------------------------
\* Reversed witness: a change that can wait (the account, the limit loosened) ends an idle driver whose child agents
\* still run, as the code did before 2026-11-30. Its cfg replaces AgentsWait with FALSE. RetireKeepsAgents must
\* reject it.
EXTENDS MCSupervisor
=============================================================================
