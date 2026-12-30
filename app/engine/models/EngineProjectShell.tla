------------------------- MODULE EngineProjectShell -------------------------
(* The life of the calls that end when the person's message is to run now (app/engine/live_calls.h), for one session of an
   AI: project_shell's (app/engine/project_shell.h) and nexus_ssh's (app/engine/broker_walled_run.h; nexus_github's is one of
   those with no job on a machine). A call is asked over a connection, its command starts, leaves processes and ends, and
   its answer is given or never owed again. Connection 1 is the harness's own; connection 2 is its sub-agents'. On a harness
   whose sub-agents share the first, a call over it may be a sub-agent's (apart).

   A command ends by itself, at its deadline, or because its call ended: the harness gave the call up, its connection
   closed (the driver ended or was restarted), the person stopped the AI, or a message of the person's is to run now: it waits
   behind the turn (message, Look), or the person has it go in (Press). v1 (project_tools.py `shell`) ends the group of one
   that ended by itself, so a process that left the group ("away") stays; every other end takes them all (project_shell.h says
   where the system cannot). `alive` is the walk's stand-in's: that the runner really ends a tree is the functional tests' to
   show.

   What a nexus_ssh call runs here is ssh alone. The command runs on the machine (far), started once at most, and no end of
   the call ends it; an answer to an ended call says that it runs on ("left"), or, when the machine had not said yet, that it
   may ("unsure"). *)
EXTENDS Naturals, FiniteSets

CONSTANTS
    MaxCalls,
    MaxTurns,
    Ssh,    \* the kinds of call there are: a subset of BOOLEAN, whether nexus_ssh's
    Apart,  \* likewise, whether a sub-agent's over the harness's own connection
    Fault  \* "none" | "group_only" | "answer_after_close" | "start_while_stopped" | "never_unlisted" | "ends_far"
           \* | "ends_apart" | "not_said"

Conns == {1, 2}
Calls == 1..MaxCalls
Kinds == {"leader", "group", "away"}

VARIABLES
    open,       \* [Conns -> BOOLEAN]
    stopped,    \* the person stopped the AI
    message,    \* a message of the person's waits behind the turn
    turn,       \* 0..MaxTurns: the open turn
    asked,      \* 0..MaxCalls: the calls so far
    conn,       \* [Calls -> 0..2]
    of,         \* [Calls -> 0..MaxTurns]  the turn it was asked in
    apart,      \* [Calls -> BOOLEAN]  a sub-agent's, over the harness's own connection
    ssh,        \* [Calls -> BOOLEAN]
    far,        \* [Calls -> {"none","runs","ended"}]  its command on the machine
    phase,      \* [Calls -> {"unused","queued","running","ended"}]  the command
    ending,     \* [Calls -> BOOLEAN]  its call ended first: the command is being ended
    alive,      \* [Calls -> SUBSET Kinds]
    said,       \* [Calls -> Words]  how the call was decided
    told,       \* [Calls -> 0..2]  the answers given
    late,       \* an answer was given on a closed connection
    listed,     \* [Calls -> BOOLEAN]  the call stands in the list
    wronged     \* the person's message ended a call it did not wait behind

Words == {"none", "exit", "timeout", "interrupted", "left", "unsure", "stopped", "dropped"}

callVars == <<asked, conn, of, apart, ssh, far, phase, ending, alive, said, told, late, listed, wronged>>
vars == <<open, stopped, message, turn, callVars>>
fixed == <<conn, of, apart, ssh>>

Undecided(r) == phase[r] \in {"queued", "running"} /\ said[r] = "none"

Init ==
    /\ open = [c \in Conns |-> FALSE]
    /\ stopped = FALSE
    /\ message = FALSE
    /\ turn = 0
    /\ asked = 0
    /\ conn = [r \in Calls |-> 0]
    /\ of = [r \in Calls |-> 0]
    /\ apart = [r \in Calls |-> FALSE]
    /\ ssh = [r \in Calls |-> FALSE]
    /\ far = [r \in Calls |-> "none"]
    /\ phase = [r \in Calls |-> "unused"]
    /\ ending = [r \in Calls |-> FALSE]
    /\ alive = [r \in Calls |-> {}]
    /\ said = [r \in Calls |-> "none"]
    /\ told = [r \in Calls |-> 0]
    /\ late = FALSE
    /\ listed = [r \in Calls |-> FALSE]
    /\ wronged = FALSE

\* The calls of `S` are decided as `how`: a command not begun never will, one that runs is being ended.
Word(r, how) == IF how = "interrupted" /\ ssh[r] /\ phase[r] = "running" /\ Fault /= "not_said"
                THEN IF far[r] = "none" THEN "unsure" ELSE "left" ELSE how
Decide(S, how) ==
    /\ said' = [r \in Calls |-> IF r \in S THEN Word(r, how) ELSE said[r]]
    /\ phase' = [r \in Calls |-> IF r \in S /\ phase[r] = "queued" THEN "ended" ELSE phase[r]]
    /\ ending' = [r \in Calls |-> ending[r] \/ (r \in S /\ phase[r] = "running")]
    /\ far' = [r \in Calls |-> IF r \in S /\ Fault = "ends_far" /\ far[r] = "runs" THEN "ended" ELSE far[r]]

Open(c) ==
    /\ ~open[c]
    /\ open' = [open EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<stopped, message, turn, callVars>>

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
    /\ UNCHANGED <<stopped, message, turn, asked, fixed, far, alive, told, late, wronged>>

\* A call: refused at once while the AI is stopped, told of the message at once while one waits, else submitted.
Ask(c, isSsh, isApart) ==
    /\ open[c]
    /\ asked < MaxCalls
    /\ isApart => c = 1
    /\ asked' = asked + 1
    /\ LET r == asked + 1
           now == IF message /\ c = 1 THEN "interrupted"
                  ELSE IF stopped /\ Fault /= "start_while_stopped" THEN "stopped" ELSE "none" IN
       /\ conn' = [conn EXCEPT ![r] = c]
       /\ of' = [of EXCEPT ![r] = turn]
       /\ apart' = [apart EXCEPT ![r] = isApart]
       /\ ssh' = [ssh EXCEPT ![r] = isSsh]
       /\ said' = [said EXCEPT ![r] = now]
       /\ told' = [told EXCEPT ![r] = IF now = "none" THEN 0 ELSE 1]
       /\ phase' = [phase EXCEPT ![r] = IF now = "none" THEN "queued" ELSE "ended"]
       /\ listed' = [listed EXCEPT ![r] = now = "none"]
    /\ UNCHANGED <<open, stopped, message, turn, far, ending, alive, late, wronged>>

Begin(r) ==
    /\ phase[r] = "queued"
    /\ phase' = [phase EXCEPT ![r] = "running"]
    /\ alive' = [alive EXCEPT ![r] = {"leader"}]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, far, ending, said, told, late, listed, wronged>>

\* The machine says that the command of a nexus_ssh call runs there.
Starts(r) ==
    /\ phase[r] = "running" /\ ~ending[r] /\ ssh[r] /\ far[r] = "none"
    /\ far' = [far EXCEPT ![r] = "runs"]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, phase, ending, alive, said, told, late, listed, wronged>>

Fork(r, k) ==
    /\ phase[r] = "running" /\ ~ending[r] /\ ~ssh[r]
    /\ k \in {"group", "away"} \ alive[r]
    /\ alive' = [alive EXCEPT ![r] = @ \cup {k}]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, far, phase, ending, said, told, late, listed, wronged>>

\* The command ends by itself: its group goes with it, as in v1. One on a machine says there that it has.
Exit(r) ==
    /\ phase[r] = "running" /\ ~ending[r]
    /\ phase' = [phase EXCEPT ![r] = "ended"]
    /\ alive' = [alive EXCEPT ![r] = @ \cap {"away"}]
    /\ far' = [far EXCEPT ![r] = IF ssh[r] THEN "ended" ELSE @]
    /\ said' = [said EXCEPT ![r] = "exit"]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, ending, told, late, listed, wronged>>

Ended(r) == IF Fault = "group_only" THEN alive[r] \cap {"away"} ELSE {}

Deadline(r) ==
    /\ phase[r] = "running" /\ ~ending[r]
    /\ phase' = [phase EXCEPT ![r] = "ended"]
    /\ alive' = [alive EXCEPT ![r] = Ended(r)]
    /\ said' = [said EXCEPT ![r] = "timeout"]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, far, ending, told, late, listed, wronged>>

\* The worker of a command whose call ended first: every process of it goes.
End(r) ==
    /\ phase[r] = "running" /\ ending[r]
    /\ phase' = [phase EXCEPT ![r] = "ended"]
    /\ alive' = [alive EXCEPT ![r] = Ended(r)]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, far, ending, said, told, late, listed, wronged>>

\* The harness gives one call up (notifications/cancelled).
GiveUp(r) ==
    /\ Undecided(r)
    /\ Decide({r}, "interrupted")
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, alive, told, late, listed, wronged>>

Message(v) ==
    /\ message /= v
    /\ message' = v
    /\ UNCHANGED <<open, stopped, turn, callVars>>

NewTurn ==
    /\ turn < MaxTurns
    /\ turn' = turn + 1
    /\ UNCHANGED <<open, stopped, message, callVars>>

\* The person's message ends the AI's own calls, and with them its sub-agents' of the same turn over their connection. A
\* sub-agent's alone holds nothing up.
Own(r) == conn[r] = 1 /\ ~apart[r]
Beside(r) == conn[r] = 2 /\ of[r] = turn
ForMessage(go) ==
    LET held == \E r \in Calls : listed[r] /\ (Own(r) \/ Fault = "ends_apart")
        S == IF go /\ held THEN {r \in Calls : Undecided(r) /\ (Own(r) \/ Beside(r) \/ Fault = "ends_apart")} ELSE {} IN
    /\ Decide(S, "interrupted")
    /\ wronged' = (wronged \/ \E r \in S : apart[r] \/ (conn[r] = 2 /\ ~\E o \in Calls : listed[o] /\ Own(o)))
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, alive, told, late, listed>>
\* Each time round the loop.
Look == ForMessage(message)
\* The person has a message go in now, on a harness that takes one while it works.
Press == ForMessage(TRUE)

Stop ==
    /\ ~stopped
    /\ stopped' = TRUE
    /\ Decide({r \in Calls : Undecided(r)}, "stopped")
    /\ UNCHANGED <<open, message, turn, asked, fixed, alive, told, late, listed, wronged>>

Resume ==
    /\ stopped
    /\ stopped' = FALSE
    /\ UNCHANGED <<open, message, turn, callVars>>

\* The loop gives every answer there is.
Owed(r) == said[r] \notin {"none", "dropped"} /\ told[r] = 0
Deliver ==
    /\ told' = [r \in Calls |-> IF Owed(r) THEN 1 ELSE told[r]]
    /\ late' = (late \/ \E r \in Calls : Owed(r) /\ ~open[conn[r]])
    /\ listed' = [r \in Calls |-> listed[r] /\ ~Owed(r)]
    /\ UNCHANGED <<open, stopped, message, turn, asked, fixed, far, phase, ending, alive, said, wronged>>

Next ==
    \/ \E c \in Conns : Open(c) \/ Close(c) \/ \E s \in Ssh, a \in Apart : Ask(c, s, a)
    \/ \E r \in Calls : Begin(r) \/ Starts(r) \/ Exit(r) \/ Deadline(r) \/ End(r) \/ GiveUp(r) \/ \E k \in Kinds : Fork(r, k)
    \/ \E v \in BOOLEAN : Message(v)
    \/ NewTurn \/ Look \/ Press \/ Stop \/ Resume \/ Deliver

Spec == Init /\ [][Next]_vars
\* The workers and the loop go on; commands need not.
Live == Spec /\ \A r \in Calls : WF_vars(End(r)) /\ WF_vars(Deliver)

TypeOK ==
    /\ open \in [Conns -> BOOLEAN] /\ stopped \in BOOLEAN /\ message \in BOOLEAN /\ late \in BOOLEAN
    /\ turn \in 0..MaxTurns /\ wronged \in BOOLEAN
    /\ asked \in 0..MaxCalls
    /\ conn \in [Calls -> 0..2] /\ of \in [Calls -> 0..MaxTurns]
    /\ apart \in [Calls -> BOOLEAN] /\ ssh \in [Calls -> BOOLEAN]
    /\ far \in [Calls -> {"none", "runs", "ended"}]
    /\ phase \in [Calls -> {"unused", "queued", "running", "ended"}]
    /\ ending \in [Calls -> BOOLEAN] /\ listed \in [Calls -> BOOLEAN]
    /\ alive \in [Calls -> SUBSET Kinds]
    /\ said \in [Calls -> Words]
    /\ told \in [Calls -> 0..2]

AtMostOneAnswer == \A r \in Calls : told[r] <= 1
NoAnswerAfterClose == ~late
\* Nothing of a command outlives it, but what left the group of one that ended by itself.
NothingLeft == \A r \in Calls : phase[r] = "ended" => alive[r] \subseteq (IF said[r] = "exit" \/ (said[r] = "dropped" /\ ~ending[r]) THEN {"away"} ELSE {})
\* The person's stop: nothing of the AI's runs on but what is being ended.
NoneRunsStopped == stopped => \A r \in Calls : phase[r] \in {"queued", "running"} => ending[r] \/ said[r] /= "none"
\* The list holds the calls whose answer is owed, and no other.
ListedIsOwed == \A r \in Calls : listed[r] <=> (phase[r] /= "unused" /\ told[r] = 0 /\ said[r] /= "dropped")
\* No end of a call ends its command on the machine: only that itself does.
FarRunsOn == \A r \in Calls : far[r] = "ended" => said[r] \in {"exit", "dropped"}
\* An AI whose call was ended knows of what it left there.
FarIsSaid == \A r \in Calls : (ssh[r] /\ said[r] = "interrupted") => (far[r] = "none" /\ ~ending[r])
\* A message ends no sub-agent's work it does not wait behind.
NoneWronged == ~wronged

\* A command whose call ended is ended; an answer decided is given or dropped.
EndedInTheEnd == \A r \in Calls : ending[r] ~> phase[r] = "ended"
AnsweredInTheEnd == \A r \in Calls : Owed(r) ~> (told[r] = 1 \/ said[r] = "dropped")
=============================================================================
