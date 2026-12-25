------------------------- MODULE EngineProjectShell -------------------------
(* The life of project_shell's calls (app/engine/project_shell.h) for one session of an AI: a call is asked over a
   connection, its command starts, leaves processes and ends, and its answer is given or never owed again.
   Connection 1 is the harness's own; connection 2 is its sub-agents'.

   A command ends by itself, at its deadline, or because its call ended: the harness gave the call up, its connection
   closed (the driver ended or was restarted), the person stopped the AI, or a message of the person's waits behind
   the turn. v1 (project_tools.py `shell`) ends the group of one that ended by itself, so a process that left the group
   ("away") stays; every other end takes them all (project_shell.h says where the system cannot). `alive` is the walk's
   stand-in's: that the runner really ends a tree is the functional tests' to show. *)
EXTENDS Naturals, FiniteSets

CONSTANTS
    MaxCalls,
    Fault  \* "none" | "group_only" | "answer_after_close" | "start_while_stopped" | "never_unlisted"

Conns == {1, 2}
Calls == 1..MaxCalls
Kinds == {"leader", "group", "away"}

VARIABLES
    open,       \* [Conns -> BOOLEAN]
    stopped,    \* the person stopped the AI
    message,    \* a message of the person's waits behind the turn
    asked,      \* 0..MaxCalls: the calls so far
    conn,       \* [Calls -> 0..2]
    phase,      \* [Calls -> {"unused","queued","running","ended"}]  the command
    ending,     \* [Calls -> BOOLEAN]  its call ended first: the command is being ended
    alive,      \* [Calls -> SUBSET Kinds]
    said,       \* [Calls -> {"none","exit","timeout","interrupted","stopped","dropped"}]  how the call was decided
    told,       \* [Calls -> 0..2]  the answers given
    late,       \* an answer was given on a closed connection
    listed      \* [Calls -> BOOLEAN]  the call stands in ProjectShell's list

vars == <<open, stopped, message, asked, conn, phase, ending, alive, said, told, late, listed>>
callVars == <<asked, conn, phase, ending, alive, said, told, late, listed>>

Undecided(r) == phase[r] \in {"queued", "running"} /\ said[r] = "none"

Init ==
    /\ open = [c \in Conns |-> FALSE]
    /\ stopped = FALSE
    /\ message = FALSE
    /\ asked = 0
    /\ conn = [r \in Calls |-> 0]
    /\ phase = [r \in Calls |-> "unused"]
    /\ ending = [r \in Calls |-> FALSE]
    /\ alive = [r \in Calls |-> {}]
    /\ said = [r \in Calls |-> "none"]
    /\ told = [r \in Calls |-> 0]
    /\ late = FALSE
    /\ listed = [r \in Calls |-> FALSE]

\* The calls of `S` are decided as `how`: a command not begun never will, one that runs is being ended.
Decide(S, how) ==
    /\ said' = [r \in Calls |-> IF r \in S THEN how ELSE said[r]]
    /\ phase' = [r \in Calls |-> IF r \in S /\ phase[r] = "queued" THEN "ended" ELSE phase[r]]
    /\ ending' = [r \in Calls |-> ending[r] \/ (r \in S /\ phase[r] = "running")]

Open(c) ==
    /\ ~open[c]
    /\ open' = [open EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<stopped, message, callVars>>

\* Whatever is owed on the connection is owed no more, and what runs for it ends.
Close(c) ==
    /\ open[c]
    /\ open' = [open EXCEPT ![c] = FALSE]
    /\ LET S == {r \in Calls : conn[r] = c /\ phase[r] /= "unused" /\ told[r] = 0 /\ said[r] /= "dropped"} IN
       /\ said' = [r \in Calls |-> IF r \in S /\ Fault /= "answer_after_close" THEN "dropped"
                                   ELSE IF r \in S /\ said[r] = "none" THEN "stopped" ELSE said[r]]
       /\ phase' = [r \in Calls |-> IF r \in S /\ phase[r] = "queued" THEN "ended" ELSE phase[r]]
       /\ ending' = [r \in Calls |-> ending[r] \/ (r \in S /\ phase[r] = "running")]
       /\ listed' = [r \in Calls |-> listed[r] /\ (r \notin S \/ Fault = "never_unlisted")]
    /\ UNCHANGED <<stopped, message, asked, conn, alive, told, late>>

\* A call: refused at once while the AI is stopped, told of the message at once while one waits, else submitted.
Ask(c) ==
    /\ open[c]
    /\ asked < MaxCalls
    /\ asked' = asked + 1
    /\ LET r == asked + 1
           now == IF message /\ c = 1 THEN "interrupted"
                  ELSE IF stopped /\ Fault /= "start_while_stopped" THEN "stopped" ELSE "none" IN
       /\ conn' = [conn EXCEPT ![r] = c]
       /\ said' = [said EXCEPT ![r] = now]
       /\ told' = [told EXCEPT ![r] = IF now = "none" THEN 0 ELSE 1]
       /\ phase' = [phase EXCEPT ![r] = IF now = "none" THEN "queued" ELSE "ended"]
       /\ listed' = [listed EXCEPT ![r] = now = "none"]
    /\ UNCHANGED <<open, stopped, message, ending, alive, late>>

Begin(r) ==
    /\ phase[r] = "queued"
    /\ phase' = [phase EXCEPT ![r] = "running"]
    /\ alive' = [alive EXCEPT ![r] = {"leader"}]
    /\ UNCHANGED <<open, stopped, message, asked, conn, ending, said, told, late, listed>>

Fork(r, k) ==
    /\ phase[r] = "running" /\ ~ending[r]
    /\ k \in {"group", "away"} \ alive[r]
    /\ alive' = [alive EXCEPT ![r] = @ \cup {k}]
    /\ UNCHANGED <<open, stopped, message, asked, conn, phase, ending, said, told, late, listed>>

\* The command ends by itself: its group goes with it, as in v1.
Exit(r) ==
    /\ phase[r] = "running" /\ ~ending[r]
    /\ phase' = [phase EXCEPT ![r] = "ended"]
    /\ alive' = [alive EXCEPT ![r] = @ \cap {"away"}]
    /\ said' = [said EXCEPT ![r] = "exit"]
    /\ UNCHANGED <<open, stopped, message, asked, conn, ending, told, late, listed>>

Ended(r) == IF Fault = "group_only" THEN alive[r] \cap {"away"} ELSE {}

Deadline(r) ==
    /\ phase[r] = "running" /\ ~ending[r]
    /\ phase' = [phase EXCEPT ![r] = "ended"]
    /\ alive' = [alive EXCEPT ![r] = Ended(r)]
    /\ said' = [said EXCEPT ![r] = "timeout"]
    /\ UNCHANGED <<open, stopped, message, asked, conn, ending, told, late, listed>>

\* The worker of a command whose call ended first: every process of it goes.
End(r) ==
    /\ phase[r] = "running" /\ ending[r]
    /\ phase' = [phase EXCEPT ![r] = "ended"]
    /\ alive' = [alive EXCEPT ![r] = Ended(r)]
    /\ UNCHANGED <<open, stopped, message, asked, conn, ending, said, told, late, listed>>

\* The harness gives one call up (notifications/cancelled).
GiveUp(r) ==
    /\ Undecided(r)
    /\ Decide({r}, "interrupted")
    /\ UNCHANGED <<open, stopped, message, asked, conn, alive, told, late, listed>>

Message(v) ==
    /\ message /= v
    /\ message' = v
    /\ UNCHANGED <<open, stopped, callVars>>

\* Each time round the loop: a message that waits behind a call of the harness's own ends the session's calls. A
\* sub-agent's alone holds nothing up.
Look ==
    /\ LET held == \E r \in Calls : listed[r] /\ conn[r] = 1 IN
       Decide(IF message /\ held THEN {r \in Calls : Undecided(r)} ELSE {}, "interrupted")
    /\ UNCHANGED <<open, stopped, message, asked, conn, alive, told, late, listed>>

Stop ==
    /\ ~stopped
    /\ stopped' = TRUE
    /\ Decide({r \in Calls : Undecided(r)}, "stopped")
    /\ UNCHANGED <<open, message, asked, conn, alive, told, late, listed>>

Resume ==
    /\ stopped
    /\ stopped' = FALSE
    /\ UNCHANGED <<open, message, callVars>>

\* The loop gives every answer there is.
Owed(r) == said[r] \notin {"none", "dropped"} /\ told[r] = 0
Deliver ==
    /\ told' = [r \in Calls |-> IF Owed(r) THEN 1 ELSE told[r]]
    /\ late' = (late \/ \E r \in Calls : Owed(r) /\ ~open[conn[r]])
    /\ listed' = [r \in Calls |-> listed[r] /\ ~Owed(r)]
    /\ UNCHANGED <<open, stopped, message, asked, conn, phase, ending, alive, said>>

Next ==
    \/ \E c \in Conns : Open(c) \/ Close(c) \/ Ask(c)
    \/ \E r \in Calls : Begin(r) \/ Exit(r) \/ Deadline(r) \/ End(r) \/ GiveUp(r) \/ \E k \in Kinds : Fork(r, k)
    \/ \E v \in BOOLEAN : Message(v)
    \/ Look \/ Stop \/ Resume \/ Deliver

Spec == Init /\ [][Next]_vars
\* The workers and the loop go on; commands need not.
Live == Spec /\ \A r \in Calls : WF_vars(End(r)) /\ WF_vars(Deliver)

TypeOK ==
    /\ open \in [Conns -> BOOLEAN] /\ stopped \in BOOLEAN /\ message \in BOOLEAN /\ late \in BOOLEAN
    /\ asked \in 0..MaxCalls
    /\ conn \in [Calls -> 0..2]
    /\ phase \in [Calls -> {"unused", "queued", "running", "ended"}]
    /\ ending \in [Calls -> BOOLEAN] /\ listed \in [Calls -> BOOLEAN]
    /\ alive \in [Calls -> SUBSET Kinds]
    /\ said \in [Calls -> {"none", "exit", "timeout", "interrupted", "stopped", "dropped"}]
    /\ told \in [Calls -> 0..2]

AtMostOneAnswer == \A r \in Calls : told[r] <= 1
NoAnswerAfterClose == ~late
\* Nothing of a command outlives it, but what left the group of one that ended by itself.
NothingLeft == \A r \in Calls : phase[r] = "ended" => alive[r] \subseteq (IF said[r] = "exit" \/ (said[r] = "dropped" /\ ~ending[r]) THEN {"away"} ELSE {})
\* The person's stop: nothing of the AI's runs on but what is being ended.
NoneRunsStopped == stopped => \A r \in Calls : phase[r] \in {"queued", "running"} => ending[r] \/ said[r] /= "none"
\* The list holds the calls whose answer is owed, and no other.
ListedIsOwed == \A r \in Calls : listed[r] <=> (phase[r] /= "unused" /\ told[r] = 0 /\ said[r] /= "dropped")

\* A command whose call ended is ended; an answer decided is given or dropped.
EndedInTheEnd == \A r \in Calls : ending[r] ~> phase[r] = "ended"
AnsweredInTheEnd == \A r \in Calls : Owed(r) ~> (told[r] = 1 \/ said[r] = "dropped")
=============================================================================
