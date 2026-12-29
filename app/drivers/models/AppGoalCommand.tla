--------------------------- MODULE AppGoalCommand ---------------------------
(* The person's /goal to Claude, which holds goals itself and takes the
   command as a message of its own (app/drivers/goal_command.cpp): into the
   turn that runs, else as the next one. What Claude says it holds is what is
   shown. The person's stop ends the goal, and Claude is told so by its own
   clear right before the person's next prompt or goal; the clear is owed
   until it was carried out.

   What is on the wire between a harness's word and nexus's reading of it is
   AppSessionGoal's; here a word is read as it is said.

   Fault selects a broken variant for the reversed witnesses:
     "forget"  a restart of the server loses the clear that is owed
     "behind"  the owed clear goes behind the person's prompt
     "given"   the clear is owed no more once it was given, not carried out
     "believe" a goal Claude speaks of after the stop is shown
     "unasked" the "go on" goes ahead of the owed clear *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue, MaxStops, MaxExits, Fault

VARIABLES
    q,        \* the queue, oldest first: "p" a prompt, "g1", "g2" a goal set, "clear", "go" nexus's own "go on"
    cutoff,   \* a turn its driver's end cut is to be gone on with (recovery.h), and nothing opened since
    turn,     \* what the open turn was opened with; "none"
    wait,     \* the commands given to the open turn that Claude has not carried out, in order
    told,     \* the command that opened the turn is carried out
    cut,      \* the open turn was interrupted by the person's stop
    held,     \* the goal Claude holds; "" for none
    shown,    \* SessionSnapshot::goal
    stopped,  \* stopped by the person
    owed,     \* SessionSnapshot::goal_clear_owed
    dead,     \* ghost: a goal the person's stop ended and Claude still holds
    stops, exits  \* ghosts

vars == <<q, cutoff, turn, wait, told, cut, held, shown, stopped, owed, dead, stops, exits>>
Goals == {"g1", "g2"}
Commands == Goals \cup {"clear"}
Has(s, x) == \E k \in 1..Len(s) : s[k] = x

Init ==
    /\ q = <<>> /\ cutoff = FALSE /\ turn = "none" /\ wait = <<>> /\ told = FALSE /\ cut = FALSE /\ held = "" /\ shown = ""
    /\ stopped = FALSE /\ owed = FALSE /\ dead = "" /\ stops = 0 /\ exits = 0

\* The oldest opens its turn when none is open and the person has not stopped the AI; an owed clear goes before it,
\* nexus's own "go on" included.
Drain(nq, was, st, ow) ==
    IF was = "none" /\ ~st /\ nq # <<>>
    THEN LET first == ow /\ Head(nq) # "clear" /\ ~(Fault = "unasked" /\ Head(nq) = "go")
             x == IF first /\ Fault # "behind" THEN "clear" ELSE Head(nq)
         IN /\ turn' = x
            /\ q' = IF ~first THEN Tail(nq) ELSE IF Fault = "behind" THEN <<"clear">> \o Tail(nq) ELSE nq
            /\ wait' = IF x \in Commands THEN <<x>> ELSE <<>>
            /\ cut' = FALSE /\ told' = FALSE /\ cutoff' = FALSE
            /\ owed' = (ow /\ ~(Fault \in {"given", "behind"} /\ first))
    ELSE /\ turn' = was /\ q' = nq /\ owed' = ow /\ UNCHANGED cutoff
         /\ IF was = "none" THEN wait' = <<>> /\ cut' = FALSE /\ told' = FALSE ELSE UNCHANGED <<wait, cut, told>>

\* The person's prompt or command. It ends the stop and goes ahead of what waited then. A command goes into the turn that
\* runs, unless the stop cut it.
Give(x) ==
    /\ Len(q) < MaxQueue
    /\ ~(x = "clear" /\ stopped)
    /\ IF x \in Commands /\ turn # "none" /\ ~stopped /\ ~cut
       THEN /\ wait' = wait \o (IF owed /\ x # "clear" /\ ~Has(wait, "clear") THEN <<"clear", x>> ELSE <<x>>)
            /\ UNCHANGED <<q, cutoff, turn, told, cut, owed>>
       ELSE Drain(IF stopped THEN <<x>> \o q ELSE Append(q, x), turn, FALSE, owed)
    /\ stopped' = FALSE
    /\ UNCHANGED <<held, shown, dead, stops, exits>>

\* Claude carries out the oldest command it has and says what it holds.
Say ==
    /\ wait # <<>>
    /\ wait' = Tail(wait) /\ told' = TRUE
    /\ held' = IF Head(wait) = "clear" THEN "" ELSE Head(wait)
    /\ LET late == (stopped \/ cut) /\ Fault # "believe"
       IN IF held' = "" THEN shown' = "" /\ owed' = FALSE
          ELSE IF late THEN shown' = "" /\ owed' = TRUE
          ELSE shown' = held' /\ owed' = FALSE
    /\ dead' = IF stopped \/ cut THEN held' ELSE ""
    /\ UNCHANGED <<q, cutoff, turn, cut, stopped, stops, exits>>

\* The turn ends: what opened it is carried out, unless the stop cut it. A command written into it later and not taken in
\* comes back to the front of the queue, unless the stop cut the turn.
Done ==
    /\ turn # "none"
    /\ (turn \notin Commands \/ cut \/ told) = TRUE
    /\ Drain((IF cut THEN <<>> ELSE wait) \o q, "none", stopped, owed)
    /\ UNCHANGED <<held, shown, stopped, dead, stops, exits>>

Stop ==
    /\ stops < MaxStops /\ stops' = stops + 1
    /\ stopped' = TRUE /\ q' = <<>> /\ cutoff' = FALSE /\ shown' = ""
    /\ owed' = (owed \/ shown # "" \/ wait # <<>>)
    /\ dead' = held
    /\ cut' = (turn # "none")
    /\ UNCHANGED <<turn, wait, told, held, exits>>

\* The driver goes, and the turn with it; it is gone on with by itself in a while, or by the next server, unless the person
\* prompts before.
Exit ==
    /\ turn # "none" /\ exits < MaxExits /\ exits' = exits + 1
    /\ turn' = "none" /\ wait' = <<>> /\ told' = FALSE /\ cut' = FALSE /\ cutoff' = ~stopped
    /\ UNCHANGED <<q, held, shown, stopped, owed, dead, stops>>

\* The server goes and comes back between turns; what is stored stays, and what a cut turn is owed waits ahead of it.
Restart ==
    /\ turn = "none"
    /\ owed' = (owed /\ Fault # "forget")
    /\ q' = IF cutoff THEN <<"go">> \o q ELSE q
    /\ cutoff' = FALSE
    /\ UNCHANGED <<turn, wait, told, cut, held, shown, stopped, dead, stops, exits>>

\* nexus starts what waits by itself, the "go on" of a cut turn ahead of it (run_recovery, start_owed_work).
GoesOn ==
    /\ turn = "none" /\ ~stopped /\ (cutoff \/ q # <<>>)
    /\ Drain(IF cutoff THEN <<"go">> \o q ELSE q, "none", FALSE, owed)
    /\ UNCHANGED <<held, shown, stopped, dead, stops, exits>>

Next == Say \/ Done \/ Stop \/ Exit \/ Restart \/ GoesOn \/ \E x \in {"p"} \cup Commands : Give(x)

\* What the person can give one turn is not bounded; this bounds the check.
Small == Len(wait) <= 3 /\ Len(q) <= 4

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ cutoff \in BOOLEAN /\ (cutoff => turn = "none")
    /\ turn \in {"none", "p", "go"} \cup Commands /\ held \in Goals \cup {""} /\ shown \in Goals \cup {""}
    /\ cut \in BOOLEAN /\ told \in BOOLEAN /\ stopped \in BOOLEAN /\ owed \in BOOLEAN /\ dead \in Goals \cup {""}
    /\ (turn = "none" => wait = <<>> /\ ~cut)

\* No goal is shown that Claude does not hold.
ShownIsHeld == shown # "" => shown = held

\* A goal the person's stop ended shows nothing, and neither a prompt of theirs nor nexus's "go on" opens while Claude
\* still works at it.
StopEndsIt == /\ (stopped => shown = "")
              /\ (turn \in {"p", "go"} /\ ~stopped /\ ~cut /\ dead # "" => held # dead)
=============================================================================
