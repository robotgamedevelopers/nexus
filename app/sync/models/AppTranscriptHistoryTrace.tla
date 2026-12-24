---------------------- MODULE AppTranscriptHistoryTrace ----------------------
(* Trace validation for AppTranscriptHistory.tla over one run of the real objects
   (app/sync/tests/transcript_history_walk.cpp): publish_session_projection, an A2 Store on MemFs, a ServerSync and a
   WindowSync that takes the newest entries and asks for the older ones. Each record is read off the code after
   its step: the store's sequence (seq) and its entries by position (store, "-" for none), the window's sequence
   (at), its first position (first) and its entries by position (win), and the frames that wait for the link
   (waiting, a snapshot's apart: ServerSync::stream_frames_waiting). The store as it
   was at each sequence is the store of the record that had it, so the window at an older sequence is judged by that.

   The code's tail is 16 entries and its page 256, so the walk's transcripts run to 40 entries, of which it records
   the version each was written in (a number: 0 for none).

   Checked at every record, as the model's invariants on the real state:
     Held     the window's entries are first..n of the store as it was at the window's position
     Bounds   first is never past the entry after the last
     Paced    no more than two frames wait, though the link takes nothing for many transactions
     Whole    after a "settle" step (both ends ticked until nothing moves) first is 1 *)
EXTENDS Sequences, Integers, FiniteSets, TLC, AppTranscriptHistoryTraceData

VARIABLES cursor, stepValid

vars == <<cursor, stepValid>>

Ops == {"start", "append", "edit", "shorter", "serve", "take", "drop", "back", "compact", "narrow", "settle"}

\* The store at the window's sequence: the last record at or before `c` whose sequence that is.
StoreAt(c, seq) ==
    LET same == {i \in 1..c : Trace[i].seq = seq} IN
    IF same = {} THEN <<>> ELSE Trace[CHOOSE i \in same : TRUE].store
Length(s) == Cardinality({i \in 1..Len(s) : s[i] # 0})

Valid(c) ==
    LET r == Trace[c]
        s == StoreAt(c, r.at) IN
    /\ r.op \in Ops
    /\ Len(r.win) = Len(s)
    /\ \A i \in 1..Len(s) : r.win[i] = IF i >= r.first THEN s[i] ELSE 0
    /\ r.first >= 1 /\ r.first <= Length(s) + 1
    /\ r.waiting <= 2
    /\ (r.op = "settle") => r.first = 1 /\ r.at = r.seq

Init == cursor = 1 /\ stepValid = (Trace[1].op = "start" /\ Valid(1))

TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ stepValid' = (stepValid /\ Valid(cursor'))
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches == stepValid
=============================================================================
