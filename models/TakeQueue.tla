------------------------------ MODULE TakeQueue ------------------------------
(***************************************************************************)
(* An empty Enter while the AI works with prompts queued (Glenn,           *)
(* 2026-11-30: "stop what you are doing and read any queued up prompts     *)
(* that you aren't reading yet", and, the same day, "When I sent empty     *)
(* enter to rowan, it seemed to shut down all his child agents. That's     *)
(* bad. I'd like it not to do that, just to wake up his primary session"): *)
(* the window's TakeQueue action (src/sync/actions.h), decided by the      *)
(* server policy's take_queue (policy/rules/server.star) and carried out   *)
(* by the supervisor (src/server/supervisor.h Supervisor::takeQueue,       *)
(* take). This is the supervisor's queue and turn, with the prompts by id, *)
(* so that order and exactly-once are stated over the prompts themselves.  *)
(*                                                                         *)
(* The person sends prompts (they wait, each its own turn) and queues      *)
(* them for later (the queue: one per turn, oldest first, taken only when  *)
(* no turn is open and nothing waits). Command-Escape stops the open turn. *)
(* The driver says in its hello whether it takes a message into a turn     *)
(* that runs (steers), and reports its child agents (agents), which a stop *)
(* of the open turn ends: Claude Code stops its background agents on an    *)
(* interrupt (drivers/claude/test/fixtures/claude-2.1.322-interrupt-       *)
(* agent.jsonl), and the rpc driver ends its harness with every tool it    *)
(* ran (docs/driver-protocol.md rule 7). The empty Enter, with a turn open *)
(* and something queued:                                                   *)
(*   - to a driver that steers, with the turn working, writes the whole    *)
(*     queue into the turn as one message (into), and stops nothing;       *)
(*   - otherwise marks the next take joined (at the turn's end the whole   *)
(*     queue leaves together as one prompt, the next turn's), and stops    *)
(*     the turn, as Command-Escape does, only when no child agent runs and *)
(*     no stop is out.                                                     *)
(* Without a turn open, or with nothing queued, it changes nothing, and    *)
(* nothing is kept for later. At the turn's done each message written into *)
(* it was taken in by the AI (delivered) or waits again, first; the driver *)
(* answers a turn with its done (a stop's or its own), or exits, and the   *)
(* open turn is then cut with what was written into it, never written     *)
(* again; a new driver says hello before it is written the next waiting    *)
(* prompt.                                                                 *)
(*                                                                         *)
(* Not modelled: the supervisor's text limit (Config::maxEntryBytes), past *)
(* which a joined take or a message into the turn leaves the rest for the  *)
(* next joined take; the 64 messages a turn takes, past which the queue is *)
(* not written into the turn (the walk keeps within them); and a driver's  *)
(* settled, after which nothing goes into the turn (the walk settles each  *)
(* turn just before its done).                                             *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   drop       the empty Enter stops the turn and discards the queue      *)
(*   nostop     it writes the joined prompt as a turn at once, not waiting *)
(*              for the stopped turn's done                                *)
(*   single     the take after it takes one prompt, as before, not the     *)
(*              queue                                                      *)
(*   stopagents it stops the open turn as Command-Escape does, whatever    *)
(*              runs: the code of 2026-11-30 (PRs #227, #228), which ended *)
(*              Rowan's child agents                                       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Prompts,      \* how many prompts the person writes, each sent or queued, ids 1..Prompts
          MaxExits,     \* how many times the driver exits
          MaxAgents,    \* the most child agents the driver runs at once
          Fault

ASSUME Fault \in {"none", "drop", "nostop", "single", "stopagents"}

VARIABLES s,        \* the supervisor: phase, open turns, waiting, queue, join, exits, agents, steers, into
          ids,      \* ids handed out so far
          queued,   \* history: the ids queued, in the order queued
          written,  \* history: every prompt delivered to a driver (a send, or a message the turn took in or was cut
                    \* with), each a sequence of ids, in order
          killed    \* history: an empty Enter stopped the open turn while child agents ran

vars == <<s, ids, queued, written, killed>>

Phases == {"none", "idle", "working", "stopping"}

Init == /\ s = [phase |-> "none", turns |-> <<>>, waiting |-> <<>>, queue |-> <<>>, join |-> FALSE, exits |-> 0,
                agents |-> 0, steers |-> FALSE, into |-> <<>>]
        /\ ids = 0
        /\ queued = <<>>
        /\ written = <<>>
        /\ killed = FALSE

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

\* What follows every event (Supervisor::advance): the take, then the write, added to the deliveries `w`.
Adv(x) == LET y == Take(x) IN IF CanWrite(y) THEN Write(y) ELSE y
StepWith(x, w) == /\ s' = Adv(x)
                  /\ written' = IF CanWrite(Take(x)) THEN Append(w, Head(Take(x).waiting)) ELSE w
Step(x) == StepWith(x, written)

\* The person sends a prompt: it waits, its own turn.
Send == /\ ids < Prompts
        /\ ids' = ids + 1
        /\ Step([s EXCEPT !.waiting = Append(@, <<ids + 1>>)])
        /\ UNCHANGED <<queued, killed>>

\* The person queues a prompt for later.
Queue == /\ ids < Prompts
         /\ ids' = ids + 1
         /\ queued' = Append(queued, ids + 1)
         /\ Step([s EXCEPT !.queue = Append(@, ids + 1)])
         /\ UNCHANGED killed

\* Command-Escape: the open turn stopped, once. It ends the child agents too; that is the person's to ask for.
Stop == /\ s.phase = "working"
        /\ s' = [s EXCEPT !.phase = "stopping"]
        /\ UNCHANGED <<ids, queued, written, killed>>

\* The empty Enter, with a turn open and something queued; otherwise nothing.
TakeQueue ==
    /\ IF s.phase \in {"working", "stopping"} /\ s.queue # <<>>
       THEN IF s.phase = "working" /\ s.steers /\ s.waiting = <<>> /\ Fault \in {"none", "single"}
            THEN s' = [s EXCEPT !.into = Append(@, s.queue), !.queue = <<>>] /\ UNCHANGED <<written, killed>>
            ELSE CASE Fault = "drop"   -> /\ s' = [s EXCEPT !.phase = "stopping", !.queue = <<>>]
                                          /\ UNCHANGED <<written, killed>>
                   [] Fault = "nostop" -> /\ s' = [s EXCEPT !.turns = Append(@, s.queue), !.queue = <<>>]
                                          /\ written' = Append(written, s.queue)
                                          /\ UNCHANGED killed
                   [] s.phase = "working" /\ (s.agents = 0 \/ Fault = "stopagents") ->
                                          /\ s' = [s EXCEPT !.phase = "stopping", !.join = TRUE]
                                          /\ killed' = (killed \/ s.agents > 0)
                                          /\ UNCHANGED written
                   [] OTHER            -> s' = [s EXCEPT !.join = TRUE] /\ UNCHANGED <<written, killed>>
       ELSE UNCHANGED <<s, written, killed>>
    /\ UNCHANGED <<ids, queued>>

\* The driver reports one child agent more, or one fewer.
AgentStarts == /\ s.phase # "none" /\ s.agents < MaxAgents
               /\ s' = [s EXCEPT !.agents = @ + 1]
               /\ UNCHANGED <<ids, queued, written, killed>>
AgentEnds == /\ s.agents > 0
             /\ s' = [s EXCEPT !.agents = @ - 1]
             /\ UNCHANGED <<ids, queued, written, killed>>

\* The driver's done for the open turn: its own, or the stop's. What was written into the turn was taken in (delivered)
\* or waits again, first, in the order written.
Done == /\ s.phase \in {"working", "stopping"}
        /\ \E taken \in BOOLEAN :
              StepWith([s EXCEPT !.turns = Tail(@), !.phase = "idle", !.into = <<>>,
                                 !.waiting = IF taken THEN @ ELSE s.into \o @,
                                 !.join = @ \/ (s.phase = "working" /\ s.steers /\ Len(s.queue) > 1)],
                       IF taken THEN written \o s.into ELSE written)
        /\ UNCHANGED <<ids, queued, killed>>

\* The driver exits: a turn open is cut with what was written into it, never written again; its child agents end with
\* it; the next driver starts when a prompt waits.
Exit == /\ s.phase # "none" /\ s.exits < MaxExits
        /\ StepWith([s EXCEPT !.turns = <<>>, !.phase = "none", !.exits = @ + 1, !.agents = 0, !.steers = FALSE,
                              !.into = <<>>],
                    written \o s.into)
        /\ UNCHANGED <<ids, queued, killed>>

\* A driver started for a waiting prompt says hello, naming steer or not, and is written it.
Hello == /\ s.phase = "none" /\ s.waiting # <<>>
         /\ \E steers \in BOOLEAN : Step([s EXCEPT !.phase = "idle", !.steers = steers])
         /\ UNCHANGED <<ids, queued, killed>>

Next == Send \/ Queue \/ Stop \/ TakeQueue \/ AgentStarts \/ AgentEnds \/ Done \/ Exit \/ Hello

Spec == Init /\ [][Next]_vars /\ WF_vars(Done) /\ WF_vars(Hello)

----------------------------------------------------------------------------
\* ---- properties ----

TypeOK == /\ s.phase \in Phases
          /\ s.join \in BOOLEAN
          /\ s.exits \in 0 .. MaxExits
          /\ s.agents \in 0 .. MaxAgents
          /\ s.steers \in BOOLEAN
          /\ killed \in BOOLEAN
          /\ ids \in 0 .. Prompts

\* Never two turns open.
OneTurn == Len(s.turns) <= 1

\* Only an open turn that works is written into.
IntoOpenTurn == s.into # <<>> => s.phase \in {"working", "stopping"} /\ s.steers

\* Every queued prompt is, exactly once and in the order queued, delivered, written into the open turn, waiting, or
\* still queued: none lost, none twice, none out of order.
QueuedOnceInOrder ==
    SelectSeq(Flat(written) \o Flat(s.into) \o Flat(s.waiting) \o s.queue, LAMBDA i : i \in Range(queued)) = queued

\* No prompt is delivered twice.
WrittenOnce == LET w == Flat(written) IN Cardinality(Range(w)) = Len(w)

\* The empty Enter never ends the AI's child agents: it stops no turn while one runs (Glenn, 2026-11-30).
KeepsAgents == ~killed

\* To a driver that steers, with the turn working and nothing waiting ahead of the queue, the empty Enter writes the
\* queue into the turn now, and stops nothing.
SteersNow == [][TakeQueue /\ s.phase = "working" /\ s.steers /\ s.waiting = <<>> /\ s.queue # <<>> =>
                 s'.queue = <<>> /\ s'.phase = "working" /\ s'.into = Append(s.into, s.queue)]_vars

\* A joined take is the whole queue, as one waiting prompt.
JoinTakesAll == [][s.join /\ s'.queue # s.queue /\ Len(s'.queue) < Len(s.queue) => s'.queue = <<>>]_vars

\* The empty Enter, taken, is served: the joined prompt is written as a turn (or the queue is gone some other way).
Served == s.join ~> ~s.join

\* Nothing stays queued, waiting or written into a turn forever while the driver answers.
Drains == <>[](s.queue = <<>> /\ s.waiting = <<>> /\ s.into = <<>>)
=============================================================================
