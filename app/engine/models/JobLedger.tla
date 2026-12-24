------------------------------ MODULE JobLedger ------------------------------
(***************************************************************************)
(* One owned-work ledger for an AI's nexus_ssh jobs (app/engine/job_ledger.h *)
(* EngineOwnedLedger and JobSweeps, with app/broker/ssh_github.cpp         *)
(* finish_ssh). For each job:                                              *)
(*   row     its declaration in the store (what a restart loads)           *)
(*   call    the nexus_ssh run that starts it: none, open, closed          *)
(*   remote  the truth on its machine: none (ssh has not asked for it),    *)
(*           starting (ssh asked, or may have), running, ended, never (it  *)
(*           will not begin)                                               *)
(*   age     how long ago its call ended or this server started, capped at *)
(*           Believe: from then on the machine's "no record" is believed   *)
(*   ask     a sweep's look under way: none, believed or not (judged when  *)
(*           it goes out), and said: what the machine read, when it looked *)
(*   let     the AI let it go itself, or the store refused its declaration *)
(*           (which never fails the run: v1's rule); nexus owes it nothing *)
(* A machine that was asked for a job begins it, or never will, before its *)
(* age is Believe: Tick's guard. The sweeps' order and back-off are        *)
(* JobSweep.tla's.                                                         *)
(* Fault: "atReply" declares when the reply says it runs (v1); "memory"    *)
(* keeps the ledger in the server's memory; "believes" takes "no record"   *)
(* at once; "asksOpen" asks about a job whose call is open; "cutForgets"   *)
(* releases on a connection cut after ssh had asked; "neverBelieves" holds *)
(* a job no machine has.                                                   *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Decls, Believe, MaxCrashes, Fault

VARIABLES up, row, call, remote, age, ask, said, let, crashes
vars == <<up, row, call, remote, age, ask, said, let, crashes>>

Alive == {"starting", "running"}

Init ==
    /\ up = TRUE
    /\ row = [d \in Decls |-> FALSE]
    /\ call = [d \in Decls |-> "none"]
    /\ remote = [d \in Decls |-> "none"]
    /\ age = [d \in Decls |-> 0]
    /\ ask = [d \in Decls |-> "none"]
    /\ said = [d \in Decls |-> "none"]
    /\ let = [d \in Decls |-> FALSE]
    /\ crashes = 0

Set(f, d, v) == [f EXCEPT ![d] = v]

(* ---- The call ---- *)

\* On the ledger, committed, before ssh starts; ok: the store took it.
Declare(d, ok) ==
    /\ up /\ call[d] = "none"
    /\ call' = Set(call, d, "open")
    /\ row' = Set(row, d, ok /\ Fault # "atReply")
    /\ let' = Set(let, d, ~ok)
    /\ age' = Set(age, d, 0)
    /\ UNCHANGED <<up, remote, ask, said, crashes>>

SshStarts(d) ==
    /\ up /\ call[d] = "open" /\ remote[d] = "none"
    /\ remote' = Set(remote, d, "starting")
    /\ UNCHANGED <<up, row, call, age, ask, said, let, crashes>>

Closed(d) == call' = Set(call, d, "closed") /\ age' = Set(age, d, 0)

\* The machine said it still runs (and it may have ended since).
ReplyRunning(d) ==
    /\ up /\ call[d] = "open" /\ remote[d] \in {"running", "ended"}
    /\ Closed(d) /\ row' = Set(row, d, TRUE) /\ let' = Set(let, d, FALSE)
    /\ UNCHANGED <<up, remote, ask, said, crashes>>

ReplyEnded(d) ==
    /\ up /\ call[d] = "open" /\ remote[d] = "ended"
    /\ Closed(d) /\ row' = Set(row, d, FALSE)
    /\ UNCHANGED <<up, remote, ask, said, let, crashes>>

\* ssh never got a session: nothing was asked of the machine.
ReplyNotReached(d) ==
    /\ up /\ call[d] = "open" /\ remote[d] \in {"none", "never"}
    /\ Closed(d) /\ row' = Set(row, d, FALSE)
    /\ remote' = Set(remote, d, "never")
    /\ UNCHANGED <<up, ask, said, let, crashes>>

\* What came back does not say: the connection was lost, or ssh was killed, with the job in any state (even never asked
\* for: the server cannot tell).
ReplyCut(d) ==
    /\ up /\ call[d] = "open"
    /\ Closed(d) /\ row' = Set(row, d, Fault # "cutForgets")
    /\ let' = Set(let, d, FALSE)
    /\ UNCHANGED <<up, remote, ask, said, crashes>>

\* No word from the machine: the call's time ran out, its connection closed, or its AI was stopped. again: a reply was
\* made, and the job declared once more (it may not have been taken before); a closed connection makes none.
ReplyNone(d, again) ==
    /\ up /\ call[d] = "open"
    /\ Closed(d) /\ row' = Set(row, d, row[d] \/ again) /\ let' = Set(let, d, let[d] /\ ~again)
    /\ UNCHANGED <<up, remote, ask, said, crashes>>

\* A slot whose job is over and off the ledger takes a new one.
Reuse(d) ==
    /\ up /\ call[d] = "closed" /\ ~row[d] /\ ask[d] = "none" /\ remote[d] \notin Alive
    /\ call' = Set(call, d, "none") /\ remote' = Set(remote, d, "none")
    /\ age' = Set(age, d, 0) /\ let' = Set(let, d, FALSE)
    /\ UNCHANGED <<up, row, ask, said, crashes>>

(* ---- The machine ---- *)

Begins(d) == remote[d] = "starting" /\ remote' = Set(remote, d, "running")
             /\ UNCHANGED <<up, row, call, age, ask, said, let, crashes>>
NeverBegins(d) == remote[d] = "starting" /\ remote' = Set(remote, d, "never")
                  /\ UNCHANGED <<up, row, call, age, ask, said, let, crashes>>
JobEnds(d) == remote[d] = "running" /\ remote' = Set(remote, d, "ended")
              /\ UNCHANGED <<up, row, call, age, ask, said, let, crashes>>

(* ---- The sweep ---- *)

\* An ask that has taken too long is dropped, and asked again.
Askable(d) == up /\ row[d] /\ (call[d] = "closed" \/ (Fault = "asksOpen" /\ call[d] = "open"))

Believed(d) ==
    CASE Fault = "believes" -> TRUE
      [] Fault = "asksOpen" -> TRUE
      [] Fault = "neverBelieves" -> FALSE
      [] OTHER -> age[d] >= Believe

Ask(S) ==
    /\ S # {} /\ \A d \in S : Askable(d)
    /\ ask' = [d \in Decls |-> IF d \in S THEN (IF Believed(d) THEN "believed" ELSE "doubted") ELSE ask[d]]
    /\ said' = [d \in Decls |-> IF d \in S THEN "none" ELSE said[d]]
    /\ UNCHANGED <<up, row, call, remote, age, let, crashes>>

\* An upgrade was tried: the asks are dropped (they start again by themselves).
Pause ==
    /\ up
    /\ ask' = [d \in Decls |-> "none"] /\ said' = [d \in Decls |-> "none"]
    /\ UNCHANGED <<up, row, call, remote, age, let, crashes>>

Looks(d) ==
    /\ ask[d] # "none" /\ said[d] = "none"
    /\ said' = Set(said, d, CASE remote[d] = "running" -> "running"
                              [] remote[d] = "ended" -> "exited"
                              [] OTHER -> "unknown")
    /\ UNCHANGED <<up, row, call, remote, age, ask, let, crashes>>

Answer(d) ==
    /\ up /\ ask[d] # "none" /\ said[d] # "none"
    /\ row' = Set(row, d, row[d] /\ ~(said[d] = "exited" \/ (said[d] = "unknown" /\ ask[d] = "believed")))
    /\ ask' = Set(ask, d, "none") /\ said' = Set(said, d, "none")
    /\ UNCHANGED <<up, call, remote, age, let, crashes>>

\* The machine did not answer.
Unreached(d) ==
    /\ up /\ ask[d] # "none"
    /\ ask' = Set(ask, d, "none") /\ said' = Set(said, d, "none")
    /\ UNCHANGED <<up, row, call, remote, age, let, crashes>>

(* ---- The AI, the server, time ---- *)

OwnRelease(d) ==
    /\ up /\ row[d]
    /\ row' = Set(row, d, FALSE) /\ let' = Set(let, d, TRUE)
    /\ UNCHANGED <<up, call, remote, age, ask, said, crashes>>

Crash ==
    /\ up /\ crashes < MaxCrashes
    /\ up' = FALSE /\ crashes' = crashes + 1
    /\ call' = [d \in Decls |-> IF call[d] = "open" THEN "closed" ELSE call[d]]
    /\ row' = IF Fault = "memory" THEN [d \in Decls |-> FALSE] ELSE row
    /\ ask' = [d \in Decls |-> "none"] /\ said' = [d \in Decls |-> "none"]
    /\ age' = [d \in Decls |-> 0]
    /\ UNCHANGED <<remote, let>>

Start ==
    /\ ~up /\ up' = TRUE
    /\ age' = [d \in Decls |-> 0]
    /\ UNCHANGED <<row, call, remote, ask, said, let, crashes>>

Tick ==
    /\ up /\ \E d \in Decls : call[d] = "closed" /\ age[d] < Believe
    /\ \A d \in Decls : ~(call[d] = "closed" /\ remote[d] = "starting" /\ age[d] = Believe - 1)
    /\ age' = [d \in Decls |-> IF call[d] = "closed" /\ age[d] < Believe THEN age[d] + 1 ELSE age[d]]
    /\ UNCHANGED <<up, row, call, remote, ask, said, let, crashes>>

Next ==
    \/ \E d \in Decls :
        \/ \E ok \in BOOLEAN : Declare(d, ok)
        \/ SshStarts(d) \/ ReplyRunning(d) \/ ReplyEnded(d) \/ ReplyNotReached(d) \/ ReplyCut(d) \/ ReplyNone(d, TRUE) \/ ReplyNone(d, FALSE)
        \/ Reuse(d) \/ Begins(d) \/ NeverBegins(d) \/ JobEnds(d)
        \/ Looks(d) \/ Answer(d) \/ Unreached(d) \/ OwnRelease(d)
    \/ \E S \in SUBSET Decls : Ask(S)
    \/ Pause \/ Crash \/ Start \/ Tick

Spec == Init /\ [][Next]_vars

\* The machines answer again and again, the server comes back, jobs end.
FairSpec ==
    /\ Spec /\ WF_vars(Start) /\ WF_vars(Tick)
    /\ \A d \in Decls :
        /\ WF_vars(Begins(d) \/ NeverBegins(d)) /\ WF_vars(JobEnds(d))
        /\ WF_vars(Ask({d})) /\ SF_vars(Looks(d)) /\ SF_vars(Answer(d))

TypeOK ==
    /\ up \in BOOLEAN /\ crashes \in 0..MaxCrashes
    /\ \A d \in Decls :
        /\ row[d] \in BOOLEAN /\ let[d] \in BOOLEAN
        /\ call[d] \in {"none", "open", "closed"}
        /\ remote[d] \in {"none", "starting", "running", "ended", "never"}
        /\ age[d] \in 0..Believe
        /\ ask[d] \in {"none", "believed", "doubted"} /\ said[d] \in {"none", "unknown", "running", "exited"}

\* A job that runs, or may yet begin, is on the ledger, whatever became of its call and of the server.
NeverForgotten == \A d \in Decls : remote[d] \in Alive => row[d] \/ let[d]

\* A job whose call is over comes off the ledger in the end (its machine answering).
Settled == \A d \in Decls : (row[d] /\ call[d] = "closed") ~> ~row[d]
=============================================================================
