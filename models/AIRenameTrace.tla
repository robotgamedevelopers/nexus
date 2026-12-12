--------------------------- MODULE AIRenameTrace --------------------------
EXTENDS Integers, Sequences, AIRenameTraceData
VARIABLES committed, published, shown, preserved, pos
R == INSTANCE AIRename WITH Fault <- "normal"
vars == <<committed, published, shown, preserved, pos>>
Init == pos = 1 /\ R!Init
Next == IF pos = Len(Trace) THEN UNCHANGED vars
        ELSE LET s == Trace[pos + 1] IN /\ pos' = pos + 1 /\ R!Step(s.op, s.name)
Spec == Init /\ [][Next]_vars
TraceMatches == LET s == Trace[pos] IN
    /\ s.committed = committed /\ s.published = published /\ s.shown = shown
    /\ s.preserved = preserved /\ R!IdentityKept /\ R!OnlyCommitted
==========================================================================
