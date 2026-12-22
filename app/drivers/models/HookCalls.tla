------------------------------ MODULE HookCalls ------------------------------
(***************************************************************************)
(* The admin AI's shell guards: the life of a PreToolUse hook call Claude  *)
(* waits on (app/drivers/hook_calls.h HookCallLedger, the session manager's *)
(* dispatch_hook_calls and answer_hook_call, the engine's judgement off the *)
(* loop in app/engine/admin_guard_jobs.cpp).                                *)
(*                                                                         *)
(* A driver launch asks calls by request id; each new call is handed to    *)
(* the judge, whose judgement comes back later (the coordinator's jobs,    *)
(* modelled as a set of judgements in flight, each answered once). A      *)
(* launch ends (stopped, crashed) or a new one begins at any time; the     *)
(* judgements of an earlier launch are still in flight then.               *)
(*                                                                         *)
(* What must hold: an answer is written only to the launch that asked     *)
(* (OnlyToAsker), a call is answered at most once (AnsweredLeavesPending,  *)
(* AtMostOnce), a call waiting on its answer always has a judgement in     *)
(* flight (PendingHasJudgement: none waits forever), only the running      *)
(* launch's calls wait (PendingIsCurrent), and every call is settled       *)
(* (EveryCallSettled, under fairness of the judge).                        *)
(*                                                                         *)
(* Fault is "none" for the code; the reversed witnesses set one of the    *)
(* ledger's own faults (HookCallLedger::Faults) and must be refused:       *)
(*   "anylaunch"  an answer goes to whichever launch runs now;             *)
(*   "keepold"    a new launch keeps the old one's unanswered calls;       *)
(*   "twice"      an answered call stays pending.                          *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Reqs, MaxLaunch, Fault

ASSUME Fault \in {"none", "anylaunch", "keepold", "twice"}

VARIABLES launch, running, pending, answered, jobs, writes, last

vars == <<launch, running, pending, answered, jobs, writes, last>>

Calls == (1..MaxLaunch) \X Reqs

TypeOK ==
    /\ launch \in 0..MaxLaunch
    /\ running \in BOOLEAN
    /\ pending \subseteq Calls
    /\ answered \subseteq Calls
    /\ jobs \subseteq Calls
    /\ writes \in [Calls -> Nat]
    /\ last \in {"none", "wrote", "dropped", "crossed"}

Init ==
    /\ launch = 0
    /\ running = FALSE
    /\ pending = {}
    /\ answered = {}
    /\ jobs = {}
    /\ writes = [c \in Calls |-> 0]
    /\ last = "none"

\* begin_launch: a new driver. The ledger keeps ids only, so a kept call is the new launch's by its id.
Start ==
    /\ launch < MaxLaunch
    /\ launch' = launch + 1
    /\ running' = TRUE
    /\ pending' = IF Fault = "keepold" THEN {<<launch + 1, c[2]>> : c \in pending} ELSE {}
    /\ answered' = {}
    /\ last' = "none"
    /\ UNCHANGED <<jobs, writes>>

\* end_launch: the driver stopped or crashed.
End ==
    /\ running
    /\ running' = FALSE
    /\ pending' = {}
    /\ answered' = {}
    /\ last' = "none"
    /\ UNCHANGED <<launch, jobs, writes>>

\* receive true: a new call of the running launch, handed to the judge.
Receive(r) ==
    /\ running
    /\ <<launch, r>> \notin pending
    /\ <<launch, r>> \notin answered
    /\ pending' = pending \cup {<<launch, r>>}
    /\ jobs' = jobs \cup {<<launch, r>>}
    /\ last' = "none"
    /\ UNCHANGED <<launch, running, answered, writes>>

\* receive false: no launch runs, or the launch asked this id already. Nothing changes, nothing is judged.
Duplicate(r) ==
    /\ \/ ~running
       \/ <<launch, r>> \in pending
       \/ <<launch, r>> \in answered
    /\ last' = "none"
    /\ UNCHANGED <<launch, running, pending, answered, jobs, writes>>

\* A judgement of launch l's call r comes back (answer_hook_call): written when the launch that asked still runs
\* and the call waits; else dropped.
Judge(l, r) ==
    /\ <<l, r>> \in jobs
    /\ jobs' = jobs \ {<<l, r>>}
    /\ LET ok == running /\ (l = launch \/ Fault = "anylaunch") /\ <<launch, r>> \in pending
       IN IF ok
          THEN /\ pending' = IF Fault = "twice" THEN pending ELSE pending \ {<<launch, r>>}
               /\ answered' = answered \cup {<<launch, r>>}
               /\ writes' = [writes EXCEPT ![<<launch, r>>] = @ + 1]
               /\ last' = IF l = launch THEN "wrote" ELSE "crossed"
          ELSE /\ last' = "dropped"
               /\ UNCHANGED <<pending, answered, writes>>
    /\ UNCHANGED <<launch, running>>

JudgeAny == \E c \in jobs : Judge(c[1], c[2])

Next ==
    \/ Start
    \/ End
    \/ \E r \in Reqs : Receive(r) \/ Duplicate(r)
    \/ JudgeAny

Spec == Init /\ [][Next]_vars /\ WF_vars(JudgeAny)

OnlyToAsker == last /= "crossed"
AtMostOnce == \A c \in Calls : writes[c] <= 1
AnsweredLeavesPending == pending \cap answered = {}
PendingHasJudgement == pending \subseteq jobs
PendingIsCurrent == \A c \in pending : running /\ c[1] = launch

EveryCallSettled == \A c \in Calls : (c \in pending) ~> (c \notin pending)
=============================================================================
