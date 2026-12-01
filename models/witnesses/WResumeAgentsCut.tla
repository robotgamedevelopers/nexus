--------------------------- MODULE WResumeAgentsCut ---------------------------
\* Reversed witness: a reload that loosens the limit ends the idle driver's background agents, as the code did before
\* 2026-11-30 (Glenn, 2026-11-30: "We aim not to interrupt AIs"). Its cfg replaces AgentsWait with FALSE.
\* ReloadKeepsAgents must reject it.
EXTENDS ResumeInterrupted
Never == FALSE
=============================================================================
