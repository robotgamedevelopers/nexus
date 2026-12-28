------------------------------ MODULE EngineSeatCloser ------------------------------
\* The closing lane of one AI (app/engine/seat_closer.h, row 1.3): the descriptors the AI had a hand in wait in line and
\* are closed one at a time by a thread that lives while there are any. The endpoint (SeatEndpointManager) hands over what
\* the AI passed only when passed() is 0, up to MaxPassed at once (one message), and what is the server's own end of a
\* connection at any time. A close may wait for as long as the AI chose, so nothing is fair about its end.
\*
\*   Hand(k, n)     the loop puts n descriptors of kind k in the line
\*   Start          the loop starts the thread when none runs and there is work; TRUE or refused by the system
\*   Take, Finish   the thread takes the oldest and closes it, however long that takes
\*   End            the thread finds the line empty, under the lock, and ends
\*
\* Fault (reversed witnesses, each refused):
\*   "taken_uncounted"  a descriptor counts only while it waits in the line, not while its close does: the loop then reads
\*                      from the AI again, and more may wait than one message brings (Bounded)
\*   "no_retry"         a thread the system refused is started again only by the next Hand: the line may never move
\*   "end_unlocked"     the thread decides that it is done, and says so later: what was handed over between is forgotten
EXTENDS Naturals, Sequences

CONSTANTS MaxHanded, MaxPassed, Fault

VARIABLES line,     \* the kinds waiting, oldest first
          cur,      \* the kind being closed, or "none"
          running,  \* the thread is there
          leaving,  \* "end_unlocked" only: it has decided to end
          passed, own,  \* what the lane counts of each kind
          handed,   \* ghost: descriptors handed over in all
          closed,   \* ghost: descriptors closed
          retry     \* ghost: whether the loop would start a thread now

vars == <<line, cur, running, leaving, passed, own, handed, closed, retry>>
Kinds == {"passed", "own"}

Count(k) == Len(SelectSeq(line, LAMBDA x : x = k)) + (IF cur = k THEN 1 ELSE 0)

Init == /\ line = <<>> /\ cur = "none" /\ running = FALSE /\ leaving = FALSE
        /\ passed = 0 /\ own = 0 /\ handed = 0 /\ closed = 0 /\ retry = FALSE

Hand(k, n) ==
    /\ n > 0 /\ handed + n <= MaxHanded
    /\ k = "passed" => passed = 0 /\ n <= MaxPassed
    /\ line' = line \o [i \in 1..n |-> k]
    /\ passed' = IF k = "passed" THEN passed + n ELSE passed
    /\ own' = IF k = "own" THEN own + n ELSE own
    /\ handed' = handed + n /\ retry' = TRUE
    /\ UNCHANGED <<cur, running, leaving, closed>>

Start(ok) ==
    /\ ~running /\ Len(line) > 0 /\ (retry \/ Fault # "no_retry")
    /\ running' = ok /\ retry' = FALSE
    /\ UNCHANGED <<line, cur, leaving, passed, own, handed, closed>>

Less(k) == /\ passed' = IF k = "passed" THEN passed - 1 ELSE passed
           /\ own' = IF k = "own" THEN own - 1 ELSE own

Take ==
    /\ running /\ ~leaving /\ cur = "none" /\ Len(line) > 0
    /\ cur' = Head(line) /\ line' = Tail(line)
    /\ IF Fault = "taken_uncounted" THEN Less(Head(line)) ELSE UNCHANGED <<passed, own>>
    /\ UNCHANGED <<running, leaving, handed, closed, retry>>

Finish ==
    /\ cur # "none"
    /\ cur' = "none" /\ closed' = closed + 1
    /\ IF Fault = "taken_uncounted" THEN UNCHANGED <<passed, own>> ELSE Less(cur)
    /\ UNCHANGED <<line, running, leaving, handed, retry>>

End ==
    /\ running /\ cur = "none"
    /\ IF Fault = "end_unlocked"
       THEN \/ ~leaving /\ Len(line) = 0 /\ leaving' = TRUE /\ UNCHANGED <<running, line, passed, own>>
            \/ leaving /\ leaving' = FALSE /\ running' = FALSE /\ line' = <<>> /\ passed' = 0 /\ own' = 0
       ELSE Len(line) = 0 /\ running' = FALSE /\ UNCHANGED <<line, leaving, passed, own>>
    /\ UNCHANGED <<cur, handed, closed, retry>>

Next == \/ \E k \in Kinds, n \in 1..MaxHanded : Hand(k, n)
        \/ \E ok \in BOOLEAN : Start(ok)
        \/ Take \/ Finish \/ End

Spec == Init /\ [][Next]_vars
\* Every close ends, and the system does not refuse a thread for ever: then everything handed over is closed.
LiveSpec == Spec /\ WF_vars(Take) /\ WF_vars(Finish) /\ WF_vars(End) /\ SF_vars(Start(TRUE))

TypeOK == /\ line \in Seq(Kinds) /\ cur \in Kinds \cup {"none"} /\ running \in BOOLEAN
          /\ passed \in Nat /\ own \in Nat
\* What the lane says is what it has: waiting, or being closed.
CountsAll == passed = Count("passed") /\ own = Count("own")
\* Nothing is lost: each descriptor handed over is closed, being closed or waiting.
NothingLost == handed = closed + Len(line) + (IF cur = "none" THEN 0 ELSE 1)
\* What an AI passed and is not closed yet is never more than one message brings.
Bounded == Count("passed") <= MaxPassed
\* Only a thread closes.
OnlyTheLane == cur # "none" => running

AllClosed == [](handed > closed => <>(handed = closed))
=====================================================================================
