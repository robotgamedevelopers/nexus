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
(* Launch numbers come from one counter for the whole session manager     *)
(* (HookLaunchNumbers), never from the session's runtime: Clear is        *)
(* clear_session_context, which replaces the runtime and its ledger whole  *)
(* (the ledger's launch reads 0 again) while judgements of the old launch  *)
(* are still in flight. inc is a ghost, the launch's true identity; a      *)
(* judgement carries the number the code checks and the identity it       *)
(* belongs to, and one written to another identity is "crossed".          *)
(*                                                                         *)
(* Fault is "none" for the code; the reversed witnesses set one of the    *)
(* ledger's own faults (HookCallLedger::Faults), or the counter's, and     *)
(* must be refused:                                                        *)
(*   "anylaunch"  an answer goes to whichever launch runs now;             *)
(*   "keepold"    a new launch keeps the old one's unanswered calls;       *)
(*   "twice"      an answered call stays pending;                          *)
(*   "resetcount" the counter starts again when the runtime is replaced   *)
(*                (a counter kept in the session's runtime, as before).    *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Reqs, MaxLaunch, Fault

ASSUME Fault \in {"none", "anylaunch", "keepold", "twice", "resetcount"}

VARIABLES launch, count, inc, running, pending, answered, jobs, writes, last

vars == <<launch, count, inc, running, pending, answered, jobs, writes, last>>

Calls == (1..MaxLaunch) \X Reqs

TypeOK ==
    /\ launch \in 0..MaxLaunch
    /\ count \in 0..MaxLaunch
    /\ inc \in 0..MaxLaunch
    /\ running \in BOOLEAN
    /\ pending \subseteq Calls
    /\ answered \subseteq Calls
    /\ jobs \subseteq (1..MaxLaunch) \X (1..MaxLaunch) \X Reqs
    /\ writes \in [Calls -> Nat]
    /\ last \in {"none", "wrote", "dropped", "crossed"}

Init ==
    /\ launch = 0
    /\ count = 0
    /\ inc = 0
    /\ running = FALSE
    /\ pending = {}
    /\ answered = {}
    /\ jobs = {}
    /\ writes = [c \in Calls |-> 0]
    /\ last = "none"

\* begin_launch with the manager's next number. The ledger keeps ids only, so a kept call is the new launch's by its id.
Start ==
    /\ inc < MaxLaunch
    /\ count' = count + 1
    /\ launch' = count + 1
    /\ inc' = inc + 1
    /\ running' = TRUE
    /\ pending' = IF Fault = "keepold" THEN {<<count + 1, c[2]>> : c \in pending} ELSE {}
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
    /\ UNCHANGED <<launch, count, inc, jobs, writes>>

\* clear_session_context: the session's runtime, its ledger with it, replaced by a fresh one; its driver ends. The
\* manager's counter goes on.
Clear ==
    /\ running' = FALSE
    /\ launch' = 0
    /\ count' = IF Fault = "resetcount" THEN 0 ELSE count
    /\ pending' = {}
    /\ answered' = {}
    /\ last' = "none"
    /\ UNCHANGED <<inc, jobs, writes>>

\* receive true: a new call of the running launch, handed to the judge.
Receive(r) ==
    /\ running
    /\ <<launch, r>> \notin pending
    /\ <<launch, r>> \notin answered
    /\ pending' = pending \cup {<<launch, r>>}
    /\ jobs' = jobs \cup {<<launch, inc, r>>}
    /\ last' = "none"
    /\ UNCHANGED <<launch, count, inc, running, answered, writes>>

\* receive false: no launch runs, or the launch asked this id already. Nothing changes, nothing is judged.
Duplicate(r) ==
    /\ \/ ~running
       \/ <<launch, r>> \in pending
       \/ <<launch, r>> \in answered
    /\ last' = "none"
    /\ UNCHANGED <<launch, count, inc, running, pending, answered, jobs, writes>>

\* A judgement of call r, asked by the launch numbered l whose identity is k, comes back (answer_hook_call): written
\* when the launch numbered l still runs and the call waits; else dropped. Written to another identity, it crossed.
Judge(l, k, r) ==
    /\ <<l, k, r>> \in jobs
    /\ jobs' = jobs \ {<<l, k, r>>}
    /\ LET ok == running /\ (l = launch \/ Fault = "anylaunch") /\ <<launch, r>> \in pending
       IN IF ok
          THEN /\ pending' = IF Fault = "twice" THEN pending ELSE pending \ {<<launch, r>>}
               /\ answered' = answered \cup {<<launch, r>>}
               /\ writes' = [writes EXCEPT ![<<inc, r>>] = @ + 1]
               /\ last' = IF k = inc THEN "wrote" ELSE "crossed"
          ELSE /\ last' = "dropped"
               /\ UNCHANGED <<pending, answered, writes>>
    /\ UNCHANGED <<launch, count, inc, running>>

JudgeAny == \E j \in jobs : Judge(j[1], j[2], j[3])

Next ==
    \/ Start
    \/ End
    \/ Clear
    \/ \E r \in Reqs : Receive(r) \/ Duplicate(r)
    \/ JudgeAny

Spec == Init /\ [][Next]_vars /\ WF_vars(JudgeAny)

OnlyToAsker == last /= "crossed"
AtMostOnce == \A c \in Calls : writes[c] <= 1
AnsweredLeavesPending == pending \cap answered = {}
PendingHasJudgement == \A c \in pending : <<c[1], inc, c[2]>> \in jobs
PendingIsCurrent == \A c \in pending : running /\ c[1] = launch
\* A running launch's number is its own: no earlier launch had it.
NumberIsIdentity == running => launch = inc

EveryCallSettled == \A c \in Calls : (c \in pending) ~> (c \notin pending)
=============================================================================
