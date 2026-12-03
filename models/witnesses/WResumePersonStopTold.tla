------------------------ MODULE WResumePersonStopTold ------------------------
\* Reversed witness: the person stops a turn the server was already stopping, and the prompt to go on that the
\* server's stop put first stays: a turn the person stopped would be told to go on. Its cfg replaces PersonTakesBack
\* with FALSE. PersonStopNotResumed must reject it.
EXTENDS ResumeInterrupted
Never == FALSE
=============================================================================
