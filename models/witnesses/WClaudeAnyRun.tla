------------------------------ MODULE WClaudeAnyRun ------------------------------
\* Reversed witness: a Claude driver whose child-agent count fails; a late notification for an agent's older run ends the run that is going, and the count drops below the agents running.
\* DriverExact must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
