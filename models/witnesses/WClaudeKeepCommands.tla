------------------------------ MODULE WClaudeKeepCommands ------------------------------
\* Reversed witness: a Claude driver that ends without stopping its background commands, which outlive Claude's process
\* and run on uncounted. EndStopsCommands must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
