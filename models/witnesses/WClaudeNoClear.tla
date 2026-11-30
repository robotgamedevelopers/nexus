------------------------------ MODULE WClaudeNoClear ------------------------------
\* Reversed witness: a Claude driver whose child-agent count fails; it keeps what it held across a new harness, whose old process ended with every agent in it, so the count stays up with nothing running.
\* DriverExact must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
