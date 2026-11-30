------------------------------ MODULE WClaudeNoBusy ------------------------------
\* Reversed witness: a Claude driver that counts background shells but never writes busy. When the last background task
\* ends with no turn open its count falls to zero before Claude begins the turn it queued, and the server shows grey.
\* GreyMeansStopped must reject it.
EXTENDS ClaudeChildAgents
=============================================================================
