----------------------------- MODULE AppRestart -----------------------------
(* A person's /restart, beside AppStopHold (that spec is unchanged).           *)
(*                                                                              *)
(* Two AIs, two messages, one session per AI. Process steps run only for "a"; *)
(* "b" is the other AI and only sends mail. Deliveries stop at 2. This bound  *)
(* is what fits the 120s TLC timeout. A trace that replayed the whole engine   *)
(* would not. The walk (app/bus/tests/restart_walk.cpp) emits a short trace     *)
(* AppRestartTrace checks; it does not enlarge this state space.               *)
(*                                                                              *)
(* Driver process: none, starting, ready, dying. The driver's stop flag and    *)
(* the bus's stop flag are separate. A message sits in one place (held on the  *)
(* bus, in the driver's queue, written, taken) and has a delivery count.       *)
(*                                                                              *)
(* /restart kills the old process, starts a fresh one, and does not hand mail  *)
(* from another AI to it. The fresh driver is ready only once it is seen       *)
(* alive. Both stop flags end together, and mail stays held until the person's *)
(* prompt, which goes first. A prompt queued while the driver is starting      *)
(* (Codex, turn 0) is accepted once.                                            *)
(*                                                                              *)
(* Fault "CodexDuplicate" retries that accept until the delivery count is 2.   *)
(* Fault "DyingReady" reports the fresh driver ready after it has died.        *)
(* Fault "WrittenSteerLost" drops a steer that was already written, untaken.   *)
(* Row 2.10 is that loss. This spec does not repair it; the witness only shows *)
(* the loss breaks SeenPlaced.                                                 *)
EXTENDS Naturals, TLC

CONSTANTS a, b, m1, m2, Fault

AIs == {a, b}
Actors == {a}
Msgs == {m1, m2}
Procs == {"none", "starting", "ready", "dying"}
Places == {"none", "held", "queue", "written", "taken"}

Owner == (m1 :> a) @@ (m2 :> a)
FromPeer == (m1 :> TRUE) @@ (m2 :> FALSE)

VARIABLES proc, driverStop, busStop, awaitP, reportedReady, namedFail,
          personWent, zombie, place, deliveries, seen, taken, early, lastAct, lastAi

vars == <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
         personWent, zombie, place, deliveries, seen, taken, early, lastAct, lastAi>>

Init ==
    /\ proc = [ai \in AIs |-> "none"]
    /\ driverStop = [ai \in AIs |-> FALSE]
    /\ busStop = [ai \in AIs |-> FALSE]
    /\ awaitP = [ai \in AIs |-> FALSE]
    /\ reportedReady = [ai \in AIs |-> FALSE]
    /\ namedFail = [ai \in AIs |-> FALSE]
    /\ personWent = [ai \in AIs |-> FALSE]
    /\ zombie = [ai \in AIs |-> FALSE]
    /\ place = [m \in Msgs |-> "none"]
    /\ deliveries = [m \in Msgs |-> 0]
    /\ seen = [m \in Msgs |-> FALSE]
    /\ taken = [m \in Msgs |-> FALSE]
    /\ early = FALSE
    /\ lastAct = "Init"
    /\ lastAi = a

Holding(ai) == driverStop[ai] \/ busStop[ai] \/ awaitP[ai] \/ proc[ai] # "ready"

Stop(ai) ==
    /\ ai \in Actors
    /\ driverStop' = [driverStop EXCEPT ![ai] = TRUE]
    /\ busStop' = [busStop EXCEPT ![ai] = TRUE]
    /\ proc' = [proc EXCEPT ![ai] = "none"]
    /\ zombie' = [zombie EXCEPT ![ai] = FALSE]
    /\ reportedReady' = [reportedReady EXCEPT ![ai] = FALSE]
    /\ awaitP' = [awaitP EXCEPT ![ai] = FALSE]
    /\ personWent' = [personWent EXCEPT ![ai] = FALSE]
    /\ place' = [m \in Msgs |-> IF Owner[m] = ai /\ place[m] = "queue" THEN "held" ELSE place[m]]
    /\ lastAct' = "Stop"
    /\ lastAi' = ai
    /\ UNCHANGED <<namedFail, deliveries, seen, taken, early>>

\* The old process is not live. Mail already held is not moved onto the fresh driver.
Restart(ai) ==
    /\ ai \in Actors
    /\ proc' = [proc EXCEPT ![ai] = "starting"]
    /\ zombie' = [zombie EXCEPT ![ai] = FALSE]
    /\ driverStop' = [driverStop EXCEPT ![ai] = TRUE]
    /\ busStop' = [busStop EXCEPT ![ai] = TRUE]
    /\ reportedReady' = [reportedReady EXCEPT ![ai] = FALSE]
    /\ namedFail' = [namedFail EXCEPT ![ai] = FALSE]
    /\ awaitP' = [awaitP EXCEPT ![ai] = FALSE]
    /\ personWent' = [personWent EXCEPT ![ai] = FALSE]
    /\ lastAct' = "Restart"
    /\ lastAi' = ai
    /\ UNCHANGED <<place, deliveries, seen, taken, early>>

StartFails(ai) ==
    /\ ai \in Actors
    /\ proc[ai] = "starting"
    /\ proc' = [proc EXCEPT ![ai] = "none"]
    /\ namedFail' = [namedFail EXCEPT ![ai] = TRUE]
    /\ reportedReady' = [reportedReady EXCEPT ![ai] = FALSE]
    /\ driverStop' = [driverStop EXCEPT ![ai] = TRUE]
    /\ busStop' = [busStop EXCEPT ![ai] = TRUE]
    /\ lastAct' = "StartFails"
    /\ lastAi' = ai
    /\ UNCHANGED <<zombie, awaitP, personWent, place, deliveries, seen, taken, early>>

DriverReady(ai) ==
    /\ ai \in Actors
    /\ proc[ai] = "starting"
    /\ proc' = [proc EXCEPT ![ai] = "ready"]
    /\ reportedReady' = [reportedReady EXCEPT ![ai] = TRUE]
    /\ namedFail' = [namedFail EXCEPT ![ai] = FALSE]
    /\ driverStop' = [driverStop EXCEPT ![ai] = FALSE]
    /\ busStop' = [busStop EXCEPT ![ai] = FALSE]
    /\ awaitP' = [awaitP EXCEPT ![ai] = TRUE]
    /\ lastAct' = "DriverReady"
    /\ lastAi' = ai
    /\ UNCHANGED <<zombie, personWent, place, deliveries, seen, taken, early>>

DriverExits(ai) ==
    /\ ai \in Actors
    /\ proc[ai] \in {"starting", "ready"}
    /\ proc' = [proc EXCEPT ![ai] = IF proc[ai] = "starting" THEN "none" ELSE "dying"]
    /\ reportedReady' = [reportedReady EXCEPT ![ai] = FALSE]
    /\ IF proc[ai] = "starting"
         THEN /\ namedFail' = [namedFail EXCEPT ![ai] = TRUE]
              /\ driverStop' = [driverStop EXCEPT ![ai] = TRUE]
              /\ busStop' = [busStop EXCEPT ![ai] = TRUE]
         ELSE UNCHANGED <<namedFail, driverStop, busStop>>
    /\ lastAct' = "DriverExits"
    /\ lastAi' = ai
    /\ UNCHANGED <<zombie, awaitP, personWent, place, deliveries, seen, taken, early>>

\* The reversed witness: a fresh driver that died is reported ready.
ReportDeadReady(ai) ==
    /\ Fault = "DyingReady"
    /\ ai \in Actors
    /\ proc[ai] = "starting"
    /\ proc' = [proc EXCEPT ![ai] = "none"]
    /\ reportedReady' = [reportedReady EXCEPT ![ai] = TRUE]
    /\ namedFail' = [namedFail EXCEPT ![ai] = FALSE]
    /\ driverStop' = [driverStop EXCEPT ![ai] = FALSE]
    /\ busStop' = [busStop EXCEPT ![ai] = FALSE]
    /\ lastAct' = "ReportDeadReady"
    /\ lastAi' = ai
    /\ UNCHANGED <<zombie, awaitP, personWent, place, deliveries, seen, taken, early>>

PeerSend(m) ==
    /\ m \in Msgs /\ FromPeer[m] /\ place[m] = "none"
    /\ place' = [place EXCEPT ![m] = IF Holding(Owner[m]) THEN "held" ELSE "queue"]
    /\ seen' = [seen EXCEPT ![m] = TRUE]
    /\ lastAct' = "PeerSend"
    /\ lastAi' = Owner[m]
    /\ UNCHANGED <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
                   personWent, zombie, deliveries, taken, early>>

Steer(m) ==
    /\ m \in Msgs /\ ~FromPeer[m] /\ place[m] = "none"
    /\ place' = [place EXCEPT ![m] = "written"]
    /\ seen' = [seen EXCEPT ![m] = TRUE]
    /\ lastAct' = "Steer"
    /\ lastAi' = Owner[m]
    /\ UNCHANGED <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
                   personWent, zombie, deliveries, taken, early>>

\* The reversed witness: a written steer leaves every place and was not taken.
LoseWritten(m) ==
    /\ Fault = "WrittenSteerLost"
    /\ m \in Msgs /\ place[m] = "written" /\ ~taken[m]
    /\ place' = [place EXCEPT ![m] = "none"]
    /\ lastAct' = "LoseWritten"
    /\ lastAi' = Owner[m]
    /\ UNCHANGED <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
                   personWent, zombie, deliveries, seen, taken, early>>

Deliver(m) ==
    /\ m \in Msgs
    /\ place[m] \in {"queue", "held"}
    /\ deliveries[m] = 0
    /\ FromPeer[m] => personWent[Owner[m]]
    /\ deliveries' = [deliveries EXCEPT ![m] = 1]
    /\ place' = [place EXCEPT ![m] = "taken"]
    /\ taken' = [taken EXCEPT ![m] = TRUE]
    /\ lastAct' = "Deliver"
    /\ lastAi' = Owner[m]
    /\ early' = (early \/ (FromPeer[m] /\ ~personWent[Owner[m]]))
    /\ UNCHANGED <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
                   personWent, zombie, seen>>

\* The reversed witness: ok with turn 0 is retried, so the same message is delivered again.
CodexRetry(m) ==
    /\ Fault = "CodexDuplicate"
    /\ m \in Msgs
    /\ proc[Owner[m]] = "starting"
    /\ place[m] \in {"queue", "held"}
    /\ deliveries[m] < 2
    /\ deliveries' = [deliveries EXCEPT ![m] = deliveries[m] + 1]
    /\ lastAct' = "CodexRetry"
    /\ lastAi' = Owner[m]
    /\ early' = (early \/ (FromPeer[m] /\ ~personWent[Owner[m]]))
    /\ UNCHANGED <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
                   personWent, zombie, place, seen, taken>>

PersonPrompt(ai) ==
    /\ ai \in Actors
    /\ personWent' = [personWent EXCEPT ![ai] = TRUE]
    /\ awaitP' = [awaitP EXCEPT ![ai] = FALSE]
    /\ driverStop' = [driverStop EXCEPT ![ai] = FALSE]
    /\ busStop' = [busStop EXCEPT ![ai] = FALSE]
    /\ namedFail' = [namedFail EXCEPT ![ai] = FALSE]
    /\ lastAct' = "PersonPrompt"
    /\ lastAi' = ai
    /\ UNCHANGED <<proc, reportedReady, zombie, place, deliveries, seen, taken, early>>

\* A crash keeps the stop flags, the hold, and every message's place.
ServerCrash ==
    /\ lastAct' = "ServerCrash"
    /\ UNCHANGED <<proc, driverStop, busStop, awaitP, reportedReady, namedFail,
                   personWent, zombie, place, deliveries, seen, taken, lastAi, early>>

Next ==
    \/ \E ai \in Actors : Stop(ai) \/ Restart(ai) \/ StartFails(ai) \/ DriverReady(ai)
                        \/ DriverExits(ai) \/ ReportDeadReady(ai) \/ PersonPrompt(ai)
    \/ \E m \in Msgs : PeerSend(m) \/ Steer(m) \/ LoseWritten(m) \/ Deliver(m) \/ CodexRetry(m)
    \/ ServerCrash

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ proc \in [AIs -> Procs]
    /\ driverStop \in [AIs -> BOOLEAN] /\ busStop \in [AIs -> BOOLEAN]
    /\ awaitP \in [AIs -> BOOLEAN] /\ reportedReady \in [AIs -> BOOLEAN]
    /\ namedFail \in [AIs -> BOOLEAN] /\ personWent \in [AIs -> BOOLEAN]
    /\ zombie \in [AIs -> BOOLEAN]
    /\ place \in [Msgs -> Places]
    /\ deliveries \in [Msgs -> 0..2]
    /\ seen \in [Msgs -> BOOLEAN] /\ taken \in [Msgs -> BOOLEAN]
    /\ early \in BOOLEAN
    /\ lastAi \in AIs

\* After a stop or a restart step, no old process of that AI is live.
NoOldLive ==
    /\ \A ai \in AIs : ~zombie[ai]
    /\ lastAct \in {"Stop", "Restart"} => proc[lastAi] \in {"none", "starting"} /\ ~zombie[lastAi]

\* A restart ends ready or in a named failure, and the two stop flags are equal.
RestartHonest ==
    \A ai \in AIs :
        /\ driverStop[ai] = busStop[ai]
        /\ reportedReady[ai] => proc[ai] = "ready" /\ ~driverStop[ai] /\ ~namedFail[ai]
        /\ namedFail[ai] => ~reportedReady[ai] /\ driverStop[ai] /\ proc[ai] \in {"none", "dying"}

\* No message is delivered twice.
NoDouble == \A m \in Msgs : deliveries[m] <= 1

\* No message leaves every place without being taken.
SeenPlaced == \A m \in Msgs : seen[m] => place[m] # "none" \/ taken[m]

\* Nothing from another AI is given before the person's prompt.
\* A peer delivery before the person has gone sticks, including across a later restart.
NoPeerBeforePerson == ~early

=============================================================================
