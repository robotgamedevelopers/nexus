---------------------------- MODULE AppTakeQueue ----------------------------
(* The person's empty Enter while the AI works with prompts queued
   (app/drivers/take_queue.cpp DriverSessionManager::take_queue), over the
   session manager's one queue and its turn, with the prompts by id. Ported
   from v1's models/TakeQueue.tla; what differs is this manager's: one queue
   holds the person's prompts and other AIs' (peer) in the order they came, a
   turn opens as soon as the driver is free, and a driver that exits under a
   turn stays down until the next prompt, the person's or, unless the person has
   the AI stopped, another AI's. A driver whose login was refused (stale) is
   replaced as the next turn opens, and its child agents end with it.

   The empty Enter, with a turn open and something of the person's queued:
     - to a driver that gives back what it did not take in (steers), working,
       with no peer's prompt waiting and none given back (back), writes the queue into the turn (into) and
       stops nothing;
     - while the open turn's own prompt is not yet written (unsent: Claude is still in a turn it began itself, own),
       only sets the join: a stop would drop that prompt;
     - otherwise the person's next turn is all of theirs joined (join), and the
       turn is stopped, once, only when no child agent runs and the AI was in no
       tool call that the message ends (call).
   A nexus tool call the AI is in when the message is to go next is ended
   (engine/live_calls.h, whose own model is EngineProjectShell.tla), so the turn
   goes on to its end and is not stopped. Not on Claude (steers), as in v1: its
   call goes on, and it reads the message when that has ended.
   At the turn's end or failure what was written into it was taken in, or is first in the
   queue again (back), and then opens a turn of its own before the joined one.
   The person's stop (Slate) drops theirs and the join, and holds the peers'
   until the person prompts.

   The stop also ends the driver, at once where no turn is open, else with
   the stopped turn, and its child agents with it (end_stopped_driver).

   Claude's own turn (own) begins here only while a throttle that has failed the
   open turn holds its wake, and a child agent ends: the turn that opens then
   keeps its prompt back until the own turn ends, and a stop before that drops
   it, unsent. The failure, the agent's end and the person's prompt are one step.

   v1 ends a driver whose login was refused at once (supervisor.cpp, the
   NoCredential error); v2 keeps it until the next turn opens, and its child
   agents run until then. The model has v2's timing.

   Not modelled: the size of a line, past which a join leaves the rest for the
   next (tests/take_queue_test.cpp); and what else keeps another AI's prompt from
   a down driver: a credits hold, three failed starts in a row, and the wait for
   the person after a /restart (await_person). Here only the person's stop and a
   missing login do.

   Fault, for the reversed witnesses:
     drop        the empty Enter discards the queue
     single      the turn after it takes one prompt, not all of them
     stopagents  it stops the turn whatever runs (v1's code of 2026-11-30)
     keepjoin    the person's stop leaves the join set
     lose        what a failed turn did not take in is not given back
     loseopener  a driver exit drops the opener that was never written
     keepsdriver a stop leaves the driver running with its child agents (v2 before)
     leavecall   it leaves the AI in its tool call
     unsent      the empty Enter stops a turn whose prompt is not yet written,
                 and gives it the queue without taking it off the queue
                 (the code as #2412 and #2462 first met) *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Prompts, MaxExits, MaxAgents, Fault
ASSUME Fault \in {"none", "drop", "single", "stopagents", "keepjoin", "lose", "loseopener", "keepsdriver", "unsent", "leavecall"}

VARIABLES s,        \* phase, turn (ids), q (entries), join, held, slated, agents, steers, into, exits, own, unsent, stale, call
          ids,      \* ids handed out
          mine,     \* history: the ids the person sent
          dropped,  \* history: the ids a stop dropped
          written,  \* history: the ids given to the driver and not given back, in order
          killed,   \* history: an empty Enter stopped a turn while child agents ran
          asked,    \* history: an empty Enter asked for the join, and no stop came since
          waited,   \* history: an empty Enter left the AI in a tool call, with the person's message behind it
          split     \* history: an asked join opened a turn with only some of the person's

vars == <<s, ids, mine, dropped, written, killed, asked, waited, split>>

Range(x) == {x[i] : i \in 1..Len(x)}
RECURSIVE Flat(_)
Flat(x) == IF x = <<>> THEN <<>> ELSE Head(x) \o Flat(Tail(x))
Ids(q) == Flat([i \in 1..Len(q) |-> q[i].ids])
Entry(i, peer) == [ids |-> <<i>>, peer |-> peer, back |-> FALSE]
IsMine(e) == ~e.peer
IsPeer(e) == e.peer
Persons(q) == SelectSeq(q, IsMine)
Peers(q) == SelectSeq(q, IsPeer)
Fresh(q) == SelectSeq(q, LAMBDA e : ~e.peer /\ ~e.back)

\* Which harness it is does not change while it runs.
Init == /\ s \in {[phase |-> "idle", turn |-> <<>>, q |-> <<>>, join |-> FALSE, held |-> FALSE, slated |-> FALSE,
                   agents |-> 0, steers |-> st, into |-> <<>>, exits |-> 0, own |-> FALSE,
                   unsent |-> FALSE, stale |-> FALSE, call |-> FALSE] : st \in BOOLEAN}
        /\ ids = 0 /\ mine = {} /\ dropped = {} /\ written = <<>>
        /\ killed = FALSE /\ asked = FALSE /\ waited = FALSE /\ split = FALSE

\* The turn that opens from the queue: its front; or, joined, all of the person's in the front one's place.
Joins(x) == x.join /\ ~Head(x.q).peer /\ ~Head(x.q).back /\ Fault # "single"
CanDrain(x) == x.phase = "idle" /\ ~x.held /\ x.q # <<>>
Taken(x) == IF Joins(x) THEN Ids(Persons(x.q)) ELSE Head(x.q).ids
Left(x) == IF Joins(x) THEN Peers(x.q) ELSE Tail(x.q)
Opened(x, turn, q) ==
    [x EXCEPT !.phase = "working", !.call = FALSE, !.turn = turn, !.q = q, !.slated = FALSE, !.into = <<>>,
              !.join = x.join /\ Persons(q) # <<>>, !.unsent = x.own /\ ~x.stale,
              !.own = @ /\ ~x.stale, !.agents = IF x.stale THEN 0 ELSE @, !.stale = FALSE]
\* `w` is the history of what was given to the driver before this step's turn.
Drain(x, w, a) ==
    IF CanDrain(x)
    THEN LET y == Opened(x, Taken(x), Left(x)) IN
         /\ s' = y
         /\ written' = w \o Taken(x)
         /\ split' = (split \/ (a /\ ~Head(x.q).peer /\ ~Head(x.q).back /\ Persons(Left(x)) # <<>>))
         /\ asked' = (a /\ Persons(y.q) # <<>>)
    ELSE s' = x /\ written' = w /\ split' = split /\ asked' = a

Open(x, i) == /\ s' = Opened([x EXCEPT !.held = FALSE], <<i>>, x.q)
              /\ written' = Append(written, i)
              /\ UNCHANGED <<asked, split>>

\* The person's prompt: a turn now if none is open and nothing waits, or if it ends a stop; else behind the queue (or,
\* ending a stop whose turn has not ended, first of all).
Send == /\ ids < Prompts /\ s.phase # "signin" /\ ids' = ids + 1 /\ mine' = mine \cup {ids + 1}
        /\ LET i == ids + 1
               up == IF s.phase = "down" THEN [s EXCEPT !.phase = "idle"] ELSE s
           IN CASE up.phase = "idle" /\ (up.held \/ up.q = <<>>) -> Open(up, i)
                [] up.phase # "idle" /\ up.held ->
                     /\ s' = [up EXCEPT !.held = FALSE, !.q = <<Entry(i, FALSE)>> \o @]
                     /\ UNCHANGED <<written, asked, split>>
                [] OTHER -> Drain([up EXCEPT !.q = Append(@, Entry(i, FALSE))], written, asked)
        /\ UNCHANGED <<dropped, killed, waited>>

\* Another AI's prompt (never while the login is missing: the bus holds that). It starts a down driver, unless the person
\* has the AI stopped: then it waits.
Peer == /\ ids < Prompts /\ s.phase # "signin"
        /\ ids' = ids + 1
        /\ LET i == ids + 1
               up == IF s.phase = "down" /\ ~s.held THEN [s EXCEPT !.phase = "idle"] ELSE s
           IN IF up.phase = "idle" /\ ~up.held /\ up.q = <<>>
              THEN Open(up, i)
              ELSE Drain([up EXCEPT !.q = Append(@, Entry(i, TRUE))], written, asked)
        /\ UNCHANGED <<mine, dropped, killed, waited>>

\* What the empty Enter leaves of the tool call.
Leaves == s.steers \/ Fault = "leavecall"
After(x) == [x EXCEPT !.call = @ /\ Leaves]
Take ==
    /\ IF s.phase \notin {"working", "stopping"} \/ Persons(s.q) = <<>>
       THEN UNCHANGED <<s, dropped, written, killed, asked>>
       ELSE CASE Fault = "drop" ->
                   s' = [s EXCEPT !.q = Peers(@), !.phase = "stopping", !.call = FALSE] /\ UNCHANGED <<dropped, written, killed, asked>>
              [] Fault = "unsent" /\ s.unsent /\ s.agents = 0 ->
                   /\ s' = [s EXCEPT !.join = TRUE, !.phase = "stopping", !.unsent = FALSE, !.call = FALSE]
                   /\ written' = SelectSeq(written, LAMBDA i : i \notin Range(s.turn)) \o Ids(Persons(s.q))
                   /\ asked' = TRUE
                   /\ UNCHANGED <<dropped, killed>>
              [] s.unsent ->
                   /\ s' = After([s EXCEPT !.join = TRUE])
                   /\ asked' = TRUE
                   /\ UNCHANGED <<dropped, written, killed>>
              [] s.phase = "working" /\ s.steers /\ Fresh(s.q) = s.q ->
                   /\ s' = After([s EXCEPT !.into = Append(@, Ids(s.q)), !.q = <<>>, !.join = FALSE])
                   /\ written' = written \o Ids(s.q)
                   /\ asked' = FALSE
                   /\ UNCHANGED <<dropped, killed>>
              [] OTHER ->
                   LET stops == s.phase = "working" /\ ((s.agents = 0 /\ (~s.call \/ Leaves)) \/ Fault = "stopagents") IN
                   /\ s' = [After(s) EXCEPT !.join = TRUE, !.phase = IF stops THEN "stopping" ELSE @, !.call = @ /\ ~stops]
                   /\ killed' = (killed \/ (stops /\ s.agents > 0))
                   /\ asked' = TRUE
                   /\ UNCHANGED <<dropped, written>>
    /\ waited' = (waited \/ (s.phase = "working" /\ ~s.steers /\ Persons(s.q) # <<>> /\ s'.call))
    /\ UNCHANGED <<ids, mine, split>>

\* What ran in the driver of an AI the person stopped goes with it.
Ended(x) == IF Fault = "keepsdriver" THEN x ELSE [x EXCEPT !.agents = 0, !.stale = FALSE]
Over(x) == IF x.slated THEN Ended(x) ELSE x

\* The person's stop (blank_slate): not taken to a down driver by the walk.
Slate == /\ s.phase \in {"idle", "working", "stopping"}
         /\ LET t == [s EXCEPT !.q = Peers(@), !.held = TRUE, !.join = IF Fault = "keepjoin" THEN @ ELSE FALSE,
                                !.phase = IF @ = "working" THEN "stopping" ELSE @, !.slated = (s.phase # "idle"),
                                !.unsent = FALSE, !.call = FALSE]
            IN s' = IF s.phase = "idle" THEN Ended(t) ELSE t
         \* A turn's prompt not yet written is the person's here (only their prompt ends a stop): it goes too, unsent.
         /\ dropped' = dropped \cup Range(Ids(Persons(s.q))) \cup (IF s.unsent THEN Range(s.turn) ELSE {})
         /\ written' = IF s.unsent THEN SelectSeq(written, LAMBDA i : i \notin Range(s.turn)) ELSE written
         /\ asked' = FALSE
         /\ UNCHANGED <<ids, mine, killed, waited, split>>

\* A throttle fails the open turn, a child agent ends, Claude begins a turn of its own for it, and the person's next prompt
\* opens its turn meanwhile.
OwnBegins == /\ s.phase = "working" /\ s.steers /\ s.agents > 0 /\ ~s.own /\ s.q = <<>> /\ s.into = <<>> /\ ids < Prompts
             /\ ids' = ids + 1 /\ mine' = mine \cup {ids + 1}
             /\ s' = Opened([s EXCEPT !.own = TRUE, !.agents = @ - 1], <<ids + 1>>, <<>>)
             /\ written' = Append(written, ids + 1)
             /\ UNCHANGED <<dropped, killed, asked, waited, split>>
\* The AI goes into a nexus tool call that the person's message ends, and that call ends by itself.
CallStarts == /\ s.phase = "working" /\ ~s.call
              /\ s' = [s EXCEPT !.call = TRUE]
              /\ UNCHANGED <<ids, mine, dropped, written, killed, asked, waited, split>>
CallEnds == /\ s.call
            /\ s' = [s EXCEPT !.call = FALSE]
            /\ UNCHANGED <<ids, mine, dropped, written, killed, asked, waited, split>>
\* Its result: the open turn's prompt is written now; a turn stopped before that ends with it.
OwnEnds == /\ s.own
           /\ IF s.phase = "stopping" /\ ~s.unsent
              THEN Drain([Over(s) EXCEPT !.phase = "idle", !.turn = <<>>, !.slated = FALSE, !.own = FALSE, !.call = FALSE], written, asked)
              ELSE s' = [s EXCEPT !.own = FALSE, !.unsent = FALSE, !.call = FALSE] /\ UNCHANGED <<written, asked, split>>
           /\ UNCHANGED <<ids, mine, dropped, killed, waited>>

AgentStarts == /\ s.phase \in {"working", "stopping"} /\ ~s.own /\ s.agents < MaxAgents
               /\ s' = [s EXCEPT !.agents = @ + 1]
               /\ UNCHANGED <<ids, mine, dropped, written, killed, asked, waited, split>>
AgentEnds == /\ s.phase \in {"working", "stopping"} /\ ~s.own /\ s.agents > 0
             /\ s' = [s EXCEPT !.agents = @ - 1]
             /\ UNCHANGED <<ids, mine, dropped, written, killed, asked, waited, split>>

\* The turn ends. What was written into it was taken in, or comes back first; at the end of a turn the person stopped
\* (slated) it is dropped, as the queue was.
Done == /\ s.phase \in {"working", "stopping"} /\ ~s.own
        /\ \E taken \in BOOLEAN :
             LET came == IF taken THEN <<>> ELSE s.into
                 gone == Range(Flat(came))
                 kept == IF s.slated THEN <<>> ELSE [i \in 1..Len(came) |-> [ids |-> came[i], peer |-> FALSE, back |-> TRUE]]
             IN /\ dropped' = IF s.slated THEN dropped \cup gone ELSE dropped
                /\ Drain([Over(s) EXCEPT !.phase = "idle", !.call = FALSE, !.turn = <<>>, !.into = <<>>, !.slated = FALSE, !.q = kept \o @],
                         SelectSeq(written, LAMBDA i : i \notin gone), asked)
        /\ UNCHANGED <<ids, mine, killed, waited>>

\* An opener that never went to the driver returns at the front, already shown. A written opener stays cut.
Exit == /\ s.phase \in {"working", "stopping"} /\ s.exits < MaxExits
        /\ LET unwritten == IF s.unsent THEN s.turn ELSE <<>>
               back == IF unwritten = <<>> \/ Fault = "loseopener" THEN <<>> ELSE
                           <<[ids |-> unwritten, peer |-> FALSE, back |-> TRUE]>>
           IN /\ s' = [s EXCEPT !.phase = "down", !.call = FALSE, !.turn = <<>>, !.q = back \o @,
                                !.into = <<>>, !.agents = 0, !.slated = FALSE,
                                !.exits = @ + 1, !.own = FALSE, !.unsent = FALSE, !.stale = FALSE]
              /\ written' = SelectSeq(written, LAMBDA i : i \notin Range(unwritten))
        /\ UNCHANGED <<ids, mine, dropped, killed, asked, waited, split>>

\* The turn fails: what was written into it and not known taken in goes back, unless the person stopped it. With no
\* login (`next` "signin") nothing opens until the person has signed in.
Fail(next) ==
    /\ s.phase \in {"working", "stopping"} /\ ~s.own
    /\ LET gone == Range(Flat(s.into))
           back == [i \in 1..Len(s.into) |-> [ids |-> s.into[i], peer |-> FALSE, back |-> TRUE]]
           kept == IF s.slated \/ Fault = "lose" THEN <<>> ELSE back
       IN /\ dropped' = IF s.slated THEN dropped \cup gone ELSE dropped
          /\ Drain([Over(s) EXCEPT !.phase = next, !.call = FALSE, !.stale = (next = "signin" /\ (~s.slated \/ Fault = "keepsdriver")), !.turn = <<>>, !.into = <<>>, !.slated = FALSE, !.q = kept \o @],
                   SelectSeq(written, LAMBDA i : i \notin gone), asked)
    /\ UNCHANGED <<ids, mine, killed, waited>>
Error == Fail("idle")
NoLogin == Fail("signin")
SignedIn == /\ s.phase = "signin"
            /\ Drain([s EXCEPT !.phase = "idle"], written, asked)
            /\ UNCHANGED <<ids, mine, dropped, killed, waited>>

Next == Send \/ Peer \/ Take \/ Slate \/ AgentStarts \/ AgentEnds \/ CallStarts \/ CallEnds \/ Done \/ OwnBegins \/ OwnEnds \/ Error \/ NoLogin \/ SignedIn \/ Exit

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
TypeOK == /\ s.phase \in {"idle", "working", "stopping", "down", "signin"}
          /\ s.join \in BOOLEAN /\ s.held \in BOOLEAN /\ s.agents \in 0..MaxAgents /\ s.exits \in 0..MaxExits
          /\ ids \in 0..Prompts /\ mine \subseteq 1..Prompts

\* Every prompt of the person's is, once and in the order sent, given to the driver or still queued, unless a stop
\* dropped it.
OnceInOrder ==
    LET all == SelectSeq(written \o Ids(s.q), LAMBDA i : i \in mine)
    IN /\ \A a, b \in 1..Len(all) : a < b => all[a] < all[b]
       /\ Range(all) = mine \ dropped

\* No other AI's prompt is lost or given twice.
PeersOnce == LET all == SelectSeq(written \o Ids(s.q), LAMBDA i : i \notin mine)
             IN Range(all) = (1..ids) \ mine /\ Cardinality(Range(all)) = Len(all)

\* A prompt is kept back only in an open turn, and only while Claude's own turn runs; nothing is written into it before.
UnsentIsOpen == s.unsent => s.own /\ s.phase = "working" /\ s.into = <<>>

IntoOpenTurn == s.into # <<>> => s.phase \in {"working", "stopping"} /\ s.steers

\* The empty Enter ends no child agent.
KeepsAgents == ~killed

\* Nor does it leave the person's message behind a tool call, but on Claude.
EndsCall == ~waited
CallInTurn == s.call => s.phase = "working"

\* The turn it asked for has every one of the person's prompts.
JoinTakesAll == ~split

\* Prompts are joined only when an empty Enter asked, and a stop since takes that back.
JoinOnlyIfAsked == s.join => asked

\* No child agent works on in an AI the person stopped, once its turn is over.
StopEndsDriver == s.held /\ s.phase = "idle" => s.agents = 0 /\ ~s.own

\* Nothing of the queue waits while a turn could open.
NeverStuck == ~CanDrain(s)
=============================================================================
