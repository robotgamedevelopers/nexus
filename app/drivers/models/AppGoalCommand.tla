--------------------------- MODULE AppGoalCommand ---------------------------
(* The person's /goal to a harness that holds goals itself and takes the
   command as a prompt of its own (app/drivers/goal_command.cpp; Claude,
   Grok). The command waits in the session's queue as a prompt does; what the
   harness says it holds is what is shown; the person's stop ends the goal,
   and the harness is told so by its own clear, right before the person's next
   prompt.

   What is on the wire between a harness's word and nexus's reading of it is
   AppSessionGoal's; here a word is read as it is said.

   Fault selects a broken variant for the reversed witnesses:
     "forget"  a restart of the server loses the clear that is owed
     "behind"  the owed clear goes behind the person's prompt
     "drop"    a stop that drops a clear, or a goal set in its place, from
               the queue does not owe the clear again
     "believe" a goal the harness speaks of after the stop is shown, and none
               is owed for it *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue, MaxStops, Fault

VARIABLES
    q,        \* the queue, oldest first: "p" a prompt, "g1", "g2" a goal set, "clear"
    turn,     \* what the open turn was given; "none"
    told,     \* the harness has carried out the open turn's command
    cut,      \* the open turn was interrupted by the person's stop
    held,     \* the goal the harness holds; "" for none
    shown,    \* SessionSnapshot::goal
    stopped,  \* stopped by the person
    owed,     \* SessionSnapshot::goal_clear_owed
    dead,     \* ghost: a goal the person's stop ended and the harness still holds
    stops     \* ghost

vars == <<q, turn, told, cut, held, shown, stopped, owed, dead, stops>>
Goals == {"g1", "g2"}
Commands == Goals \cup {"clear"}

Init ==
    /\ q = <<>> /\ turn = "none" /\ told = FALSE /\ cut = FALSE /\ held = "" /\ shown = ""
    /\ stopped = FALSE /\ owed = FALSE /\ dead = "" /\ stops = 0

\* The oldest opens its turn when none is open and the person has not stopped the AI.
Drain(nq, was, st) ==
    IF was = "none" /\ ~st /\ nq # <<>>
    THEN /\ turn' = Head(nq) /\ q' = Tail(nq) /\ told' = FALSE /\ cut' = FALSE
    ELSE /\ turn' = was /\ q' = nq /\ UNCHANGED <<told, cut>>

\* The person's prompt or command. It ends the stop and goes ahead of what waited then.
Give(x) ==
    /\ Len(q) < MaxQueue
    /\ ~(x = "clear" /\ stopped)
    /\ LET placed == IF stopped THEN <<x>> \o q ELSE Append(q, x)
           nq == IF owed /\ x = "p"
                 THEN IF Fault = "behind" THEN <<x, "clear">> \o q ELSE <<"clear">> \o placed
                 ELSE placed
       IN Drain(nq, turn, FALSE)
    /\ stopped' = FALSE /\ owed' = FALSE
    /\ UNCHANGED <<held, shown, dead, stops>>

\* The harness carries out the command and says what it holds.
Say ==
    /\ turn \in Commands /\ ~told
    /\ told' = TRUE
    /\ held' = IF turn = "clear" THEN "" ELSE turn
    /\ LET late == (stopped \/ owed) /\ Fault # "believe"
       IN IF late THEN /\ shown' = "" /\ owed' = (owed \/ held' # "")
                  ELSE /\ shown' = held' /\ UNCHANGED owed
    /\ dead' = IF stopped THEN held' ELSE ""
    /\ UNCHANGED <<q, turn, cut, stopped, stops>>

\* The turn ends, its command carried out, or interrupted before that.
Done ==
    /\ turn # "none" /\ (turn \in Commands => told \/ cut)
    /\ Drain(q, "none", stopped)
    /\ UNCHANGED <<held, shown, stopped, owed, dead, stops>>

Stop ==
    /\ stops < MaxStops
    /\ stops' = stops + 1
    /\ stopped' = TRUE /\ q' = <<>> /\ shown' = ""
    /\ owed' = (owed \/ shown # "" \/ turn \in Commands
                     \/ (Fault # "drop" /\ \E k \in 1..Len(q) : q[k] \in Commands))
    /\ dead' = held
    /\ cut' = (turn # "none")
    /\ UNCHANGED <<turn, told, held>>

\* The server goes and comes back between turns; what is stored stays.
Restart ==
    /\ turn = "none"
    /\ owed' = (owed /\ Fault # "forget")
    /\ UNCHANGED <<q, turn, told, cut, held, shown, stopped, dead, stops>>

Next == Say \/ Done \/ Stop \/ Restart \/ \E x \in {"p"} \cup Commands : Give(x)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ turn \in {"none", "p"} \cup Commands /\ held \in Goals \cup {""} /\ shown \in Goals \cup {""}
    /\ told \in BOOLEAN /\ cut \in BOOLEAN /\ stopped \in BOOLEAN /\ owed \in BOOLEAN /\ dead \in Goals \cup {""}

\* No goal is shown that the harness does not hold.
ShownIsHeld == shown # "" => shown = held

\* A goal the person's stop ended shows nothing, and no prompt of theirs opens while the harness still works at it.
StopEndsIt == /\ (stopped => shown = "")
              /\ (turn = "p" /\ ~stopped /\ ~cut /\ dead # "" => held # dead)
=============================================================================
