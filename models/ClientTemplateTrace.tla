------------------- MODULE ClientTemplateTrace --------------------
EXTENDS ClientTemplateMerge, ClientTemplateTraceData, Sequences
VARIABLE n
Init == n = 1
Next == n < Len(Trace) /\ n' = n + 1
Matches ==
    LET t == Trace[n] IN
    t.result = Merge(t.before, t.seen, t.vals, t.changed)
====================================================================
