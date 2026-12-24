--------------------------- MODULE AuditRestartTrace ---------------------------
EXTENDS Naturals, Sequences, AuditRestartData

\* Each run keeps the first row and bytes 0..cut of the second. A newline
\* completes that row. A third append must survive another cold restart.
VARIABLE cut
Init == cut = 0
Next == /\ cut < Width + 9
        /\ cut' = cut + 1
Spec == Init /\ [][Next]_cut
PrefixSurvives ==
    IF cut > Width THEN TRUE ELSE
    LET row == Observed[cut + 1]
        committed == IF cut = Width THEN 2 ELSE 1
    IN  /\ Width > 1
        /\ Len(Observed) = Width + 1
        /\ row.cut = cut
        /\ row.loaded = committed
        /\ row.finalRows = committed + 1
        /\ row.exact

\* The four interruptions occur before writing, halfway through the row,
\* before syncing the file, and before syncing the parent directory.
\* A complete failed flush blocks live retries until the sink reopens.
CompleteRowRetained ==
    IF cut <= Width \/ cut > Width + 8 THEN TRUE ELSE
    LET index == cut - Width
        row == Failures[index]
        expected == IF index <= 4 THEN 1 ELSE 2
    IN  /\ Len(Failures) = 8
        /\ row.stage = ((index - 1) \div 2) + 1
        /\ row.reopen = (index % 2 = 0)
        /\ row.seq = expected
        /\ row.live = expected
        /\ row.retry = expected
        /\ row.finalRows = expected + 1
        /\ row.exact

FlushRequiresReopen ==
    IF cut <= Width \/ cut > Width + 8 THEN TRUE ELSE
    LET row == Failures[cut - Width]
    IN (row.seq = 2) => (row.paused = ~row.reopen)

SkippedRowsVisible ==
    cut = Width + 9 =>
        /\ Skipped.warned
        /\ Skipped.visible = 2
        /\ Skipped.high = 4
        /\ Skipped.refused
        /\ Skipped.preserved
==============================================================================
