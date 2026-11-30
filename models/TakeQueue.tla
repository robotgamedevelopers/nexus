------------------------------ MODULE TakeQueue ------------------------------
(***************************************************************************)
(* An empty Enter while the AI works with prompts queued (Glenn,           *)
(* 2026-11-30: "stop what you are doing and read any queued up prompts     *)
(* that you aren't reading yet"): the window's TakeQueue action            *)
(* (src/sync/actions.h), decided by the server policy's take_queue         *)
(* (policy/rules/server.star) and carried out by the supervisor            *)
(* (src/server/supervisor.h Supervisor::takeQueue, take). This is the      *)
(* supervisor's queue and turn, with the prompts by id, so that order and  *)
(* exactly-once are stated over the prompts themselves.                    *)
(*                                                                         *)
(* The person sends prompts (they wait, each its own turn) and queues      *)
(* them for later (the queue: one per turn, oldest first, taken only when  *)
(* no turn is open and nothing waits). Command-Escape stops the open turn. *)
(* The empty Enter, with a turn open and something queued, stops that turn *)
(* as Command-Escape does (no second stop while one is out) and marks the *)
(* next take joined: at the turn's end the whole queue leaves together as *)
(* one prompt, the next turn's. Without a turn open, or with nothing       *)
(* queued, it changes nothing, and nothing is kept for later. The driver   *)
(* answers a turn with its done (a stop's or its own), or exits, and the   *)
(* open turn is then cut, never written again; a new driver says hello     *)
(* before it is written the next waiting prompt.                           *)
(*                                                                         *)
(* The supervisor's text limit (Config::maxEntryBytes), past which a joined *)
(* take leaves the rest for the next joined take, is not modelled: the     *)
(* queue's own byte limit keeps a whole queue within it but for its joins. *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   drop    the empty Enter stops the turn and discards the queue          *)
(*   nostop  it writes the joined prompt as a turn at once, not waiting for *)
(*           the stopped turn's done                                        *)
(*   single  the take after it takes one prompt, as before, not the queue   *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS Prompts,      \* how many prompts the person writes, each sent or queued, ids 1..Prompts
          MaxExits,     \* how many times the driver exits
          Fault

ASSUME Fault \in {"none", "drop", "nostop", "single"}

VARIABLES s,        \* the supervisor: phase, open turns (each a sequence of ids), waiting, queue, join, exits
          ids,      \* ids handed out so far
          queued,   \* history: the ids queued, in the order queued
          written   \* history: every send written to a driver, each a sequence of ids, in order

vars == <<s, ids, queued, written>>

Phases == {"none", "idle", "working", "stopping"}

Init == /\ s = [phase |-> "none", turns |-> <<>>, waiting |-> <<>>, queue |-> <<>>, join |-> FALSE, exits |-> 0]
        /\ ids = 0
        /\ queued = <<>>
        /\ written = <<>>

Range(q) == {q[i] : i \in 1 .. Len(q)}
RECURSIVE Flat(_)
Flat(q) == IF q = <<>> THEN <<>> ELSE Head(q) \o Flat(Tail(q))

\* The take: with no turn open and nothing waiting, the oldest queued prompt waits, alone; after the empty Enter, the
\* whole queue waits as one prompt. The queue empty, nothing is joined later.
Take(x) ==
    LET y == IF x.turns = <<>> /\ x.waiting = <<>> /\ x.queue # <<>>
             THEN IF x.join /\ Fault # "single"
                  THEN [x EXCEPT !.waiting = <<x.queue>>, !.queue = <<>>]
                  ELSE [x EXCEPT !.waiting = <<<<Head(x.queue)>>>>, !.queue = Tail(x.queue)]
             ELSE x
    IN IF y.queue = <<>> THEN [y EXCEPT !.join = FALSE] ELSE y

\* An idle driver is written the oldest waiting prompt as the next turn.
CanWrite(x) == x.phase = "idle" /\ x.waiting # <<>>
Write(x) == [x EXCEPT !.turns = Append(@, Head(x.waiting)), !.waiting = Tail(@), !.phase = "working"]

\* What follows every event (Supervisor::advance): the take, then the write.
Adv(x) == LET y == Take(x) IN IF CanWrite(y) THEN Write(y) ELSE y
Wrote(x, y) == written' = IF CanWrite(Take(x)) THEN Append(written, Head(Take(x).waiting)) ELSE written

Step(x) == s' = Adv(x) /\ Wrote(x, Adv(x))

\* The person sends a prompt: it waits, its own turn.
Send == /\ ids < Prompts
        /\ ids' = ids + 1
        /\ Step([s EXCEPT !.waiting = Append(@, <<ids + 1>>)])
        /\ UNCHANGED queued

\* The person queues a prompt for later.
Queue == /\ ids < Prompts
         /\ ids' = ids + 1
         /\ queued' = Append(queued, ids + 1)
         /\ Step([s EXCEPT !.queue = Append(@, ids + 1)])

\* Command-Escape: the open turn stopped, once.
Stop == /\ s.phase = "working"
        /\ s' = [s EXCEPT !.phase = "stopping"]
        /\ UNCHANGED <<ids, queued, written>>

\* The empty Enter. With a turn open and something queued: the turn stopped (unless a stop is out already) and the next
\* take joined. Otherwise nothing.
TakeQueue ==
    /\ IF s.phase \in {"working", "stopping"} /\ s.queue # <<>>
       THEN CASE Fault = "drop"   -> s' = [s EXCEPT !.phase = "stopping", !.queue = <<>>] /\ UNCHANGED written
              [] Fault = "nostop" -> /\ s' = [s EXCEPT !.turns = Append(@, s.queue), !.queue = <<>>]
                                     /\ written' = Append(written, s.queue)
              [] OTHER            -> s' = [s EXCEPT !.phase = "stopping", !.join = TRUE] /\ UNCHANGED written
       ELSE UNCHANGED <<s, written>>
    /\ UNCHANGED <<ids, queued>>

\* The driver's done for the open turn: its own, or the stop's.
Done == /\ s.phase \in {"working", "stopping"}
        /\ Step([s EXCEPT !.turns = Tail(@), !.phase = "idle"])
        /\ UNCHANGED <<ids, queued>>

\* The driver exits: a turn open is cut, never written again; the next driver starts when a prompt waits.
Exit == /\ s.phase # "none" /\ s.exits < MaxExits
        /\ Step([s EXCEPT !.turns = <<>>, !.phase = "none", !.exits = @ + 1])
        /\ UNCHANGED <<ids, queued>>

\* A driver started for a waiting prompt says hello, and is written it.
Hello == /\ s.phase = "none" /\ s.waiting # <<>>
         /\ Step([s EXCEPT !.phase = "idle"])
         /\ UNCHANGED <<ids, queued>>

Next == Send \/ Queue \/ Stop \/ TakeQueue \/ Done \/ Exit \/ Hello

Spec == Init /\ [][Next]_vars /\ WF_vars(Done) /\ WF_vars(Hello)

----------------------------------------------------------------------------
\* ---- properties ----

TypeOK == /\ s.phase \in Phases
          /\ s.join \in BOOLEAN
          /\ s.exits \in 0 .. MaxExits
          /\ ids \in 0 .. Prompts

\* Never two turns open.
OneTurn == Len(s.turns) <= 1

\* Every queued prompt is, exactly once and in the order queued, written in a send, waiting, or still queued: none lost,
\* none twice, none out of order.
QueuedOnceInOrder ==
    SelectSeq(Flat(written) \o Flat(s.waiting) \o s.queue, LAMBDA i : i \in Range(queued)) = queued

\* No prompt is written twice.
WrittenOnce == \A i, j \in 1 .. Len(Flat(written)) : i # j => Flat(written)[i] # Flat(written)[j]

\* A joined take is the whole queue, as one waiting prompt.
JoinTakesAll == [][s.join /\ s'.queue # s.queue /\ Len(s'.queue) < Len(s.queue) => s'.queue = <<>>]_vars

\* The empty Enter, taken, is served: the joined prompt is written as a turn (or the queue is gone some other way).
Served == s.join ~> ~s.join

\* Nothing stays queued or waiting forever while the driver answers.
Drains == <>[](s.queue = <<>> /\ s.waiting = <<>>)
=============================================================================
