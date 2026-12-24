--------------------------- MODULE AppTranscript ---------------------------
(* Roadmap row 3.7: a session's transcript is an append-only log of entry records in the store
   (app/sync/transcript_log.{h,cpp}), synced record by record to windows (app/sync/server_sync.cpp).

   The driver's transcript (src) is published by TranscriptLog::plan/stage/settle: the positions
   whose entry differs from what the log remembers (cache, or the store when it remembers nothing)
   are written, positions past the new end are erased, and nothing else. The store's history is
   the log of those transactions. Each window applies them in order from its applied position; a
   view that hides an entry turns its put into an erase (transcript_entry_visible); a window whose
   position is older than the history floor gets a snapshot of the store, projected for its view.

   The arithmetic is the code's: positions 1..Cap (the keys "<sid>/<16 hex>" sort as they do), the
   sealed count is Len(src), and a shorter transcript erases Len(src)+1..Len(cached). Cap is 3;
   Views are "full" and "hide" (HideBus and FoldPeers judge each record alike).

   Invariants:
     StoreHoldsPublished  the store holds exactly the last published transcript, erasures included
     CacheTruth           the log's memory, when it has one, is what the store holds
     MinimalWrites        a publish writes exactly the positions whose entry changed: one line
                          added is one entry record, never the history
     Converged            a connected window that has applied every transaction holds the store's
                          transcript as its view shows it
   Reversed witnesses (witnesses/WAppTranscript*.cfg), each refused by the invariant named:
     noerase     a shorter transcript is not erased past its end         StoreHoldsPublished
     skiphidden  a hidden put is dropped instead of sent as an erase      Converged
     stalecache  a failed commit leaves the planned state in memory       CacheTruth
     rewriteall  every position is written again on each publish         MinimalWrites *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Cap, Vals, Hidden, MaxTx, Views, Bug

None == "-"
Pos == 1..Cap
Empty == [i \in Pos |-> None]
\* The log remembering nothing (a function, so TLC compares it with the store's like any other).
NoMemory == [i \in Pos |-> "?"]

VARIABLES src, pub, store, cache, log, floor, win, lastWrites, prevStore

vars == <<src, pub, store, cache, log, floor, win, lastWrites, prevStore>>

Want(s, i) == IF i <= Len(s) THEN s[i] ELSE None
StoreOf(s) == [i \in Pos |-> Want(s, i)]
Seen(view, v) == IF view = "hide" /\ v \in Hidden THEN None ELSE v
Project(view, st) == [i \in Pos |-> Seen(view, st[i])]

\* What the log compares with: its memory, or the store read back when it has none.
Base == IF cache = NoMemory THEN store ELSE cache

\* The positions TranscriptLog::plan writes against base c.
Writes(c) ==
    IF Bug = "rewriteall" THEN {i \in Pos : i <= Len(src) \/ Want(src, i) # c[i]}
    ELSE IF Bug = "noerase" THEN {i \in Pos : i <= Len(src) /\ Want(src, i) # c[i]}
    ELSE {i \in Pos : Want(src, i) # c[i]}

\* A window applying one written position: an erase, a put, or (hidden from its view) an erase.
Apply(view, v, old) ==
    IF v = None THEN None
    ELSE IF view = "hide" /\ v \in Hidden THEN (IF Bug = "skiphidden" THEN old ELSE None)
    ELSE v

TypeOK ==
    /\ Len(src) <= Cap
    /\ store \in [Pos -> Vals \cup {None}]
    /\ cache = NoMemory \/ cache \in [Pos -> Vals \cup {None}]
    /\ floor \in 0..Len(log)
    /\ \A w \in Views : win[w].applied \in 0..Len(log) /\ win[w].rec \in [Pos -> Vals \cup {None}]

Init ==
    /\ src = <<>>
    /\ pub = <<>>
    /\ store = Empty
    /\ cache = NoMemory
    /\ log = <<>>
    /\ floor = 0
    /\ win = [w \in Views |-> [applied |-> 0, rec |-> Empty, up |-> TRUE]]
    /\ lastWrites = {}
    /\ prevStore = Empty

AddLine(v) ==
    /\ Len(src) < Cap
    /\ src' = Append(src, v)
    /\ UNCHANGED <<pub, store, cache, log, floor, win, lastWrites, prevStore>>

\* A redaction finishing an earlier entry, or a notice put in before it, changes a position.
Edit(i, v) ==
    /\ i <= Len(src)
    /\ src[i] # v
    /\ src' = [src EXCEPT ![i] = v]
    /\ UNCHANGED <<pub, store, cache, log, floor, win, lastWrites, prevStore>>

\* A rolled-back turn makes the transcript shorter.
Shrink(n) ==
    /\ n < Len(src)
    /\ src' = SubSeq(src, 1, n)
    /\ UNCHANGED <<pub, store, cache, log, floor, win, lastWrites, prevStore>>

Publish ==
    LET W == Writes(Base) IN
    /\ W # {}
    /\ Len(log) < MaxTx
    /\ store' = [i \in Pos |-> IF i \in W THEN Want(src, i) ELSE store[i]]
    /\ cache' = store'
    /\ pub' = src
    /\ log' = Append(log, [i \in W |-> Want(src, i)])
    /\ lastWrites' = W
    /\ prevStore' = store
    /\ UNCHANGED <<src, floor, win>>

\* The commit fails (a full disk, a payload over the journal's limit): the store is unchanged and
\* TranscriptLog::settle forgets the session, so the next publish reads the store again.
PublishFails ==
    LET W == Writes(Base) IN
    /\ W # {}
    /\ cache' = IF Bug = "stalecache" THEN [i \in Pos |-> IF i \in W THEN Want(src, i) ELSE Base[i]]
                ELSE NoMemory
    /\ UNCHANGED <<src, pub, store, log, floor, win, lastWrites, prevStore>>

\* Another writer of the store, or a reopened one: the log's memory no longer matches the head.
Forget ==
    /\ cache # NoMemory
    /\ cache' = NoMemory
    /\ UNCHANGED <<src, pub, store, log, floor, win, lastWrites, prevStore>>

Deliver(w) ==
    /\ win[w].up
    /\ win[w].applied >= floor
    /\ win[w].applied < Len(log)
    /\ LET tx == log[win[w].applied + 1] IN
       win' = [win EXCEPT ![w] = [applied |-> @.applied + 1, up |-> TRUE,
                                  rec |-> [i \in Pos |-> IF i \in DOMAIN tx THEN Apply(w, tx[i], @.rec[i])
                                                         ELSE @.rec[i]]]]
    /\ UNCHANGED <<src, pub, store, cache, log, floor, lastWrites, prevStore>>

\* The history no longer reaches the window's position: a snapshot of the store, for its view.
Snapshot(w) ==
    /\ win[w].up
    /\ win[w].applied < floor
    /\ win' = [win EXCEPT ![w] = [applied |-> Len(log), up |-> TRUE, rec |-> Project(w, store)]]
    /\ UNCHANGED <<src, pub, store, cache, log, floor, lastWrites, prevStore>>

Drop(w) ==
    /\ win[w].up
    /\ win' = [win EXCEPT ![w].up = FALSE]
    /\ UNCHANGED <<src, pub, store, cache, log, floor, lastWrites, prevStore>>

\* Back from its position (ServerSync::handle_hello): Deliver or Snapshot carry on from there.
Reconnect(w) ==
    /\ ~win[w].up
    /\ win' = [win EXCEPT ![w].up = TRUE]
    /\ UNCHANGED <<src, pub, store, cache, log, floor, lastWrites, prevStore>>

Compact ==
    /\ floor < Len(log)
    /\ floor' = Len(log)
    /\ UNCHANGED <<src, pub, store, cache, log, win, lastWrites, prevStore>>

Next ==
    \/ \E v \in Vals : AddLine(v)
    \/ \E i \in Pos, v \in Vals : Edit(i, v)
    \/ \E n \in 0..Cap : Shrink(n)
    \/ Publish
    \/ PublishFails
    \/ Forget
    \/ Compact
    \/ \E w \in Views : Deliver(w) \/ Snapshot(w) \/ Drop(w) \/ Reconnect(w)

Spec == Init /\ [][Next]_vars

StoreHoldsPublished == store = StoreOf(pub)

CacheTruth == cache # NoMemory => cache = store

MinimalWrites == lastWrites = {i \in Pos : prevStore[i] # store[i]}

Converged ==
    \A w \in Views : (win[w].up /\ win[w].applied = Len(log)) => win[w].rec = Project(w, store)
=============================================================================
