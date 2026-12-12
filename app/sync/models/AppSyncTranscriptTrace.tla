----------------------- MODULE AppSyncTranscriptTrace -----------------------
EXTENDS Sequences, Integers, AppSyncTranscriptTraceData

(* R243 for one turn interrupted by /usage and a cold restart. The transcript
   contains entry number, text, sealed and continues, in that order. *)
Before(sealed) == <<1, "before", sealed, FALSE>>
Notice == <<2, "/usage", TRUE, FALSE>>
After(sealed) == <<3, "after", sealed, TRUE>>
Expected == <<
    [turn |-> 100, items |-> <<Before(FALSE)>>],
    [turn |-> 100, items |-> <<Before(TRUE), Notice>>],
    [turn |-> 100, items |-> <<Before(TRUE), Notice, After(FALSE)>>],
    [turn |-> 0,   items |-> <<Before(TRUE), Notice, After(TRUE)>>]
>>

VARIABLE cursor
Init == cursor = 1
Next == cursor' = IF cursor < Len(Expected) THEN cursor + 1 ELSE cursor
TraceSpec == Init /\ [][Next]_cursor
Matches == Len(Trace) = Len(Expected) /\ Trace[cursor] = Expected[cursor]
=============================================================================
