------------------------- MODULE WResumeKeepsAgents -------------------------
\* Begin, Spawn, PersonStop, EndTurn with matching limits must violate PersonStopEndsAgents
\* if the old driver and its agents are kept after the person stops the turn.
EXTENDS ResumeInterrupted
Never == FALSE
=============================================================================
