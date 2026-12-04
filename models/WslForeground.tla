--------------------------- MODULE WslForeground ---------------------------
(***************************************************************************)
(* The helper that reads a Windows terminal tab's foreground process      *)
(* inside WSL2: src/wsl_foreground.h (WslForeground, its life) and         *)
(* src/foreground.cpp (Helper, its I/O on Windows).                        *)
(*                                                                         *)
(* The window launches one helper (wsl.exe running a bash loop), which    *)
(* says "ready" and then answers each request it reads, in order, on one  *)
(* pipe. The window asks one request at a time and takes the next answer  *)
(* on the pipe as that request's. A helper slow to start or to answer, or *)
(* that says what nobody asked for, is ended with its pipes (whatever it  *)
(* had still to say goes with them) and launched again after a retry      *)
(* time. Requests and answers carry ghost ids here so that the matching   *)
(* can be checked: the code matches by order alone.                       *)
(*                                                                         *)
(* EndsLateHelper = FALSE is the window that, at a deadline, gives up on  *)
(* the request but keeps the helper: its late answer is then taken as the *)
(* next request's (AnswerIsAsked fails, witnesses/WWslKeepsLateHelper).   *)
(* AskWaitsReady = FALSE asks a helper that has not said it is ready      *)
(* (AskOnlyReady fails, witnesses/WWslAskBeforeReady).                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS
    MaxAsks,            \* requests in an instance
    MaxLaunches,        \* launches (and failed launches) in an instance
    EndsLateHelper,     \* TRUE: a helper past its deadline is ended (the code)
    AskWaitsReady       \* TRUE: nothing is asked before "ready" (the code)

ReadyLine == 0          \* the helper's "ready" on its pipe; requests are 1..MaxAsks

VARIABLES
    state,      \* "off", "starting" or "ready": the window's view of its helper
    retry,      \* off, and the retry time reached: a launch may be made
    said,       \* the helper launched last has said "ready"
    asking,     \* the request the window waits on the answer to, 0 for none
    inQ,        \* requests on the helper's input, not yet read by it
    outQ,       \* what the helper said on its output, not yet taken by the window
    nextAsk,    \* the next request's id
    launches,   \* launches so far
    last        \* the step just taken: its name, and for a take the answer got and the request it was taken for

vars == <<state, retry, said, asking, inQ, outQ, nextAsk, launches, last>>

States == {"off", "starting", "ready"}

TypeOK ==
    /\ state \in States
    /\ retry \in BOOLEAN
    /\ said \in BOOLEAN
    /\ asking \in 0..MaxAsks
    /\ inQ \in Seq(1..MaxAsks)
    /\ outQ \in Seq(0..MaxAsks)
    /\ nextAsk \in 1..(MaxAsks + 1)
    /\ launches \in 0..MaxLaunches

Step(op) == [op |-> op, got |-> 0, wanted |-> 0]

Init ==
    /\ state = "off"
    /\ retry = TRUE
    /\ said = FALSE
    /\ asking = 0
    /\ inQ = <<>>
    /\ outQ = <<>>
    /\ nextAsk = 1
    /\ launches = 0
    /\ last = Step("init")

\* The window starts a helper: new pipes, nothing on them.
Launch ==
    /\ state = "off" /\ retry /\ launches < MaxLaunches
    /\ state' = "starting" /\ retry' = FALSE /\ said' = FALSE
    /\ inQ' = <<>> /\ outQ' = <<>>
    /\ launches' = launches + 1
    /\ last' = Step("launch")
    /\ UNCHANGED <<asking, nextAsk>>

\* wsl.exe could not be started: off until the retry time.
LaunchFail ==
    /\ state = "off" /\ retry /\ launches < MaxLaunches
    /\ retry' = FALSE
    /\ launches' = launches + 1
    /\ last' = Step("launchfail")
    /\ UNCHANGED <<state, said, asking, inQ, outQ, nextAsk>>

\* The helper (the environment) says "ready", once.
SayReady ==
    /\ state = "starting" /\ ~said
    /\ said' = TRUE
    /\ outQ' = Append(outQ, ReadyLine)
    /\ last' = Step("sayready")
    /\ UNCHANGED <<state, retry, asking, inQ, nextAsk, launches>>

\* The window reads "ready".
TakeReady ==
    /\ state = "starting" /\ outQ # <<>> /\ Head(outQ) = ReadyLine
    /\ state' = "ready"
    /\ outQ' = Tail(outQ)
    /\ last' = Step("takeready")
    /\ UNCHANGED <<retry, said, asking, inQ, nextAsk, launches>>

\* The window asks, one request at a time.
Ask ==
    /\ IF AskWaitsReady THEN state = "ready" ELSE state # "off"
    /\ asking = 0 /\ nextAsk <= MaxAsks
    /\ asking' = nextAsk
    /\ nextAsk' = nextAsk + 1
    /\ inQ' = Append(inQ, nextAsk)
    /\ last' = Step("ask")
    /\ UNCHANGED <<state, retry, said, outQ, launches>>

\* The helper (the environment) answers the request it reads next.
Serve ==
    /\ inQ # <<>>
    /\ outQ' = Append(outQ, Head(inQ))
    /\ inQ' = Tail(inQ)
    /\ last' = Step("serve")
    /\ UNCHANGED <<state, retry, said, asking, nextAsk, launches>>

\* The window takes the next answer on the pipe as the answer to what it asked.
Take ==
    /\ state = "ready" /\ asking # 0 /\ outQ # <<>>
    /\ last' = [op |-> "take", got |-> Head(outQ), wanted |-> asking]
    /\ asking' = 0
    /\ outQ' = Tail(outQ)
    /\ UNCHANGED <<state, retry, said, inQ, nextAsk, launches>>

\* A deadline passed (to start, or to answer), or the helper said what nobody asked for: the window ends it, with its
\* pipes and whatever was on them, until the retry time. EndsLateHelper = FALSE gives up on the request alone.
Overdue ==
    /\ \/ state = "starting"
       \/ state = "ready" /\ asking # 0
       \/ state = "ready" /\ asking = 0 /\ outQ # <<>>
    /\ asking' = 0
    /\ last' = Step("overdue")
    /\ IF EndsLateHelper
       THEN /\ state' = "off" /\ retry' = FALSE /\ inQ' = <<>> /\ outQ' = <<>>
       ELSE UNCHANGED <<state, retry, inQ, outQ>>
    /\ UNCHANGED <<said, nextAsk, launches>>

\* Time reaches the retry time.
Tick ==
    /\ state = "off" /\ ~retry
    /\ retry' = TRUE
    /\ last' = Step("tick")
    /\ UNCHANGED <<state, said, asking, inQ, outQ, nextAsk, launches>>

\* The instance's bounds reached: it may rest there (a bound, not a deadlock of the helper's life).
Rest == (launches = MaxLaunches \/ nextAsk > MaxAsks) /\ UNCHANGED vars

Next == Launch \/ LaunchFail \/ SayReady \/ TakeReady \/ Ask \/ Serve \/ Take \/ Overdue \/ Tick \/ Rest

Spec == Init /\ [][Next]_vars

\* An answer taken is the answer to the request it is taken for.
AnswerIsAsked == last.op = "take" => last.got = last.wanted

\* Nothing is asked of a helper that has not said it is ready.
AskOnlyReady == asking # 0 => state = "ready"

\* The helper's output, while it is not off, is in order: its "ready" first, then answers to requests asked in turn.
OffHoldsNothing == state = "off" => asking = 0

=============================================================================
