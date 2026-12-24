---------------------- MODULE AppTranscriptGrowthTrace ----------------------
(* Trace validation for AppTranscriptGrowth.tla over one run of the real objects
   (app/sync/tests/transcript_growth_walk.cpp): publish_session_projection with a TranscriptLog, an A2 Store
   on MemFs, and two ServerSync/WindowSync pairs, one window Full and one FoldPeers. Each record is read off
   the code after its step: the driver's growing reply (text, peer), the store's growth pieces in order
   (pieces), the text the reader assembles from the store (store) and from each window (win), the bytes of
   growth the step put (put) and the piece it put (at), and whether each link is up.

   Checked at every record, as the model's invariants on the real state (pub: the last published reply, kept
   here). Text is at most 4 long, so pieces are at most 4. *)
EXTENDS Sequences, Integers, TLC, AppTranscriptGrowthTraceData

VARIABLES cursor, pub, stepValid

vars == <<cursor, pub, stepValid>>

RECURSIVE Join(_)
Join(p) == IF p = <<>> THEN <<>> ELSE Head(p) \o Join(Tail(p))
Prefix(a, b) == Len(a) <= Len(b) /\ SubSeq(b, 1, Len(a)) = a
Shown(view, p) == IF view = "fold" /\ p.peer THEN <<>> ELSE p.text
Now(r) == [text |-> r.text, peer |-> r.peer /\ r.text # <<>>]

Ops == {"start", "grow", "replace", "publish", "failpublish", "drop", "reconnect", "compact", "forget", "sync"}

Valid(prev, r, before, p) ==
    /\ r.op \in Ops
    /\ Len(r.text) <= 4
    /\ r.store = p.text                                     \* StoreReads
    /\ Join(r.pieces) = p.text                              \* NoStray: the store holds no piece more
    /\ (r.op # "publish") => r.pieces = prev.pieces /\ r.put = 0
    /\ (r.op = "publish") =>
           IF before.text # <<>> /\ before.peer = p.peer /\ Prefix(before.text, p.text)
           THEN /\ r.put = Len(p.text) - Len(before.text)   \* OnlyNew
                /\ Len(r.pieces) = Len(prev.pieces) + (IF r.put = 0 THEN 0 ELSE 1)
           ELSE r.put = Len(p.text) /\ Len(r.pieces) = (IF p.text = <<>> THEN 0 ELSE 1)
    /\ (r.op \in {"sync", "reconnect"}) => \A w \in {"full", "fold"} : r.up[w] => r.win[w] = Shown(w, p)

PubAfter(r, p) == IF r.op = "publish" THEN Now(r) ELSE p

Init ==
    /\ cursor = 1
    /\ pub = [text |-> <<>>, peer |-> FALSE]
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].pieces = <<>> /\ Trace[1].store = <<>>)

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ pub' = PubAfter(Trace[cursor'], pub)
         /\ stepValid' = (stepValid /\ Valid(Trace[cursor], Trace[cursor'], pub, PubAfter(Trace[cursor'], pub)))
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches == stepValid
=============================================================================
