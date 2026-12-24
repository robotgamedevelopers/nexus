------------------------- MODULE AppTranscriptTrace -------------------------
(* Trace validation for AppTranscript.tla over one run of the real objects
   (app/sync/tests/transcript_walk.cpp): publish_session_projection with a TranscriptLog, an A2
   Store on MemFs, and two ServerSync/WindowSync pairs on in-memory channels, one window Full and
   one HideBus. Each record is read off the code after its step: the driver's transcript (src),
   the store's entry records by position (store), the positions the step's transaction wrote
   (writes), and each window's replica by position (win) and whether its link is up.

   Positions run 1..4 (the model's arithmetic at capacity 4). "a" is a line every view shows,
   "h" another AI's prompt, which HideBus hides; "-" is no record.

   Checked at every record, as AppTranscript's invariants on the real state:
     StoreHoldsPublished  the store holds the last published transcript (pub, kept here)
     MinimalWrites        a publish writes exactly the positions that changed; a failed one none
     Converged            after the windows are pumped quiet, each window up holds the store's
                          transcript as its view shows it *)
EXTENDS Sequences, Integers, FiniteSets, TLC, AppTranscriptTraceData

VARIABLES cursor, pub, stepValid

vars == <<cursor, pub, stepValid>>

Cap == 4
Pos == 1..Cap
Want(s, i) == IF i <= Len(s) THEN s[i] ELSE "-"
StoreOf(s) == [i \in Pos |-> Want(s, i)]
Seen(view, v) == IF view = "hide" /\ v = "h" THEN "-" ELSE v
Project(view, st) == [i \in Pos |-> Seen(view, st[i])]
Changed(a, b) == {i \in Pos : a[i] # b[i]}

Ops == {"start", "append", "edit", "shrink", "publish", "failpublish", "drop", "reconnect", "compact", "sync"}

Valid(prev, r, p) ==
    /\ r.op \in Ops
    /\ Len(r.src) <= Cap
    /\ r.store = StoreOf(p)
    /\ (r.op = "publish") => r.writes = Changed(prev.store, r.store)
    /\ (r.op # "publish") => r.writes = {}
    /\ (r.op = "failpublish") => r.store = prev.store
    /\ (r.op \in {"sync", "reconnect"}) =>
           \A w \in {"full", "hide"} : r.up[w] => r.win[w] = Project(w, r.store)

PubAfter(r, p) == IF r.op = "publish" THEN r.src ELSE p

Init ==
    /\ cursor = 1
    /\ pub = <<>>
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].src = <<>> /\ Trace[1].store = StoreOf(<<>>))

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ pub' = PubAfter(Trace[cursor'], pub)
         /\ stepValid' = (stepValid /\ Valid(Trace[cursor], Trace[cursor'], PubAfter(Trace[cursor'], pub)))
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches == stepValid
=============================================================================
