------------------------- MODULE WSupContinueTwice --------------------------
\* Reversed witness: the turn that wrote a continuation again ends and keeps it (Close does not clear cont), so the
\* next idle driver writes the same prompt a third time: the limit's one resend became two. AtMostOnce must reject it.
EXTENDS MCSupervisor

CloseKeepingCont(x) ==
    LET y == [x EXCEPT !.fate[x.prompt] = "answered", !.open = 0, !.prompt = 0, !.phase = "idle",
                       !.finished = TRUE, !.failed = 0]
        z == IF x.errored /\ ~x.lerr THEN Owe(y, x.phase = "working") ELSE y
    IN IF x.nocred THEN QuietEnd(z) ELSE z
=============================================================================
