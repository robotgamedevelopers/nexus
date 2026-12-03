------------------------- MODULE WCJNoTruncate -------------------------
\* Reversed witness: a write appends without truncating the journal to the committed length first. A tail a crashed
\* write left (a stale entry, or a torn one) ends up inside the next committed length. HistoryExact must reject it.
EXTENDS ConfigJournal

BrokenSpec == Init /\ [][NextWith(TruncateWith(Len(journal)), Commit)]_vars
=============================================================================
