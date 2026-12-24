------------------------ MODULE AppDriversLoginReach ------------------------
(* One session whose harness refuses its login in words that may be the network's (app/drivers/sign_in.cpp ask_login_reach,
   login_cut, retry_login_if_due, login_reach_answer; v1 drivers/rpc/nexus_rpc/reach.py and Supervisor::owe).

     st   "ok"; "asking": whether the provider's sign-in host answers is being asked; "cut": it does not; "recheck": a cut
          one is asked again
     open what opened the turn: "none", the person's "p", another AI's "m", the go-on "g"
     q    the prompts that wait; go: a cut turn is owed a go-on; due: the retry's time has come
     held the login is believed lost (AppDriversSignIn.tla from there; here all begins again, Reset)

   Fault names a reversed witness: "believe" (the refusal believed before the host was asked), "no-retry" (a cut login never
   asked again), "mail-while-cut" (what is not the person's goes while it is cut). *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue, Fault

VARIABLES st, open, q, go, due, held, reached, bad
vars == <<st, open, q, go, due, held, reached, bad>>

Init == st = "ok" /\ open = "none" /\ q = <<>> /\ go = FALSE /\ due = FALSE /\ held = FALSE /\ reached = FALSE /\ bad = FALSE

Waits(s) == s # "ok" /\ ~(Fault = "mail-while-cut" /\ s = "cut")
\* The turn that opens next with st = s, queue w and, once nothing waits, the go-on owed (g) when `on`.
Next1(s, w, g, on) ==
    IF Waits(s) THEN /\ open' = "none" /\ q' = w /\ go' = g /\ st' = s /\ bad' = bad
    ELSE IF w # <<>> THEN /\ open' = Head(w) /\ q' = Tail(w) /\ go' = FALSE /\ st' = "ok" /\ bad' = (bad \/ s # "ok")
    ELSE IF on /\ g THEN /\ open' = "g" /\ q' = w /\ go' = FALSE /\ st' = "ok" /\ bad' = bad
    ELSE /\ open' = "none" /\ q' = w /\ go' = g /\ st' = s /\ bad' = bad

\* The person's prompt tries at once on a cut login; while it is being asked the first time, it waits too.
Prompt(k) ==
    /\ ~held /\ Len(q) < MaxQueue
    /\ LET s == IF k = "p" /\ st \in {"cut", "recheck"} THEN "ok" ELSE st
       IN IF open # "none" THEN q' = Append(q, k) /\ st' = s /\ UNCHANGED <<open, go, bad>>
          ELSE Next1(s, Append(q, k), go, FALSE)
    /\ UNCHANGED <<due, held, reached>>

\* The harness refuses its login. `cut`: its words, or its stderr, say it was the network.
Refused(cut) ==
    /\ open # "none" /\ open' = "none" /\ go' = TRUE /\ due' = FALSE
    /\ held' = (Fault = "believe") /\ st' = IF Fault = "believe" THEN "ok" ELSE IF cut THEN "cut" ELSE "asking"
    /\ UNCHANGED <<q, reached, bad>>

\* The host does not answer; again at the backoff's time.
Unreachable == st \in {"asking", "recheck"} /\ st' = "cut" /\ due' = FALSE /\ UNCHANGED <<open, q, go, held, reached, bad>>
\* It does. A first question: the refusal is believed. A retry's: what waited goes on.
Reachable ==
    \/ /\ st = "asking" /\ held' = TRUE /\ reached' = TRUE /\ st' = "ok" /\ UNCHANGED <<open, q, go, due, bad>>
    \/ /\ st = "recheck" /\ Next1("ok", q, go, TRUE) /\ UNCHANGED <<due, held, reached>>
Time == st = "cut" /\ ~due /\ due' = TRUE /\ UNCHANGED <<st, open, q, go, held, reached, bad>>
Retry == /\ st = "cut" /\ due /\ open = "none" /\ (go \/ q # <<>>) /\ Fault # "no-retry"
         /\ st' = "recheck" /\ UNCHANGED <<open, q, go, due, held, reached, bad>>
Done == open # "none" /\ Next1(st, q, go, FALSE) /\ UNCHANGED <<due, held, reached>>
Reset == st' = "ok" /\ open' = "none" /\ q' = <<>> /\ go' = FALSE /\ due' = FALSE /\ held' = FALSE
         /\ reached' = FALSE /\ bad' = bad   \* the login believed lost, or a new server

Next == Prompt("p") \/ Prompt("m") \/ Refused(TRUE) \/ Refused(FALSE) \/ Unreachable \/ Reachable \/ Time \/ Retry
        \/ Done \/ Reset
\* Questions are answered, time passes, the poll retries, and the host does not stay away for ever.
Spec == Init /\ [][Next]_vars /\ WF_vars(Unreachable \/ Reachable) /\ SF_vars(Reachable) /\ WF_vars(Time) /\ WF_vars(Retry)

TypeOK == /\ st \in {"ok", "asking", "cut", "recheck"} /\ open \in {"none", "p", "m", "g"} /\ Len(q) <= MaxQueue
          /\ {go, due, held, reached, bad} \subseteq BOOLEAN
\* A login is believed lost only once its provider's host answered.
BelievedOnlyWhenReached == held => reached
NothingOpensWhileCut == ~bad
NothingLeft == st = "ok" /\ ~held /\ open = "none" => q = <<>>
\* What waits goes, or the login is believed lost.
WhatWaitsGoes == (open = "none" /\ q # <<>>) ~> (open # "none" \/ held \/ q = <<>>)
=============================================================================
