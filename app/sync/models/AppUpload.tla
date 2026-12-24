------------------------------ MODULE AppUpload ------------------------------
(* A file the window sends the server (an attachment): app/sync/window_sync.cpp send_upload, flush_uploads_unlocked,
   handle_upload_answer, on_link_reconnected; app/sync/server_sync.cpp handle_upload_chunk, place_upload,
   refuse_upload, clear_link_buffers_unlocked; with the engine's receiver (app/engine/attachment_engine.cpp) as the
   one who answers a whole upload: at once with a refusal, or later, from an async job, placed or refused.

   One link at a time, FIFO each way (sync.blob). Each upload is Chunks chunks; the window sends one, and the next
   only when the server has answered it ("more"). A link may end (bounded by MaxDrops): the window's uploads not
   answered have failed ("lost"), the server forgets what was arriving and what it owed, and both channels are
   emptied; a job still running then ends with nothing sent. Or the window itself is replaced (Restart, bounded with
   the drops): the new one counts its uploads from the first id again, while an old window's job may still run. So
   the server gives each whole upload a ticket never given twice, and a job answers by its ticket.

   Properties:
     StopAndWait   at most one chunk of an upload is unanswered: in the channel, or its "more" on the way back;
     AnswerOwed    an upload in flight always has its answer on the way: its chunk unread, the receiver's job
                   owed, or the answer in the channel toward the window (nothing waits for ever);
     OneAnswer     the window takes at most one final answer per upload;
     PlacedIsWhole the window is told "placed" only for an upload the receiver got whole;
     AwaitedHasJob an upload the server owes an answer has its own job (by ticket);
     OwnAnswer     a job answers the upload it was started for, never a later window's of the same id.

   Bug selects a broken variant the witnesses must refuse:
     "no_wait"         the window sends the next chunk before the last is answered (StopAndWait);
     "silent_refusal"  refuse_upload forgets the upload but sends nothing (AnswerOwed);
     "by_id"           a job answers whatever upload has its id now (OwnAnswer). *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS Ids, Chunks, MaxDrops, Bug

VARIABLES win, acked, inflight, toServer, toWindow, arriving, awaited, jobs, whole, finals, drops, ticket, crossed

vars == <<win, acked, inflight, toServer, toWindow, arriving, awaited, jobs, whole, finals, drops, ticket, crossed>>

WinStates == {"none", "sending", "placed", "refused", "lost"}
Kinds == {"more", "placed", "refused"}
Outcomes == {"ok", "no"}

TypeOK ==
    /\ win \in [Ids -> WinStates]
    /\ acked \in [Ids -> 0..Chunks]
    /\ inflight \in [Ids -> 0..Chunks]
    /\ toServer \in Seq([id: Ids, k: 0..(Chunks - 1)])
    /\ toWindow \in Seq([id: Ids, kind: Kinds, got: 0..Chunks])
    /\ arriving \in [Ids -> 0..Chunks]
    /\ awaited \subseteq [id: Ids, t: Nat]
    /\ jobs \subseteq [id: Ids, t: Nat, outcome: Outcomes]
    /\ whole \subseteq Ids
    /\ finals \in [Ids -> 0..2]
    /\ drops \in 0..MaxDrops
    /\ ticket \in Nat
    /\ crossed \in BOOLEAN

Init ==
    /\ win = [i \in Ids |-> "none"]
    /\ acked = [i \in Ids |-> 0]
    /\ inflight = [i \in Ids |-> 0]
    /\ toServer = <<>>
    /\ toWindow = <<>>
    /\ arriving = [i \in Ids |-> 0]
    /\ awaited = {}
    /\ jobs = {}
    /\ whole = {}
    /\ finals = [i \in Ids |-> 0]
    /\ drops = 0
    /\ ticket = 0
    /\ crossed = FALSE

AwaitedIds == {a.id : a \in awaited}

\* WindowSync::send_upload, then flush_uploads_unlocked: the next chunk, once the last is answered.
WinStart(i) ==
    /\ win[i] = "none"
    /\ win' = [win EXCEPT ![i] = "sending"]
    /\ UNCHANGED <<acked, inflight, toServer, toWindow, arriving, awaited, jobs, whole, finals, drops, ticket, crossed>>

WinSend(i) ==
    /\ win[i] = "sending"
    /\ acked[i] + inflight[i] < Chunks
    /\ (inflight[i] = 0 \/ Bug = "no_wait")
    /\ toServer' = Append(toServer, [id |-> i, k |-> acked[i] + inflight[i]])
    /\ inflight' = [inflight EXCEPT ![i] = @ + 1]
    /\ UNCHANGED <<win, acked, toWindow, arriving, awaited, jobs, whole, finals, drops, ticket, crossed>>

Answer(i, kind, got) == Append(toWindow, [id |-> i, kind |-> kind, got |-> got])

\* ServerSync::handle_upload_chunk, with the receiver's choice on the last chunk.
ServerRead ==
    /\ toServer /= <<>>
    /\ LET c == Head(toServer) IN
       /\ toServer' = Tail(toServer)
       /\ UNCHANGED <<win, acked, inflight, finals, drops, crossed>>
       /\ IF c.id \in AwaitedIds
          THEN UNCHANGED <<toWindow, arriving, awaited, jobs, whole, ticket>>   \* one answer per id: the receiver's
          ELSE IF c.k /= arriving[c.id]
          THEN /\ toWindow' = Answer(c.id, "refused", 0)                \* out of order: malformed
               /\ arriving' = [arriving EXCEPT ![c.id] = 0]
               /\ UNCHANGED <<awaited, jobs, whole, ticket>>
          ELSE IF c.k + 1 < Chunks
          THEN /\ arriving' = [arriving EXCEPT ![c.id] = c.k + 1]
               /\ toWindow' = Answer(c.id, "more", c.k + 1)
               /\ UNCHANGED <<awaited, jobs, whole, ticket>>
          ELSE /\ arriving' = [arriving EXCEPT ![c.id] = 0]
               /\ whole' = whole \cup {c.id}
               /\ ticket' = ticket + 1
               /\ \/ \* the receiver refuses at once
                     /\ toWindow' = Answer(c.id, "refused", 0)
                     /\ UNCHANGED <<awaited, jobs>>
                  \/ \* the receiver starts a job and answers later
                     /\ \E o \in Outcomes : jobs' = jobs \cup {[id |-> c.id, t |-> ticket + 1, outcome |-> o]}
                     /\ awaited' = awaited \cup {[id |-> c.id, t |-> ticket + 1]}
                     /\ UNCHANGED toWindow

\* A job ends on the engine's loop: place_upload or refuse_upload; nothing for an upload no answer is owed.
JobEnd(j) ==
    /\ j \in jobs
    /\ jobs' = jobs \ {j}
    /\ UNCHANGED <<win, acked, inflight, toServer, arriving, whole, finals, drops, ticket>>
    /\ LET owed == {a \in awaited : a.id = j.id /\ (a.t = j.t \/ Bug = "by_id")} IN
       IF owed /= {}
       THEN /\ awaited' = awaited \ owed
            /\ crossed' = (crossed \/ \E a \in owed : a.t /= j.t)
            /\ toWindow' = IF j.outcome = "ok" THEN Answer(j.id, "placed", 0)
                           ELSE IF Bug = "silent_refusal" THEN toWindow
                           ELSE Answer(j.id, "refused", 0)
       ELSE UNCHANGED <<awaited, toWindow, crossed>>

\* WindowSync::handle_upload_answer: "more" lets the next chunk go; placed or refused ends the upload.
WinRead ==
    /\ toWindow /= <<>>
    /\ LET a == Head(toWindow) IN
       /\ toWindow' = Tail(toWindow)
       /\ UNCHANGED <<toServer, arriving, awaited, jobs, whole, drops, ticket, crossed>>
       /\ IF win[a.id] /= "sending" \/ inflight[a.id] = 0
          THEN UNCHANGED <<win, acked, inflight, finals>>
          ELSE IF a.kind = "more"
          THEN IF a.got = acked[a.id] + 1 /\ a.got < Chunks
               THEN /\ acked' = [acked EXCEPT ![a.id] = a.got]
                    /\ inflight' = [inflight EXCEPT ![a.id] = @ - 1]
                    /\ UNCHANGED <<win, finals>>
               ELSE /\ win' = [win EXCEPT ![a.id] = "refused"]
                    /\ inflight' = [inflight EXCEPT ![a.id] = 0]
                    /\ finals' = [finals EXCEPT ![a.id] = @ + 1]
                    /\ UNCHANGED acked
          ELSE /\ win' = [win EXCEPT ![a.id] = a.kind]
               /\ inflight' = [inflight EXCEPT ![a.id] = 0]
               /\ finals' = [finals EXCEPT ![a.id] = @ + 1]
               /\ UNCHANGED acked

\* The link ends: WindowSync::on_link_reconnected and ServerSync::clear_link_buffers_unlocked.
Drop ==
    /\ drops < MaxDrops
    /\ drops' = drops + 1
    /\ win' = [i \in Ids |-> IF win[i] = "sending" THEN "lost" ELSE win[i]]
    /\ finals' = [i \in Ids |-> IF win[i] = "sending" THEN finals[i] + 1 ELSE finals[i]]
    /\ inflight' = [i \in Ids |-> 0]
    /\ toServer' = <<>>
    /\ toWindow' = <<>>
    /\ arriving' = [i \in Ids |-> 0]
    /\ awaited' = {}
    /\ UNCHANGED <<acked, jobs, whole, ticket, crossed>>

\* The window is replaced by a new one on a new link (its ids start again); the old one's jobs still run.
Restart ==
    /\ drops < MaxDrops
    /\ drops' = drops + 1
    /\ win' = [i \in Ids |-> "none"]
    /\ acked' = [i \in Ids |-> 0]
    /\ inflight' = [i \in Ids |-> 0]
    /\ finals' = [i \in Ids |-> 0]
    /\ whole' = {}
    /\ toServer' = <<>>
    /\ toWindow' = <<>>
    /\ arriving' = [i \in Ids |-> 0]
    /\ awaited' = {}
    /\ UNCHANGED <<jobs, ticket, crossed>>

Next ==
    \/ \E i \in Ids : WinStart(i) \/ WinSend(i)
    \/ ServerRead
    \/ \E j \in jobs : JobEnd(j)
    \/ WinRead
    \/ Drop
    \/ Restart

\* The bounded behaviours end (every upload answered or lost): checked with -deadlock.
Spec == Init /\ [][Next]_vars

ChunksOf(i) == Cardinality({k \in 1..Len(toServer) : toServer[k].id = i})
MoresOf(i) == Cardinality({k \in 1..Len(toWindow) : toWindow[k].id = i /\ toWindow[k].kind = "more"})

StopAndWait == \A i \in Ids : inflight[i] <= 1 /\ ChunksOf(i) + MoresOf(i) <= 1

AnswerOwed ==
    \A i \in Ids :
        (win[i] = "sending" /\ inflight[i] > 0) =>
            \/ ChunksOf(i) > 0
            \/ i \in AwaitedIds
            \/ \E k \in 1..Len(toWindow) : toWindow[k].id = i

OneAnswer == \A i \in Ids : finals[i] <= 1

PlacedIsWhole == \A i \in Ids : win[i] = "placed" => i \in whole

AwaitedHasJob == \A a \in awaited : \E j \in jobs : j.id = a.id /\ j.t = a.t

OwnAnswer == ~crossed

=============================================================================
