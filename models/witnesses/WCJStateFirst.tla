------------------------- MODULE WCJStateFirst -------------------------
\* Reversed witness: state.json is committed with the new length before the journal holds the entry (the journal
\* appended and synced after it). A crash between the two leaves a committed length the journal does not reach:
\* the committed entry is lost. HistoryExact must reject it.
EXTENDS ConfigJournal

EarlyCommit ==
    /\ pc = "truncated"
    /\ committed' = Len(journal) + Len(inline) + 1
    /\ inline' = <<>>
    /\ nextId' = nextId + 1
    /\ done' = Append(done, <<nextId, attempt>>)
    /\ pc' = "late"
    /\ UNCHANGED <<journal, durable, attempt>>

\* The journal catches up with what state.json already says: the entries done holds past its end.
LateAppend ==
    /\ pc = "late"
    /\ journal' = journal \o SubSeq(done, Len(journal) + 1, committed)
    /\ durable' = committed
    /\ pc' = "idle"
    /\ UNCHANGED <<inline, committed, nextId, attempt, done>>

BrokenSpec == Init /\ [][Truncate \/ EarlyCommit \/ LateAppend \/ Crash]_vars
=============================================================================
