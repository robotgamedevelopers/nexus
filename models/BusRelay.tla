------------------------------ MODULE BusRelay ------------------------------
(***************************************************************************)
(* A Nexus AI's native send to an AI outside Nexus, sent on the message    *)
(* bus by the server as that AI (src/server/bus_relay.h; docs/accounts.md, *)
(* "AIs outside Nexus"). Each send is a nonce its driver writes. The       *)
(* server notes it in the store (noted), runs one nova-bus send for it     *)
(* (runs, pend), and answers once that send has ended: the receipt only if *)
(* nova-bus took the message (appended), else that it was not sent, or may *)
(* have been. A nonce read again (the protocol lets a driver retry with    *)
(* the same nonce) waits on its send, is answered the same again, or,      *)
(* read by a later image (a swap since: it remembers only the store's      *)
(* notes), is answered that it was sent once. A swap comes only when no    *)
(* send runs and no answer waits to be handed on (BusRelay::idle).         *)
(*                                                                         *)
(*   Read(n)      the driver's bus-send read (first, or again)             *)
(*   Append(n)    nova-bus appended the message and exited 0               *)
(*   Fail(n)      nova-bus refused it, appending nothing                   *)
(*   Unknown(n)   nova-bus ran past its deadline or was killed: appended   *)
(*                or not                                                   *)
(*   Answer(n)    the answer, once the send has ended (BusRelay::answers)  *)
(*   Tell(n)      the answer handed on: to the driver, or dropped once the *)
(*                driver has ended (Drivers::serve)                        *)
(*   Forget(n)    an answered nonce no longer kept (BusRelay::kKeptAnswers) *)
(*   DriverEnd    the session's driver ends                                *)
(*   Swap         the server's image is replaced: its memory goes, the     *)
(*                store's notes stay                                       *)
(*                                                                         *)
(* NeverTwice: nova-bus appends a nonce's message at most once.            *)
(* NoFalseReceipt: a receipt only for a message nova-bus took.             *)
(* NeverLost: every send read is answered (or its driver has ended).       *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Nonces

VARIABLES asked, noted, known, runs, pend, appended, result, answer, told, driver

vars == <<asked, noted, known, runs, pend, appended, result, answer, told, driver>>

TypeOK ==
    /\ asked \subseteq Nonces /\ noted \subseteq Nonces /\ known \subseteq Nonces
    /\ runs \in [Nonces -> 0..2] /\ pend \in [Nonces -> 0..2] /\ appended \in [Nonces -> 0..2]
    /\ result \in [Nonces -> {"none", "sent", "failed", "unknown"}]
    /\ answer \in [Nonces -> {"none", "receipt", "refused"}]
    /\ told \subseteq Nonces
    /\ driver \in {"live", "ended"}

Init ==
    /\ asked = {} /\ noted = {} /\ known = {}
    /\ runs = [n \in Nonces |-> 0] /\ pend = [n \in Nonces |-> 0] /\ appended = [n \in Nonces |-> 0]
    /\ result = [n \in Nonces |-> "none"] /\ answer = [n \in Nonces |-> "none"]
    /\ told = {} /\ driver = "live"

\* Noted in the store, then one nova-bus send started; its answer is still to come.
Start(n) ==
    /\ noted' = noted \cup {n} /\ known' = known \cup {n}
    /\ runs' = [runs EXCEPT ![n] = @ + 1] /\ pend' = [pend EXCEPT ![n] = @ + 1]
    /\ answer' = [answer EXCEPT ![n] = "none"] /\ told' = told \ {n}

\* Answered at once, refused: to be handed on.
RefuseNow(n) ==
    /\ known' = known \cup {n} /\ answer' = [answer EXCEPT ![n] = "refused"] /\ told' = told \ {n}
    /\ UNCHANGED <<noted, runs, pend>>

Read(n) ==
    /\ driver = "live"
    /\ asked' = asked \cup {n}
    /\ IF n \in known
         THEN IF answer[n] = "none"
                THEN UNCHANGED <<noted, known, runs, pend, answer, told>>        \* waits on its send
                ELSE /\ told' = told \ {n}                                       \* answered the same again
                     /\ UNCHANGED <<noted, known, runs, pend, answer>>
         ELSE IF n \in noted
                THEN RefuseNow(n)                                                \* sent once, by an image before
                ELSE Start(n) \/ RefuseNow(n)                                    \* refused: no inbox here
    /\ UNCHANGED <<appended, result, driver>>

Append(n) ==
    /\ pend[n] > 0
    /\ pend' = [pend EXCEPT ![n] = @ - 1] /\ appended' = [appended EXCEPT ![n] = @ + 1]
    /\ result' = [result EXCEPT ![n] = "sent"]
    /\ UNCHANGED <<asked, noted, known, runs, answer, told, driver>>

Fail(n) ==
    /\ pend[n] > 0
    /\ pend' = [pend EXCEPT ![n] = @ - 1] /\ result' = [result EXCEPT ![n] = "failed"]
    /\ UNCHANGED <<asked, noted, known, runs, appended, answer, told, driver>>

Unknown(n) ==
    /\ pend[n] > 0
    /\ pend' = [pend EXCEPT ![n] = @ - 1] /\ result' = [result EXCEPT ![n] = "unknown"]
    /\ \/ appended' = [appended EXCEPT ![n] = @ + 1]
       \/ UNCHANGED appended
    /\ UNCHANGED <<asked, noted, known, runs, answer, told, driver>>

\* Once the send has ended: the receipt only for a message taken (BusRelay::outcome).
Answer(n) ==
    /\ n \in known /\ runs[n] > 0 /\ pend[n] = 0 /\ answer[n] = "none"
    /\ answer' = [answer EXCEPT ![n] = IF result[n] = "sent" THEN "receipt" ELSE "refused"]
    /\ UNCHANGED <<asked, noted, known, runs, pend, appended, result, told, driver>>

Tell(n) ==
    /\ answer[n] /= "none" /\ n \notin told
    /\ told' = told \cup {n}
    /\ UNCHANGED <<asked, noted, known, runs, pend, appended, result, answer, driver>>

\* The oldest of the answers kept is let go: a later read of its nonce finds only the store's note, if any.
Forget(n) ==
    /\ n \in known /\ answer[n] /= "none"
    /\ known' = known \ {n}
    /\ UNCHANGED <<asked, noted, runs, pend, appended, result, answer, told, driver>>

DriverEnd ==
    /\ driver = "live" /\ driver' = "ended"
    /\ UNCHANGED <<asked, noted, known, runs, pend, appended, result, answer, told>>

\* A swap point: no send runs or waits for its answer, and every answer is handed on (BusRelay::idle).
Idle == \A n \in Nonces : pend[n] = 0 /\ (n \in known => answer[n] /= "none") /\ (answer[n] /= "none" => n \in told)

Swap ==
    /\ Idle
    /\ known' = {}
    /\ UNCHANGED <<asked, noted, runs, pend, appended, result, answer, told, driver>>

Next ==
    \/ \E n \in Nonces : Read(n) \/ Append(n) \/ Fail(n) \/ Unknown(n) \/ Answer(n) \/ Tell(n) \/ Forget(n)
    \/ DriverEnd \/ Swap

Spec == Init /\ [][Next]_vars
        /\ \A n \in Nonces : WF_vars(Append(n) \/ Fail(n) \/ Unknown(n)) /\ WF_vars(Answer(n)) /\ WF_vars(Tell(n))

NeverTwice == \A n \in Nonces : appended[n] <= 1
NoFalseReceipt == \A n \in Nonces : answer[n] = "receipt" => appended[n] = 1
NeverLost == \A n \in Nonces : n \in asked ~> n \in told
=============================================================================
