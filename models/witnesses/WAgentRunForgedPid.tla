--------------------------- MODULE WAgentRunForgedPid ---------------------------
\* Reversed witness (the cold review of PR #1218, 2026-12-09): the cleanup read the child's pid from the child's own
\* home, so a child that wrote 1 there had it run kill -TERM -- -1, every process of the login. NoForeignKill must
\* reject it.
EXTENDS AgentRun
=============================================================================
