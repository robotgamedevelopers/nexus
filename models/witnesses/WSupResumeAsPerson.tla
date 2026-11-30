------------------------- MODULE WSupResumeAsPerson -------------------------
\* Reversed witness: the server's prompt "The session was interrupted. Please continue" shows as the person's entry
\* (ShowsSystemPrompt <- YesShowsSystemPrompt), as the code did before 2026-11-30 (#222: after a restart that cut a
\* turn, the tab showed it as if Glenn had typed it). A restart that finds the AI working, or a recovery of a broken
\* session that was working, appends it as "P". NoSystemPromptAsPerson must reject it.
EXTENDS MCSupervisor
=============================================================================
