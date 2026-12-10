----------------------- MODULE WStopGreyStopKeepsQueue -----------------------
\* Reversed witness: the plain stop (Command-Escape, /stop) as it was before 2026-12-10, the session on screen only and
\* its queue kept, which opened the next turn once the stopped one was done while the AI was stopped. Glenn, 2026-12-10:
\* "stop clears queued prompts" / "its a blank slate. tabula rasa.". NoTurnWhileStopped must reject it.
EXTENDS StopGrey
=============================================================================
