------------------------------ MODULE WClaudeFlatWorkflow ------------------------------
\* Reversed witness: a Claude driver that reads no workflow's agents, so a workflow running two counts once
\* (re-29452ec5: each workflow one background program, its agents uncounted). ShownExact must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
