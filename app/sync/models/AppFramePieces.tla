--------------------------- MODULE AppFramePieces ---------------------------
(* One channel of app/sync/frame_pieces.h: sync frames over a link that takes a write whole or not at all, and never
   one past its queue. Frames are numbered 1..N; frame f is Size(f) pieces, of which the third kind is longer than the
   link's queue. The state is one record, and each step a function of it, so that the trace walk
   (AppFramePiecesTrace.tla) judges the real object by the same functions:
     next  the frame its sender offers next (a refused one is offered again)
     room  what the link's queue has room for, in pieces
     out   the pieces the link has taken, in order, as <<frame, piece>>
     rest  <<>>, or <<f, p>>: frame f was accepted and is kept from piece p on
   A new link begins empty, and what was kept for the old one is dropped (clear).

   Invariant:
     Stream  what the link has taken is whole frames in order, the last one perhaps unfinished, and then its end is kept
   Liveness:
     Done    every frame is taken, those larger than the queue too
   Reversed witnesses (witnesses/WAppFramePieces*.cfg):
     whole   a frame goes in one write, as before FramePieces             Done
     passes  a newer frame goes while the end of the last is kept         Stream
     forget  the end of a frame the link had no room for is dropped       Stream
     keeps   a new link is given the end of the old link's frame          Stream *)
EXTENDS Naturals, Sequences

CONSTANTS N, Queue, MaxLinks, Bug

Size(f) == CASE f % 3 = 1 -> 1 [] f % 3 = 2 -> 3 [] OTHER -> 2

VARIABLES s, links
vars == <<s, links>>

Min(a, b) == IF a < b THEN a ELSE b
\* Pieces of frame f from p on that the link takes with room r.
Taken(f, p, r) == LET left == Size(f) - p + 1 IN IF Bug = "whole" /\ r < left THEN 0 ELSE Min(r, left)
Put(st, f, p) ==
    LET k == Taken(f, p, st.room) IN
    [st EXCEPT !.room = @ - k,
               !.out = @ \o [i \in 1..k |-> <<f, p + i - 1>>],
               !.rest = IF p + k > Size(f) \/ Bug = "forget" THEN <<>> ELSE <<f, p + k>>]

FlushTo(st) == IF st.rest = <<>> THEN st ELSE Put(st, st.rest[1], st.rest[2])
SendTo(st) ==
    LET a == IF Bug = "passes" THEN st ELSE FlushTo(st) IN
    IF (a.rest # <<>> /\ Bug # "passes") \/ Taken(a.next, 1, a.room) = 0
    THEN a                                              \* Busy: the sender keeps the frame
    ELSE [Put(a, a.next, 1) EXCEPT !.next = a.next + 1]
DrainTo(st, n) == [st EXCEPT !.room = Min(Queue, @ + n)]
NewLinkTo(st) == [st EXCEPT !.room = Queue, !.out = <<>>, !.rest = IF Bug = "keeps" THEN @ ELSE <<>>]

Start == [next |-> 1, room |-> Queue, out |-> <<>>, rest |-> <<>>]

Init == s = Start /\ links = 0
Send == s.next <= N /\ s' = SendTo(s) /\ UNCHANGED links
Flush == s.rest # <<>> /\ s' = FlushTo(s) /\ UNCHANGED links
Drain == s.room < Queue /\ s' = DrainTo(s, 1) /\ UNCHANGED links
NewLink == links < MaxLinks /\ links' = links + 1 /\ s' = NewLinkTo(s)
Next == Send \/ Flush \/ Drain \/ NewLink \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars
Fair == Spec /\ WF_vars(Drain) /\ SF_vars(Send) /\ SF_vars(Flush)

StreamOf(st) ==
    /\ st.out # <<>> => st.out[1][2] = 1
    /\ \A i \in 1..(Len(st.out) - 1) :
          LET a == st.out[i]
              b == st.out[i + 1] IN
          b = IF a[2] < Size(a[1]) THEN <<a[1], a[2] + 1>> ELSE <<a[1] + 1, 1>>
    /\ IF st.out = <<>> THEN st.rest = <<>>
       ELSE LET z == st.out[Len(st.out)] IN
            st.rest = IF z[2] < Size(z[1]) THEN <<z[1], z[2] + 1>> ELSE <<>>
Stream == StreamOf(s)
Done == <>(s.next = N + 1 /\ s.rest = <<>>)
=============================================================================
