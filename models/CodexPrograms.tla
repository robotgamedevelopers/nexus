---------------------------- MODULE CodexPrograms ----------------------------
\* The AI's own background programs the rpc driver counts on a Codex app server (backends.codex_programs,
\* driver.Turn.program; docs/driver-protocol.md, child-agents): a command Codex's shell (exec_command) runs on past its
\* call's yield counts as one more agent working, from the moment the driver can know its call returned to its end.
\*
\* Codex writes every command the same way, a commandExecution item at item/started (inProgress) and again at
\* item/completed when it ends; nothing marks the yield itself. A command ends within its call (almost all do, in
\* milliseconds), or its call returns with it still running (yielded) and it ends later, after the turn's end if it
\* outlives it. The model of the thread samples again only once every call of its last response has its answer, and
\* only then starts its next item (reasoning, or its message); a thread's turn ends the same way. So the driver counts a
\* command once its thread's next step (sampled) or the thread's turn end is read while the command is still in its
\* call, and stops counting it at its item/completed. Threads are independent: one's step says nothing of another's
\* calls. The notifications reach the driver in order.
\*
\* Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar for a few frames". The driver before this model
\* counted every command from its item/started (WCodexProgramsAtStart): a cell at the strip's right end for each command
\* Stella ran, for the milliseconds it ran. ForegroundNeverCounted rejects it.
\*
\* Bound to the code by drivers/rpc/codex_programs_walk.py (CodexProgramsTrace.tla).
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Threads, PerThread, MaxSteps, MaxQueue

Cmds == Threads \X (1..PerThread)

VARIABLES
    phase,      \* each command: "none" (not started), "call" (in its call), "bg" (its call returned, running), "ended"
    yielded,    \* the commands whose call returned while they ran (ghost: what the driver may count)
    hq,         \* Codex's notifications to the driver, in order
    calls,      \* the driver's commands still in their call (CodexAgents.calls)
    counted,    \* the driver's background programs (Turn.programs)
    steps       \* steps taken (bounds the state space)

vars == <<phase, yielded, hq, calls, counted, steps>>

Init ==
    /\ phase = [c \in Cmds |-> "none"] /\ yielded = {} /\ hq = <<>> /\ calls = {} /\ counted = {} /\ steps = 0

Note(kind, c, t) == [kind |-> kind, c |-> c, t |-> t]
NoCmd == <<"", 0>>

Tick == steps < MaxSteps /\ steps' = steps + 1

\* A notification written, while fewer than MaxQueue wait (bounds the state space; the driver reads them as they come).
Writes == Len(hq) < MaxQueue

\* The thread's model calls exec_command: Codex starts the command and writes its item/started.
Begin(c) ==
    /\ Tick /\ Writes /\ phase[c] = "none"
    /\ phase' = [phase EXCEPT ![c] = "call"] /\ hq' = Append(hq, Note("start", c, c[1]))
    /\ UNCHANGED <<yielded, calls, counted>>

\* The command ends, within its call or after it returned: Codex writes its item/completed.
End(c) ==
    /\ Tick /\ Writes /\ phase[c] \in {"call", "bg"}
    /\ phase' = [phase EXCEPT ![c] = "ended"] /\ hq' = Append(hq, Note("end", c, c[1]))
    /\ UNCHANGED <<yielded, calls, counted>>

\* The call's yield passes with the command running: the call returns its session. Codex writes nothing.
Yield(c) ==
    /\ Tick /\ phase[c] = "call"
    /\ phase' = [phase EXCEPT ![c] = "bg"] /\ yielded' = yielded \cup {c}
    /\ UNCHANGED <<hq, calls, counted>>

\* Every call of the thread's last response has its answer: its model samples again (a reasoning or agentMessage item
\* starts), or its turn ends (turn/completed).
Step(t, kind) ==
    /\ Tick /\ Writes /\ \A c \in Cmds : c[1] = t => phase[c] # "call"
    /\ hq' = Append(hq, Note(kind, NoCmd, t))
    /\ UNCHANGED <<phase, yielded, calls, counted>>

Harness ==
    \/ \E c \in Cmds : Begin(c) \/ End(c) \/ Yield(c)
    \/ \E t \in Threads, kind \in {"sampled", "turnend"} : Step(t, kind)

\* The driver reads the next notification (codex_programs).
Read ==
    /\ hq # <<>>
    /\ LET m == Head(hq) IN
       CASE m.kind = "start" -> calls' = calls \cup {m.c} /\ UNCHANGED counted
         [] m.kind = "end"   -> calls' = calls \ {m.c} /\ counted' = counted \ {m.c}
         [] OTHER            -> LET mine == {c \in calls : c[1] = m.t} IN
                                calls' = calls \ mine /\ counted' = counted \cup mine
    /\ hq' = Tail(hq)
    /\ UNCHANGED <<phase, yielded, steps>>

Next == Harness \/ Read

Spec == Init /\ [][Next]_vars /\ WF_vars(Read)

\* The spec's safety part, which a finite trace can meet (CodexProgramsTrace.tla).
SafeSpec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in [Cmds -> {"none", "call", "bg", "ended"}] /\ yielded \subseteq Cmds
    /\ calls \subseteq Cmds /\ counted \subseteq Cmds /\ steps \in 0..MaxSteps /\ Len(hq) <= MaxQueue

\* No command is counted before its call returned: a command that ends within its call is never a cell.
ForegroundNeverCounted == counted \subseteq yielded

\* What the driver counts is a command still running, or one whose end is still on its way.
Unread(kind) == {hq[j].c : j \in {k \in DOMAIN hq : hq[k].kind = kind}}
NoneLeftOver == counted \subseteq {c \in Cmds : phase[c] = "bg"} \cup Unread("end")

\* Once every notification is read, every command running past its call is counted, but one whose call returned with
\* no step of its thread since (the driver cannot know yet; the thread's next step or turn end tells it).
Quiet == hq = <<>>
CountsTheBackground ==
    Quiet => \A c \in Cmds : phase[c] = "bg" => c \in counted \/ c \in calls

\* And the count settles: a program counted is uncounted once its end is read.
Settles == \A c \in Cmds : [](c \in counted => <>(c \notin counted \/ phase[c] = "bg"))

\* Reversed witness: the driver before this model, which counted every command from its item/started.
ReadAtStart ==
    /\ hq # <<>>
    /\ LET m == Head(hq) IN
       CASE m.kind = "start" -> calls' = calls /\ counted' = counted \cup {m.c}
         [] m.kind = "end"   -> calls' = calls /\ counted' = counted \ {m.c}
         [] OTHER            -> UNCHANGED <<calls, counted>>
    /\ hq' = Tail(hq)
    /\ UNCHANGED <<phase, yielded, steps>>
AtStartSpec == Init /\ [][Harness \/ ReadAtStart]_vars
=============================================================================
