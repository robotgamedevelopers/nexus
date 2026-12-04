----------------------------- MODULE SwapPoint -----------------------------
(***************************************************************************)
(* The swap point (src/server/swap.h swapPointRefusal, swapVerdict; the    *)
(* end of each round of Server::run; docs/builds.md "The swap").           *)
(*                                                                         *)
(* A server asked to swap execs the target at the end of a round of its    *)
(* loop when nothing it holds would be lost or overridden by the exec.     *)
(* The exec carries the drivers, the services, the store's lock and the    *)
(* directory (the swap record) and nothing else, so it waits while:        *)
(*   - "carried" work is in a state the record cannot carry: a driver      *)
(*     starting, the drivers held mid-batch, a secret request open, a      *)
(*     sign-in's process running, a usage refresh, a stop-turn not yet     *)
(*     applied, the lock on no descriptor;                                 *)
(*   - a pasted value is held until its file is written (one chance:       *)
(*     `ReceivedNeverDropped` in Secrets.tla), a sign-in's process runs    *)
(*     while it is cancelled, or a config push's child runs: none of these *)
(*     is in the record, so the exec would drop them (`held`);             *)
(*   - a stop was taken (`stop`, a handover's stop, a signal): the server  *)
(*     ends, and an exec in that round would override it (`stopping`).     *)
(* With no swap point by the swap's deadline it is given up and the       *)
(* server drains instead. A stop ends the loop at the next round's start. *)
(*                                                                         *)
(*                                                                         *)
(* The target's read-back (src/server/swap.h SwapCheck: every byte of the  *)
(* build hashed against its manifest) runs on a thread, never on the       *)
(* loop: the `swap` request is answered from the manifest at once, the     *)
(* swap point waits for the read-back whole, and a damaged one gives the   *)
(* swap up. On the studio, 2026-12-04, a 1 GB build's read-back ran inside *)
(* the request, on the loop, and every control request (`status` probes,   *)
(* the swap's own answer) waited behind it.                                *)
(*                                                                         *)
(* Bug puts back the code before 2026-11-30: "held_ignored" execs over a   *)
(* held value, a cancelling sign-in or a push (ExecDropsNothing);          *)
(* "stop_ignored" execs in the round a stop was taken (StopWins). And the  *)
(* code before 2026-12-04: "inline_check" reads the target back on the     *)
(* loop, inside the request (ControlAnswered); "check_ignored" execs a     *)
(* target whose read-back has not ended whole (ExecOnlyWhole).             *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT Bug

ASSUME Bug \in {"none", "held_ignored", "stop_ignored", "inline_check", "check_ignored"}

Blocks == {"carried", "held"}

VARIABLES
    asked,      \* a swap was asked and taken, and is not yet carried out or given up
    late,       \* its deadline has passed
    blocks,     \* what the server holds now that keeps a swap point away (a subset of Blocks)
    stopping,   \* a stop was taken
    srv,        \* "serving", "swapped" (exec'd), "stopped"
    dropped,    \* ghost: an exec dropped something held
    overridden, \* ghost: an exec overrode a stop
    check,      \* the target's read-back: "none", "running", "whole", "damaged"
    reading,    \* where it runs: "none", "worker" (a thread), "loop" (inside the request)
    probe,      \* a control request (a `status` probe, a window's question) waits on the socket
    unchecked   \* ghost: an exec of a target whose read-back had not ended whole

vars == <<asked, late, blocks, stopping, srv, dropped, overridden, check, reading, probe, unchecked>>
checkVars == <<check, reading, probe, unchecked>>

\* The verdict at the end of a round (swapVerdict over swapPointRefusal).
AtPoint(b, st, c) ==
    /\ "carried" \notin b
    /\ ("held" \notin b \/ Bug = "held_ignored")
    /\ (~st \/ Bug = "stop_ignored")
    /\ (c = "whole" \/ Bug = "check_ignored")
Verdict(a, lt, b, st, c) ==
    IF ~a THEN "none"
    ELSE IF c = "damaged" THEN "giveup"
    ELSE IF AtPoint(b, st, c) THEN "swap"
    ELSE IF lt THEN "abandon"
    ELSE "wait"

Init ==
    /\ asked = FALSE /\ late = FALSE /\ blocks = {} /\ stopping = FALSE /\ srv = "serving"
    /\ dropped = FALSE /\ overridden = FALSE
    /\ check = "none" /\ reading = "none" /\ probe = FALSE /\ unchecked = FALSE

Serving == srv = "serving"
\* The loop is free to take the next request: it is not inside one reading a build back.
LoopFree == reading # "loop"

\* During a round: a swap asked (answered at once, its read-back started: on a thread, or with "inline_check" inside
\* the request, holding the loop until it ends), its deadline passing, what the server holds changing, a stop taken.
Ask == Serving /\ LoopFree /\ ~asked /\ asked' = TRUE /\ late' = FALSE
    /\ check' = "running" /\ reading' = (IF Bug = "inline_check" THEN "loop" ELSE "worker")
    /\ UNCHANGED <<blocks, stopping, srv, dropped, overridden, probe, unchecked>>
Late == Serving /\ asked /\ ~late /\ late' = TRUE
    /\ UNCHANGED <<asked, blocks, stopping, srv, dropped, overridden>> /\ UNCHANGED checkVars
Hold(b) == Serving /\ blocks' = b /\ b # blocks
    /\ UNCHANGED <<asked, late, stopping, srv, dropped, overridden>> /\ UNCHANGED checkVars
StopTaken == Serving /\ ~stopping /\ stopping' = TRUE
    /\ UNCHANGED <<asked, late, blocks, srv, dropped, overridden>> /\ UNCHANGED checkVars
\* The read-back ends, whole or not.
ReadBackEnds(ok) == Serving /\ check = "running" /\ check' = (IF ok THEN "whole" ELSE "damaged") /\ reading' = "none"
    /\ UNCHANGED <<asked, late, blocks, stopping, srv, dropped, overridden, probe, unchecked>>
\* A control request arrives on the socket, and the loop answers it when it is free.
Probe == Serving /\ ~probe /\ probe' = TRUE
    /\ UNCHANGED <<asked, late, blocks, stopping, srv, dropped, overridden, check, reading, unchecked>>
Answer == probe /\ LoopFree /\ probe' = FALSE
    /\ UNCHANGED <<asked, late, blocks, stopping, srv, dropped, overridden, check, reading, unchecked>>

\* The end of the round (on a free loop): the swap's verdict, then a stop taken ends the loop. A read-back ended
\* damaged gives the swap up; one given up or abandoned is set aside (its thread ends alone, unread).
RoundEnd ==
    /\ Serving
    /\ LoopFree
    /\ LET v == Verdict(asked, late, blocks, stopping, check) IN
       IF v = "swap"
       THEN /\ srv' = "swapped"
            /\ asked' = FALSE /\ late' = FALSE
            /\ dropped' = (dropped \/ "held" \in blocks)
            /\ overridden' = (overridden \/ stopping)
            /\ unchecked' = (unchecked \/ check # "whole")
            /\ check' = "none" /\ reading' = "none"
            /\ UNCHANGED <<blocks, stopping, probe>>
       ELSE /\ asked' = (v = "wait")
            /\ late' = (late /\ v = "wait")
            /\ srv' = IF stopping THEN "stopped" ELSE srv
            /\ check' = IF v = "wait" THEN check ELSE "none"
            /\ reading' = IF v = "wait" THEN reading ELSE "none"
            /\ UNCHANGED <<blocks, stopping, dropped, overridden, probe, unchecked>>

\* The image swapped to serves, or the stopped server's service starts it again: the next round begins afresh, with
\* nothing asked, held, stopping, read back or waiting (the ghosts are kept).
Again == srv # "serving" /\ srv' = "serving" /\ asked' = FALSE /\ late' = FALSE /\ blocks' = {} /\ stopping' = FALSE
    /\ check' = "none" /\ reading' = "none" /\ probe' = FALSE
    /\ UNCHANGED <<dropped, overridden, unchecked>>

Next == Ask \/ Late \/ (\E b \in SUBSET Blocks : Hold(b)) \/ StopTaken \/ RoundEnd \/ Again
    \/ (\E ok \in BOOLEAN : ReadBackEnds(ok)) \/ Probe \/ Answer

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ asked \in BOOLEAN /\ late \in BOOLEAN /\ blocks \subseteq Blocks /\ stopping \in BOOLEAN
    /\ srv \in {"serving", "swapped", "stopped"} /\ dropped \in BOOLEAN /\ overridden \in BOOLEAN
    /\ check \in {"none", "running", "whole", "damaged"} /\ reading \in {"none", "worker", "loop"}
    /\ probe \in BOOLEAN /\ unchecked \in BOOLEAN

\* The exec never drops what the server holds and the record does not carry.
ExecDropsNothing == ~dropped

\* A stop taken is never overridden by an exec in its round: the server stops.
StopWins == ~overridden

\* No control request ever waits behind a build's read-back: the loop never reads one back (the studio, 2026-12-04).
ControlAnswered == ~(probe /\ reading = "loop")

\* The exec is only ever of a target read back whole.
ExecOnlyWhole == ~unchecked

=============================================================================
