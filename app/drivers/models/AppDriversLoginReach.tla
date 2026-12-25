------------------------ MODULE AppDriversLoginReach ------------------------
(* One session whose harness refuses its login in words that may be the network's (app/drivers/sign_in.cpp ask_login_reach,
   login_cut, retry_login_if_due, login_reach_answer; its start waits in the start gate, start_gate.cpp; v1 drivers/rpc/nexus_rpc/reach.py and Supervisor::owe).

     st   "ok"; "asking": whether the provider's sign-in host answers is being asked; "cut": it does not; "recheck": a cut
          one is asked again
     boot a driver is starting for what waits: its session's request is where the harness refuses the login
     open what opened the turn: "none", the person's "p", another AI's "m"
     q    the prompts that wait; due: the retry's time has come
     said how often the harness itself said it was the network since a turn was answered (kMaxCutsSaid)
     failed  the last start failed, and is not kept: the next prompt tries again
     held the login is believed lost (AppDriversSignIn.tla from there; here all begins again, Reset)

   Fault names a reversed witness: "believe" (the refusal believed before the host was asked), "no-retry" (a cut login never
   asked again), "mail-while-cut" (what is not the person's goes while it is cut). *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue, Fault

VARIABLES st, boot, open, q, due, held, reached, bad, said, failed
vars == <<st, boot, open, q, due, held, reached, bad, said, failed>>
MaxSaid == 3

Init == st = "ok" /\ open = "none" /\ q = <<>> /\ boot = FALSE /\ due = FALSE /\ held = FALSE /\ reached = FALSE /\ bad = FALSE
        /\ said = 0 /\ failed = FALSE

Waits(s) == s # "ok" /\ ~(Fault = "mail-while-cut" /\ s = "cut")
\* With st = s and w waiting, a driver starts for it unless the login's answer is waited for.
Next1(s, w) ==
    /\ st' = s /\ q' = w /\ open' = "none"
    /\ boot' = (w # <<>> /\ ~Waits(s))
    /\ bad' = (bad \/ (boot' /\ s # "ok"))

\* The person's prompt tries at once on a cut login; while it is being asked the first time, it waits too.
Prompt(k) ==
    /\ ~held /\ Len(q) < MaxQueue
    /\ LET s == IF k = "p" /\ st \in {"cut", "recheck"} THEN "ok" ELSE st
       IN IF open # "none" \/ boot THEN q' = Append(q, k) /\ st' = s /\ UNCHANGED <<boot, open, bad>>
          ELSE Next1(s, Append(q, k))
    /\ failed' = FALSE /\ UNCHANGED <<due, held, reached, said>>

\* The session's request is answered well, and the oldest prompt goes.
Opened == boot /\ boot' = FALSE /\ open' = Head(q) /\ q' = Tail(q) /\ UNCHANGED <<st, due, held, reached, bad, said, failed>>

\* The harness refuses its login. `cut`: its words, or its stderr, say it was the network.
Refused(cut) ==
    /\ boot /\ boot' = FALSE /\ due' = FALSE
    /\ said' = IF cut /\ said < MaxSaid THEN said + 1 ELSE said
    /\ failed' = (cut /\ said = MaxSaid)
    /\ held' = (Fault = "believe")
    /\ st' = IF Fault = "believe" \/ failed' THEN "ok" ELSE IF cut THEN "cut" ELSE "asking"
    /\ UNCHANGED <<open, q, reached, bad>>

\* The host does not answer; again at the backoff's time.
Unreachable == st \in {"asking", "recheck"} /\ st' = "cut" /\ due' = FALSE /\ UNCHANGED <<boot, open, q, held, reached, bad, said, failed>>
\* It does. A first question: the refusal is believed. A retry's: what waited goes on.
Reachable ==
    \/ /\ st = "asking" /\ held' = TRUE /\ reached' = TRUE /\ st' = "ok" /\ UNCHANGED <<boot, open, q, due, bad, said, failed>>
    \/ /\ st = "recheck" /\ Next1("ok", q) /\ UNCHANGED <<due, held, reached, said, failed>>
Time == st = "cut" /\ ~due /\ due' = TRUE /\ UNCHANGED <<st, boot, open, q, held, reached, bad, said, failed>>
Retry == /\ st = "cut" /\ due /\ open = "none" /\ Fault # "no-retry"
         /\ st' = "recheck" /\ UNCHANGED <<boot, open, q, due, held, reached, bad, said, failed>>
\* The turn's end on the driver that is up: the oldest that waits opens the next one there.
Done == /\ open # "none" /\ said' = 0
        /\ IF q = <<>> THEN open' = "none" /\ q' = q ELSE open' = Head(q) /\ q' = Tail(q)
        /\ UNCHANGED <<st, boot, due, held, reached, bad, failed>>
Reset == st' = "ok" /\ open' = "none" /\ q' = <<>> /\ boot' = FALSE /\ due' = FALSE /\ held' = FALSE
         /\ reached' = FALSE /\ said' = 0 /\ failed' = FALSE /\ bad' = bad   \* the login believed lost, or a new server

Next == Prompt("p") \/ Prompt("m") \/ Opened \/ Refused(TRUE) \/ Refused(FALSE) \/ Unreachable \/ Reachable \/ Time \/ Retry
        \/ Done \/ Reset
\* Questions are answered, time passes, the poll retries, and the host does not stay away for ever.
Spec == Init /\ [][Next]_vars /\ WF_vars(Unreachable \/ Reachable) /\ SF_vars(Reachable) /\ WF_vars(Time) /\ WF_vars(Retry)

TypeOK == /\ st \in {"ok", "asking", "cut", "recheck"} /\ open \in {"none", "p", "m"} /\ Len(q) <= MaxQueue
          /\ {boot, due, held, reached, bad, failed} \subseteq BOOLEAN /\ said \in 0 .. MaxSaid
\* A login is believed lost only once its provider's host answered.
BelievedOnlyWhenReached == held => reached
NothingOpensWhileCut == ~bad
NothingLeft == st = "ok" /\ ~held /\ ~failed /\ open = "none" /\ ~boot => q = <<>>
\* What waits goes, or the login is believed lost, or the start has failed and says so.
WhatWaitsGoes == (open = "none" /\ q # <<>>) ~> (boot \/ open # "none" \/ held \/ failed \/ q = <<>>)
=============================================================================
