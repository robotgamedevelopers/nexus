----------------------------- MODULE SignInRun -----------------------------
(***************************************************************************)
(* The runs of the providers' own sign-ins (app/engine/sign_in_runner.h    *)
(* SignInRunner) between the desk that orders them (app/signin/signin.h,   *)
(* whose own model is app/signin/models/SignIn.tla) and the programs that  *)
(* do them off the loop.                                                   *)
(*                                                                         *)
(* The desk has one live flow per account, and starts and stops programs   *)
(* without waiting for them: a stopped one takes a while to end, and may   *)
(* have finished its login at that very moment. So a start may find the    *)
(* last program still there: it waits for it, in `wait`. A login that is   *)
(* there is always told, whoever's flow it was.                            *)
(*                                                                         *)
(*   flow, st   the account's live flow: its id, and needed (offered),     *)
(*              running or cancelling (stopped, its end awaited)           *)
(*   run, out   the flow the last program was started for, 0 when it has   *)
(*              been heard; and "busy", or how it ended: "in" or "no"      *)
(*   wait       the flow whose start waits for that, or 0                  *)
(*   never      the flow stopped before it started, or 0: told as ended    *)
(*   there      a good login is in the account's home (or the vault)       *)
(*   signed     the hub holds the account signed in                        *)
(*   programs   ghost: how many of the account's programs run              *)
(*                                                                         *)
(* Fault names a reversed witness: "eager" starts beside a program that    *)
(* still ends; "forget" drops a waiting start that is stopped, and says    *)
(* nothing; "deaf" lets a login finished after its flow go untold.         *)
(*                                                                         *)
(* SignInRunTrace.tla binds the code: app/tests/sign_in_run_walk.cpp.      *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Accounts, MaxFlow, Fault

VARIABLES next, flow, st, run, out, wait, never, there, signed, programs
vars == <<next, flow, st, run, out, wait, never, there, signed, programs>>

Ids == 0..MaxFlow

Init ==
    /\ next = 1 /\ flow = [a \in Accounts |-> 0] /\ st = [a \in Accounts |-> "none"]
    /\ run = [a \in Accounts |-> 0] /\ out = [a \in Accounts |-> "busy"] /\ wait = [a \in Accounts |-> 0]
    /\ never = [a \in Accounts |-> 0] /\ there = [a \in Accounts |-> TRUE] /\ signed = [a \in Accounts |-> TRUE]
    /\ programs = [a \in Accounts |-> 0]

\* The account's driver is refused: its login is no good, and a sign-in is offered unless one is live.
Refuse(a) ==
    /\ there' = [there EXCEPT ![a] = FALSE] /\ signed' = [signed EXCEPT ![a] = FALSE]
    /\ IF flow[a] = 0
       THEN next <= MaxFlow /\ next' = next + 1 /\ flow' = [flow EXCEPT ![a] = next] /\ st' = [st EXCEPT ![a] = "needed"]
       ELSE UNCHANGED <<next, flow, st>>
    /\ out[a] # "in"        \* a login finished and not yet heard is newer than the refusal: the walk hears it first
    /\ UNCHANGED <<run, out, wait, never, programs>>

\* A window claims the offer: the desk starts a program for it.
Claim(a) ==
    /\ st[a] = "needed" /\ st' = [st EXCEPT ![a] = "running"]
    /\ IF run[a] = 0 \/ Fault = "eager"
       THEN run' = [run EXCEPT ![a] = flow[a]] /\ out' = [out EXCEPT ![a] = "busy"]
            /\ programs' = [programs EXCEPT ![a] = @ + 1] /\ UNCHANGED wait
       ELSE wait' = [wait EXCEPT ![a] = flow[a]] /\ UNCHANGED <<run, out, programs>>
    /\ UNCHANGED <<next, flow, never, there, signed>>

\* The desk's order to stop: a start that waits never happens, and that is told; a program is told to end.
Stop(a) == /\ wait' = [wait EXCEPT ![a] = 0]
           /\ never' = [never EXCEPT ![a] = IF wait[a] # 0 /\ Fault # "forget" THEN wait[a] ELSE @]

\* The person cancels: the flow holds the account until its program has ended.
Cancel(a) ==
    /\ st[a] = "running" /\ st' = [st EXCEPT ![a] = "cancelling"] /\ Stop(a)
    /\ UNCHANGED <<next, flow, run, out, there, signed, programs>>

\* The deadline: the flow is over at once, and a new sign-in is offered.
Expire(a) ==
    /\ st[a] = "running" /\ next <= MaxFlow
    /\ flow' = [flow EXCEPT ![a] = next] /\ next' = next + 1 /\ st' = [st EXCEPT ![a] = "needed"] /\ Stop(a)
    /\ UNCHANGED <<run, out, there, signed, programs>>

\* The program ends, off the loop: with a login, which a stopped one may just have finished, or without.
Finish(a, o) ==
    /\ run[a] # 0 /\ out[a] = "busy" /\ out' = [out EXCEPT ![a] = o] /\ programs' = [programs EXCEPT ![a] = @ - 1]
    /\ there' = [there EXCEPT ![a] = @ \/ o = "in"] /\ UNCHANGED <<next, flow, st, run, wait, never, signed>>

\* The loop hears what there is of the account: first of a start that never was, then of a program that ended; and only
\* then does a start that waited happen.
Hear(a) ==
    LET lost == never[a] # 0 /\ never[a] = flow[a] /\ st[a] = "cancelling"
        ended == run[a] # 0 /\ out[a] # "busy"
        in == ended /\ out[a] = "in" /\ (Fault # "deaf" \/ run[a] = flow[a])
        over == lost \/ (ended /\ out[a] = "no" /\ run[a] = flow[a] /\ st[a] \in {"running", "cancelling"})
        goes == ended /\ ~in /\ wait[a] # 0
    IN /\ never[a] # 0 \/ ended
       /\ lost => next <= MaxFlow      \* its end offers a new sign-in, whatever is heard after it
       /\ never' = [never EXCEPT ![a] = 0]
       /\ signed' = [signed EXCEPT ![a] = @ \/ in]
       /\ IF in THEN flow' = [flow EXCEPT ![a] = 0] /\ st' = [st EXCEPT ![a] = "none"] /\ next' = next + (IF lost THEN 1 ELSE 0)
          ELSE IF over /\ ~signed[a]
               THEN next <= MaxFlow /\ flow' = [flow EXCEPT ![a] = next] /\ next' = next + 1 /\ st' = [st EXCEPT ![a] = "needed"]
               ELSE UNCHANGED <<flow, st, next>>
       /\ wait' = [wait EXCEPT ![a] = IF ended THEN 0 ELSE @]
       /\ run' = [run EXCEPT ![a] = IF goes THEN wait[a] ELSE IF ended THEN 0 ELSE @]
       /\ out' = [out EXCEPT ![a] = IF ended THEN "busy" ELSE @]
       /\ programs' = [programs EXCEPT ![a] = IF goes THEN @ + 1 ELSE @]
       /\ UNCHANGED there

Next == \E a \in Accounts : Refuse(a) \/ Claim(a) \/ Cancel(a) \/ Expire(a) \/ Finish(a, "in") \/ Finish(a, "no") \/ Hear(a)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ next \in 1..MaxFlow + 2 /\ flow \in [Accounts -> Ids] /\ st \in [Accounts -> {"none", "needed", "running", "cancelling"}]
    /\ run \in [Accounts -> Ids] /\ out \in [Accounts -> {"busy", "in", "no"}] /\ wait \in [Accounts -> Ids]
    /\ never \in [Accounts -> Ids] /\ there \in [Accounts -> BOOLEAN] /\ signed \in [Accounts -> BOOLEAN]

\* Two of one account's programs never run at once: they would write one home.
OneProgram == \A a \in Accounts : programs[a] <= 1
\* A flow that runs or is being cancelled has a program, a start that waits for one, or an end still to be told: none is
\* left with nothing that would ever end it.
NeverStuck == \A a \in Accounts : st[a] \in {"running", "cancelling"} => flow[a] \in {run[a], wait[a], never[a]}
\* A login that is there is known, once its program has been heard.
LoginTold == \A a \in Accounts : there[a] /\ run[a] = 0 => signed[a]
SignedIsThere == \A a \in Accounts : signed[a] => there[a]
=============================================================================
