----------------------- MODULE WStopGreyBlankKeepsWake -----------------------
\* Reversed witness: the server before this change, where /stop all and closing every tab kept the AI's self-wakes,
\* which came back as turns by themselves after the person stopped everything (Glenn, 2026-12-09). BlankSlateEmpty must
\* reject it.
EXTENDS StopGrey
=============================================================================
