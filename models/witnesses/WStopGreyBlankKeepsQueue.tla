----------------------- MODULE WStopGreyBlankKeepsQueue -----------------------
\* Reversed witness: a blank slate (/stop all, every session tab closed) that kept the AI's queued prompts, which opened
\* the next turn by themselves once the stopped one was done. BlankSlateEmpty must reject it.
EXTENDS StopGrey
=============================================================================
