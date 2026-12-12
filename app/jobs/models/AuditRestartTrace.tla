--------------------------- MODULE AuditRestartTrace ---------------------------
EXTENDS Naturals, Sequences, AuditRestartData

\* Each run keeps the first row and bytes 0..cut of the second. A newline
\* completes that row. A third append must survive another cold restart.
VARIABLE cut
Init == cut = 0
Next == /\ cut < Width
        /\ cut' = cut + 1
Spec == Init /\ [][Next]_cut
PrefixSurvives ==
    LET row == Observed[cut + 1]
        committed == IF cut = Width THEN 2 ELSE 1
    IN  /\ Width > 1
        /\ Len(Observed) = Width + 1
        /\ row.cut = cut
        /\ row.loaded = committed
        /\ row.finalRows = committed + 1
        /\ row.exact
==============================================================================
