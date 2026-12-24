----------------------------- MODULE PromptImages -----------------------------
(***************************************************************************)
(* Prompts and steers that name pasted pictures (app/drivers/              *)
(* prompt_images.cpp, open_turn_internal, drain_queue_internal and         *)
(* push_pending_steers). The pictures are read off the loop, one prompt's  *)
(* at a time. What waits for them keeps its place: nothing behind it is    *)
(* sent first, nothing is sent without them, and the answer for a prompt   *)
(* that is gone, or no longer the one waited for, goes nowhere.            *)
(*                                                                         *)
(* The server can die meanwhile: what waited is in the session's record and *)
(* comes back, the steers first, and goes at the person's next prompt.     *)
(*                                                                         *)
(* Kept out: a driver's boot, holds and wakes (AppDrivers.tla), a write    *)
(* that fails, and a driver that dies or is handed over while pictures are *)
(* read (its steers go back to the queue as at any end, give_back.h).      *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxSent, Fault

VARIABLES
    n,      \* prompts and steers given so far; each is its number
    pics,   \* those that name pictures
    q,      \* the queue
    st,     \* steers accepted into the open turn and not written
    open,   \* whether a turn is open
    job,    \* whose pictures are being read, 0 when none's
    have,   \* whose pictures are read and not used yet, 0 when none's
    asked,  \* answers still to come
    out,    \* what was written to the harness, in order
    gone,   \* history: dropped by a stop
    down,   \* the server died and nobody has prompted since
    read    \* history: whose pictures an answer has given

vars == <<n, pics, q, st, open, job, have, asked, out, gone, down, read>>

Init == /\ n = 0 /\ pics = {} /\ q = <<>> /\ st = <<>> /\ open = FALSE /\ job = 0 /\ have = 0 /\ asked = {}
        /\ out = <<>> /\ gone = {} /\ read = {} /\ down = FALSE

Ready(i, h, p) == i \notin p \/ h = i \/ Fault = "unread"

\* The state after the queue's first may go: [q, st, open, job, have, asked, out].
Drain(r, p) ==
    IF r.open \/ r.q = <<>> \/ r.down THEN r
    ELSE LET f == Head(r.q) IN
         IF Ready(f, r.have, p)
         THEN [r EXCEPT !.q = Tail(@), !.open = TRUE, !.out = Append(@, f), !.have = IF @ = f THEN 0 ELSE @]
         ELSE IF r.job = f THEN r
         ELSE [r EXCEPT !.job = f, !.have = 0, !.asked = @ \cup {f}]

\* Every steer that may go goes, up to the first whose pictures are not read.
RECURSIVE Push(_, _)
Push(r, p) ==
    IF ~r.open \/ r.st = <<>> THEN r
    ELSE LET f == Head(r.st) IN
         IF Ready(f, r.have, p)
         THEN Push([r EXCEPT !.st = Tail(@), !.out = Append(@, f), !.have = IF @ = f THEN 0 ELSE @], p)
         ELSE LET w == IF r.job = f THEN r ELSE [r EXCEPT !.job = f, !.have = 0, !.asked = @ \cup {f}] IN
              IF Fault = "overtakes" /\ Len(r.st) > 1
              THEN [w EXCEPT !.st = <<f>>, !.out = @ \o Tail(r.st)] ELSE w

Now == [q |-> q, st |-> st, open |-> open, job |-> job, have |-> have, asked |-> asked, out |-> out, down |-> down]
Become(r) == /\ q' = r.q /\ st' = r.st /\ open' = r.open /\ job' = r.job /\ have' = r.have /\ asked' = r.asked
             /\ out' = r.out /\ down' = r.down

Submit(pic) ==
    /\ n < MaxSent /\ n' = n + 1 /\ pics' = (IF pic THEN pics \cup {n + 1} ELSE pics) /\ UNCHANGED <<gone, read>>
    /\ Become(Drain([Now EXCEPT !.q = Append(@, n + 1), !.down = FALSE], pics'))

Steer(pic) ==
    /\ open /\ n < MaxSent /\ n' = n + 1 /\ pics' = (IF pic THEN pics \cup {n + 1} ELSE pics) /\ UNCHANGED <<gone, read>>
    /\ Become(Push([Now EXCEPT !.st = Append(@, n + 1)], pics'))

\* The pictures of a are read. Only the one waited for counts.
Answer(a) ==
    /\ a \in asked /\ read' = read \cup {a} /\ UNCHANGED <<n, pics, gone>>
    /\ LET r == [Now EXCEPT !.asked = @ \ {a}] IN
       Become(IF job = a \/ Fault = "anyanswer"
              THEN LET g == [r EXCEPT !.job = 0, !.have = IF Fault = "anyanswer" /\ job # 0 THEN job ELSE a] IN
                   IF open THEN Push(g, pics) ELSE Drain(g, pics)
              ELSE r)

\* The turn ends: steers not written go back to the front of the queue, in their order.
Ends ==
    /\ open /\ UNCHANGED <<n, pics, gone, read>>
    /\ Become(Drain([Now EXCEPT !.open = FALSE, !.q = st \o @, !.st = <<>>], pics))

\* The person's stop between turns drops what they had queued.
Stop ==
    /\ ~open /\ ~down /\ q # <<>> /\ UNCHANGED <<n, pics, read>>
    /\ gone' = gone \cup {q[i] : i \in 1..Len(q)}
    /\ Become([Now EXCEPT !.q = <<>>, !.job = 0, !.have = 0])  \* and what was read or being read for them

\* The server dies, and its successor reads the record: a prompt out of the queue is written once at most.
Crash ==
    /\ ~down /\ UNCHANGED <<n, pics, gone, read>>
    /\ LET kept == IF Fault = "forgets" THEN <<>> ELSE st IN
       Become([Now EXCEPT !.q = kept \o @, !.st = <<>>, !.open = FALSE, !.job = 0, !.have = 0, !.asked = {}, !.down = TRUE])

Next == (\E pic \in BOOLEAN : Submit(pic) \/ Steer(pic)) \/ (\E a \in asked : Answer(a)) \/ Ends \/ Stop \/ Crash

Spec == Init /\ [][Next]_vars

TypeOK == n \in 0..MaxSent /\ job \in 0..n /\ have \in 0..n /\ asked \subseteq 1..n

Placed(i) == (\E k \in 1..Len(q) : q[k] = i) \/ (\E k \in 1..Len(st) : st[k] = i) \/ (\E k \in 1..Len(out) : out[k] = i)
NothingLost == \A i \in 1..n : i \in gone \/ Placed(i)
SentOnce == \A i, j \in 1..Len(out) : i # j => out[i] # out[j]
\* Steers go in their order, and so do prompts; a steer may pass a queued prompt, as it always could.
SteersInOrder == \A i, j \in 1..Len(st) : i < j => st[i] < st[j]
NoneOvertakes == \A k \in 1..Len(st) : \A i \in 1..Len(out) : out[i] < st[k]
\* What is written with pictures had them read first.
NeverUnread == \A i \in 1..Len(out) : out[i] \in pics => out[i] \in read
\* Whatever is waited for is being read: nothing waits for good.
SomeoneReads == /\ (~open /\ ~down /\ q # <<>>) => job = Head(q) /\ job \in asked
                /\ (open /\ st # <<>>) => job = Head(st) /\ job \in asked
=============================================================================
