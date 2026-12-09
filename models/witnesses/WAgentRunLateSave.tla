--------------------------- MODULE WAgentRunLateSave ---------------------------
\* Reversed witness (the cold review of PR #1218, 2026-12-09): a supervisor's late save, after the run was made done,
\* moved it back to cleaning. DoneIsFinal must reject it.
EXTENDS AgentRun
=============================================================================
