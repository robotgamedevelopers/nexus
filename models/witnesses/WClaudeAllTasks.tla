------------------------------ MODULE WClaudeAllTasks ------------------------------
\* Reversed witness: a Claude driver whose child-agent count fails; it counts every task, so a shell (or an ambient task) shows as an agent.
\* DriverExact must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
