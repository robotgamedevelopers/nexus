-------------------------- MODULE EngineHelperCall --------------------------
\* Row 1.5: a helper call from the broker to the pinned program and back (engine/helper_pins.h, walled_runner.cpp).
\* The helper's file may be replaced at any moment; its pin is what it held when the server started (content 0).
\* A call is taken on the engine loop (Submit), checked and started by a worker (Work), and answered on the loop
\* (Drain). Cancel, close and the process group are WalledRunner.tla's.
\*
\* Assumption, stated in helper_pins.h: Work's check and its exec are one step here. The code starts the file by its
\* path directly after checking it, so a process of the server's own login, outside every wall, could still come between.
EXTENDS Integers, Sequences

CONSTANTS
    MaxCalls,   \* calls in all
    Contents,   \* what the helper's file may hold; 0 is what it held at start
    Fault       \* "none" | "check_at_submit" | "check_once" | "answer_twice"

VARIABLES
    file,       \* the file's content now
    next,       \* calls taken so far
    queue,      \* calls waiting for a worker, oldest first
    ready,      \* calls whose work ended, not yet answered, oldest first
    okAtSubmit, \* what a check on the loop would have said (only the check_at_submit fault reads it)
    checked,    \* some check has passed (only the check_once fault reads it)
    ran,        \* the content a call started; -1: it started nothing
    answers     \* answers given to a call

vars == <<file, next, queue, ready, okAtSubmit, checked, ran, answers>>
Calls == 1..MaxCalls
Pin == 0

Init ==
    /\ file = Pin
    /\ next = 0
    /\ queue = <<>>
    /\ ready = <<>>
    /\ okAtSubmit = [c \in Calls |-> FALSE]
    /\ checked = FALSE
    /\ ran = [c \in Calls |-> -1]
    /\ answers = [c \in Calls |-> 0]

Replace(v) ==
    /\ v \in Contents
    /\ file' = v
    /\ UNCHANGED <<next, queue, ready, okAtSubmit, checked, ran, answers>>

Submit ==
    /\ next < MaxCalls
    /\ next' = next + 1
    /\ queue' = Append(queue, next + 1)
    /\ okAtSubmit' = [okAtSubmit EXCEPT ![next + 1] = (file = Pin)]
    /\ UNCHANGED <<file, ready, checked, ran, answers>>

Passes(c) ==
    CASE Fault = "check_at_submit" -> okAtSubmit[c]
      [] Fault = "check_once"      -> checked \/ file = Pin
      [] OTHER                     -> file = Pin

Work ==
    /\ queue # <<>>
    /\ LET c == Head(queue) IN
       /\ queue' = Tail(queue)
       /\ ready' = Append(ready, c)
       /\ checked' = (checked \/ Passes(c))
       /\ ran' = [ran EXCEPT ![c] = IF Passes(c) THEN file ELSE -1]
    /\ UNCHANGED <<file, next, okAtSubmit, answers>>

Drain ==
    /\ ready # <<>>
    /\ LET c == Head(ready) IN
       answers' = [answers EXCEPT ![c] = @ + (IF Fault = "answer_twice" THEN 2 ELSE 1)]
    /\ ready' = Tail(ready)
    /\ UNCHANGED <<file, next, queue, okAtSubmit, checked, ran>>

Next == Submit \/ Work \/ Drain \/ \E v \in Contents : Replace(v)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ file \in Contents
    /\ next \in 0..MaxCalls
    /\ ran \in [Calls -> Contents \cup {-1}]

\* Nothing but the pinned bytes is ever started.
OnlyPinnedRuns == \A c \in Calls : ran[c] \in {-1, Pin}
\* Every call is answered once: none twice, and one that left both queues has its answer.
AnsweredOnce ==
    \A c \in Calls :
        /\ answers[c] <= 1
        /\ (c <= next /\ (\A i \in 1..Len(queue) : queue[i] # c) /\ (\A i \in 1..Len(ready) : ready[i] # c))
               => answers[c] = 1
=============================================================================
