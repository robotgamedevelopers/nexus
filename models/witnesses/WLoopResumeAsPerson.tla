------------------------- MODULE WLoopResumeAsPerson -------------------------
\* Reversed witness: the recovery after a crash that cut a turn shows the server's prompt, "The session was interrupted.
\* Please continue", as the person's entry (ShowsResume <- YesShowsResume), as the code did before 2026-11-30 (#222).
\* NoSystemPromptAsPerson must reject it.
EXTENDS MCLoopPass
=============================================================================
