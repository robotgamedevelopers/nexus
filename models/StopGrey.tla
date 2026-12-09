------------------------------ MODULE StopGrey ------------------------------
(***************************************************************************)
(* Stop means grey (Glenn, 2026-12-09: "when I close all AI sessions tabs, *)
(* or go /stop, or go cmd-ESC, the AI should *stop* and show a grey pip.   *)
(* Instead it holds on blue"; 2026-11-30: "It's vitally important that I  *)
(* can trust the grey prompt literally means 'This AI is stopped and       *)
(* waiting for input'").                                                   *)
(*                                                                         *)
(* One AI with sessions S. Each session's cursor is blue while work is     *)
(* live in it (src/server/supervisor.cpp Supervisor::activity; the hub's  *)
(* passive waits, src/server/drivers.cpp Drivers::waitingInSession): its  *)
(* turn (open, or being stopped), its sub-agents or harness background     *)
(* programs (agents), a self-wake pending for it (wake), or a ledger       *)
(* declaration (nexus_own, an automatic nexus_ssh job) made in its current *)
(* conversation (cur). A declaration made in a conversation the person     *)
(* has since started fresh (old: /clear, Command-W or /close on the AI's   *)
(* last tab, the fresh session /close all leaves) stays on the ledger and  *)
(* holds nothing blue (docs/coming-back.md: "A fresh conversation gets     *)
(* none of it"; Hub::conversationStart).                                   *)
(*                                                                         *)
(* The person's stop paths: Stop (Command-Escape, /stop, the stop an      *)
(* archive sends first), StopAll (/stop all: a stop of every live session *)
(* of the AI), and Clear (the conversation started fresh: its driver ends, *)
(* and with it the turn and the sub-agents). `stopped` is a ghost: the     *)
(* person's stop completed in the session and nothing opened a turn since. *)
(*                                                                         *)
(* What a stop keeps, by the owner's rules, is kept here too, and keeps   *)
(* the cursor blue while it is live: a self-wake (it will open a turn), a *)
(* declaration of the current conversation (Glenn, 2026-12-06), and the   *)
(* prompts queued for the next turn (TurnStop.tla StopKeepsQueue; not     *)
(* modelled: a queued prompt opens the next turn at once).                *)
(*                                                                         *)
(* Fault, one bug each, for its reversed witness (witnesses/WStopGrey...):   *)
(*   "oldHoldsBlue"     the code before this change: a declaration of a   *)
(*                      cleared conversation held the session blue        *)
(*                      (Emma's session 125, 2026-12-09, an hour with no  *)
(*                      driver): StopMeansGrey                            *)
(*   "stopAllShownOnly" /stop all stopped the session the tab shows only, *)
(*                      as any word after /stop did: StopAllEndsEvery     *)
(*   "noSweep"          an automatic nexus_ssh declaration released only  *)
(*                      by the AI's own wait (Emma, Johnny, Stella held   *)
(*                      blue for hours on finished jobs): FinishedReleased *)
(*   "killedRunning"    a job whose wrapper died with no exit read as     *)
(*                      running for ever (Johnny's own-30, own-13):       *)
(*                      FinishedReleased                                  *)
(*                                                                         *)
(* Each declaration is of a job (job): running, exited, or killed (its    *)
(* wrapper died before it wrote an exit code). The driver's sweep         *)
(* (broker_tools.sweep_ssh_jobs, broker.ts sweepSshJobs) releases one whose *)
(* job has ended, at each turn's start and end and every 10 minutes while *)
(* any is held: weakly fair here. One declaration a session, for size.    *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS S, Fault

ASSUME Fault \in {"none", "oldHoldsBlue", "stopAllShownOnly", "noSweep", "killedRunning"} /\ S # {}

VARIABLES turn, agents, wake, cur, old, job, stopped, stopAllAsked

vars == <<turn, agents, wake, cur, old, job, stopped, stopAllAsked>>

TypeOK ==
    /\ turn \in [S -> {"none", "open", "stopping"}]
    /\ agents \in [S -> BOOLEAN] /\ wake \in [S -> BOOLEAN]
    /\ cur \in [S -> BOOLEAN] /\ old \in [S -> BOOLEAN] /\ job \in [S -> {"running", "exited", "killed"}]
    /\ stopped \in [S -> BOOLEAN] /\ stopAllAsked \in BOOLEAN

Init ==
    /\ turn = [s \in S |-> "none"] /\ agents = [s \in S |-> FALSE] /\ wake = [s \in S |-> FALSE]
    /\ cur = [s \in S |-> FALSE] /\ old = [s \in S |-> FALSE] /\ stopped = [s \in S |-> FALSE]
    /\ job = [s \in S |-> "running"]
    /\ stopAllAsked = FALSE

\* Live work in session s, which the cursor must show.
Live(s) == turn[s] # "none" \/ agents[s] \/ wake[s] \/ cur[s]

\* The cursor the server shows: blue (Busy or Working) or grey (Idle).
Blue(s) == Live(s) \/ (Fault = "oldHoldsBlue" /\ old[s])

Prompt(s) ==
    /\ turn[s] = "none"
    /\ turn' = [turn EXCEPT ![s] = "open"]
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ stopAllAsked' = FALSE
    /\ UNCHANGED <<agents, wake, cur, old>>

Spawn(s) ==
    /\ turn[s] = "open" /\ ~agents[s]
    /\ agents' = [agents EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<turn, wake, cur, old, stopped, stopAllAsked>>

Declare(s) ==
    /\ turn[s] = "open" /\ ~cur[s] /\ ~old[s]
    /\ cur' = [cur EXCEPT ![s] = TRUE]
    /\ job' = [job EXCEPT ![s] = "running"]
    /\ UNCHANGED <<turn, agents, wake, old, stopped, stopAllAsked>>

\* The declared job ends on its machine: by itself (exited), or its wrapper killed before it wrote an exit code.
JobEnds(s) ==
    /\ (cur[s] \/ old[s]) /\ job[s] = "running"
    /\ job' \in [S -> {"running", "exited", "killed"}] /\ job'[s] \in {"exited", "killed"}
    /\ \A t \in S \ {s}: job'[t] = job[t]
    /\ UNCHANGED <<turn, agents, wake, cur, old, stopped, stopAllAsked>>

\* What a wait of no seconds reads as ended (JOB_SCRIPT, job_reply): exited, and a wrapper gone with no exit.
Ended(j) == j = "exited" \/ (j = "killed" /\ Fault # "killedRunning")

\* The driver's sweep: a declaration whose job has ended is released, whichever conversation it was made in.
Sweep(s) ==
    /\ Fault # "noSweep"
    /\ (cur[s] \/ old[s]) /\ Ended(job[s])
    /\ cur' = [cur EXCEPT ![s] = FALSE]
    /\ old' = [old EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, agents, wake, job, stopped, stopAllAsked>>

\* Only the AI's release takes a declaration off the ledger (docs/coming-back.md).
Release(s) ==
    /\ turn[s] = "open"
    /\ \/ cur[s] /\ cur' = [cur EXCEPT ![s] = FALSE] /\ UNCHANGED old
       \/ old[s] /\ old' = [old EXCEPT ![s] = FALSE] /\ UNCHANGED cur
    /\ UNCHANGED <<turn, agents, wake, stopped, stopAllAsked>>

SetWake(s) ==
    /\ turn[s] = "open" /\ ~wake[s]
    /\ wake' = [wake EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<turn, agents, cur, old, stopped, stopAllAsked>>

Finish(s) ==
    /\ turn[s] = "open"
    /\ turn' = [turn EXCEPT ![s] = "none"]
    /\ UNCHANGED <<agents, wake, cur, old, stopped, stopAllAsked>>

AgentEnds(s) ==
    /\ agents[s]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, wake, cur, old, stopped, stopAllAsked>>

\* A self-wake comes back as a turn: work the person's stop does not cancel (reported to the owner, 2026-12-09).
WakeFires(s) ==
    /\ wake[s] /\ turn[s] = "none"
    /\ turn' = [turn EXCEPT ![s] = "open"]
    /\ wake' = [wake EXCEPT ![s] = FALSE]
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ stopAllAsked' = FALSE
    /\ UNCHANGED <<agents, cur, old>>

\* The person's stop of session s (Supervisor::stop): an open turn is stopped (its done, or the stop's deadline, ends
\* it, StopDone); with no turn open, sub-agents or harness work outliving the last turn are ended; with nothing
\* running it changes nothing, and the AI is stopped.
StopOne(s) ==
    IF turn[s] = "open" THEN
        /\ turn' = [turn EXCEPT ![s] = "stopping"]
        /\ UNCHANGED <<agents, stopped>>
    ELSE IF turn[s] = "stopping" THEN UNCHANGED <<turn, agents, stopped>>
    ELSE /\ agents' = [agents EXCEPT ![s] = FALSE]
         /\ stopped' = [stopped EXCEPT ![s] = TRUE]
         /\ UNCHANGED turn

Stop(s) == StopOne(s) /\ UNCHANGED <<wake, cur, old, stopAllAsked>>

\* The driver's done for the stopped turn: the harness, its tool commands and its sub-agents ended (TurnStop.tla).
StopDone(s) ==
    /\ turn[s] = "stopping"
    /\ turn' = [turn EXCEPT ![s] = "none"]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ stopped' = [stopped EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<wake, cur, old, stopAllAsked>>

\* /stop all: a stop of every live session of the AI, in one press. The faulty one stops the shown session only.
StopAll(shown) ==
    /\ LET Stopping == IF Fault = "stopAllShownOnly" THEN {shown} ELSE S
           Next1(s) == IF turn[s] = "open" THEN "stopping" ELSE turn[s]
       IN /\ turn' = [s \in S |-> IF s \in Stopping THEN Next1(s) ELSE turn[s]]
          /\ agents' = [s \in S |-> IF s \in Stopping /\ turn[s] = "none" THEN FALSE ELSE agents[s]]
          /\ stopped' = [s \in S |-> IF s \in Stopping /\ turn[s] = "none" THEN TRUE ELSE stopped[s]]
    /\ stopAllAsked' = TRUE
    /\ UNCHANGED <<wake, cur, old>>

\* The conversation started fresh: its driver is ended (Supervisor::resetContext), and with it the turn and the
\* sub-agents; its declarations stay on the ledger, of a conversation the person left.
Clear(s) ==
    /\ turn' = [turn EXCEPT ![s] = "none"]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ old' = [old EXCEPT ![s] = old[s] \/ cur[s]]
    /\ cur' = [cur EXCEPT ![s] = FALSE]
    /\ stopped' = [stopped EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<wake, stopAllAsked>>

Next ==
    \E s \in S:
        \/ /\ \/ Prompt(s) \/ Spawn(s) \/ Release(s) \/ SetWake(s) \/ Finish(s) \/ AgentEnds(s)
              \/ WakeFires(s) \/ Stop(s) \/ StopDone(s) \/ StopAll(s) \/ Clear(s)
           /\ UNCHANGED job
        \/ Declare(s) \/ JobEnds(s) \/ Sweep(s)

Spec == Init /\ [][Next]_vars

\* The sweep runs at each turn's start and end and every 10 minutes while any declaration is held.
FairSpec == Spec /\ \A s \in S: WF_vars(Sweep(s))

\* After the person's stop completes, no turn is live in the session until something opens one again.
StopEndsTurn == \A s \in S: stopped[s] => turn[s] = "none"

\* After the person's stop completes the cursor is grey, unless work is genuinely live: a sub-agent or background
\* program, a self-wake pending, or a declaration of the current conversation.
StopMeansGrey == \A s \in S: stopped[s] /\ ~Live(s) => ~Blue(s)

\* Grey only when nothing is live (GreyCursor.tla GreyMeansStopped, for this module's work).
GreyMeansStopped == \A s \in S: ~Blue(s) => ~Live(s)

\* /stop all leaves no session of the AI with an open turn that is not being stopped, until a turn opens again.
StopAllEndsEvery == stopAllAsked => \A s \in S: turn[s] # "open"

\* No stop path takes a declaration off the ledger: only the AI's release does, or the sweep of a job that ended.
KeptOnLedger ==
    [][\A s \in S: ~(\E t \in S: Release(t) \/ Sweep(t)) => ((cur[s] \/ old[s]) => (cur'[s] \/ old'[s]))]_vars

\* A declaration whose job has ended (exited, or its wrapper killed) is released, the AI's wait or not.
FinishedReleased == \A s \in S: ((cur[s] \/ old[s]) /\ job[s] # "running") ~> ~(cur[s] \/ old[s])
=============================================================================
