---------------------------- MODULE EmbedOutbox ----------------------------
(* The decision outbox of app/embed (src/outbox.h): the AI's decisions wait in a
   ring of Cap slots for the launcher to poll them. The code's arithmetic is the
   model's: two free-running counters, head (posted) and tail (polled), a record
   at slot counter % Cap, head - tail records held. Each post stamps seq (the
   previous seq + 1) and the last frame the launcher noted. Close refuses later
   posts; what is queued is still polled.

   Fault names a broken variant TLC must reject (the reversed witnesses):
     "overfill"        a post accepted with Cap records already held
     "lifo"            a poll that takes the newest record first
     "postafterclose"  a post accepted after close
     "frameback"       a noted frame that goes back
   Fault = "none" is the code. *)
EXTENDS Naturals, Sequences

CONSTANTS Cap, MaxPosts, MaxFrame, MaxPollCap, Fault

ASSUME Cap \in Nat \ {0} /\ MaxPollCap \in Nat \ {0}

VARIABLES head, tail, ring, lastSeq, frame, closed, polledSeq, polledFrame, inOrder, postedAfterClose

vars == <<head, tail, ring, lastSeq, frame, closed, polledSeq, polledFrame, inOrder, postedAfterClose>>

Rec == [seq : Nat, frame : Nat]
Min(a, b) == IF a < b THEN a ELSE b
Room == IF Fault = "overfill" THEN Cap + 1 ELSE Cap

Init ==
    /\ head = 0
    /\ tail = 0
    /\ ring = [i \in 0..(Cap - 1) |-> [seq |-> 0, frame |-> 0]]
    /\ lastSeq = 0
    /\ frame = 0
    /\ closed = FALSE
    /\ polledSeq = 0
    /\ polledFrame = 0
    /\ inOrder = TRUE
    /\ postedAfterClose = FALSE

NoteFrame(f) ==
    /\ f \in 0..MaxFrame
    /\ (f >= frame \/ Fault = "frameback")
    /\ frame' = f
    /\ UNCHANGED <<head, tail, ring, lastSeq, closed, polledSeq, polledFrame, inOrder, postedAfterClose>>

FrameRefused(f) ==
    /\ f < frame
    /\ UNCHANGED vars

Post ==
    /\ lastSeq < MaxPosts
    /\ (~closed \/ Fault = "postafterclose")
    /\ head - tail < Room
    /\ ring' = [ring EXCEPT ![head % Cap] = [seq |-> lastSeq + 1, frame |-> frame]]
    /\ head' = head + 1
    /\ lastSeq' = lastSeq + 1
    /\ postedAfterClose' = (postedAfterClose \/ closed)
    /\ UNCHANGED <<tail, frame, closed, polledSeq, polledFrame, inOrder>>

PostRefused ==
    /\ (closed \/ head - tail >= Cap)
    /\ UNCHANGED vars

\* The i-th record a poll takes (i from 0).
Taken(i) == ring[(IF Fault = "lifo" THEN head - 1 - i ELSE tail + i) % Cap]

Poll(k) ==
    LET n == Min(k, head - tail) IN
    /\ k \in 1..MaxPollCap
    /\ n > 0
    /\ inOrder' = (inOrder /\ \A i \in 0..(n - 1) :
                     /\ Taken(i).seq = polledSeq + 1 + i
                     /\ Taken(i).frame >= (IF i = 0 THEN polledFrame ELSE Taken(i - 1).frame))
    /\ polledSeq' = Taken(n - 1).seq
    /\ polledFrame' = Taken(n - 1).frame
    /\ tail' = tail + n
    /\ UNCHANGED <<head, ring, lastSeq, frame, closed, postedAfterClose>>

PollEmpty ==
    /\ head = tail
    /\ UNCHANGED vars

Close ==
    /\ closed' = TRUE
    /\ UNCHANGED <<head, tail, ring, lastSeq, frame, polledSeq, polledFrame, inOrder, postedAfterClose>>

Next ==
    \/ \E f \in 0..MaxFrame : NoteFrame(f)
    \/ Post
    \/ \E k \in 1..MaxPollCap : Poll(k)
    \/ Close

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ head \in Nat /\ tail \in Nat /\ tail <= head
    /\ ring \in [0..(Cap - 1) -> Rec]
    /\ lastSeq \in Nat /\ frame \in Nat /\ closed \in BOOLEAN
    /\ polledSeq \in Nat /\ polledFrame \in Nat /\ inOrder \in BOOLEAN

\* The ring never holds more than Cap records: no record is overwritten before it is polled.
Bounded == head - tail <= Cap

\* Polled records come out one after another from seq 1, none skipped, none twice, frames never going back.
InOrder == inOrder

\* Every record posted is polled or still held: seq counts posts, the polled seq counts polls.
NothingLost == lastSeq = head /\ (inOrder => polledSeq = tail)

\* Nothing is posted after close.
NoPostAfterClose == ~postedAfterClose
=============================================================================
