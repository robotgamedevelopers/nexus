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
(* Bug puts back the code before 2026-11-30: "held_ignored" execs over a   *)
(* held value, a cancelling sign-in or a push (ExecDropsNothing);          *)
(* "stop_ignored" execs in the round a stop was taken (StopWins).          *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT Bug

ASSUME Bug \in {"none", "held_ignored", "stop_ignored"}

Blocks == {"carried", "held"}

VARIABLES
    asked,      \* a swap was asked and taken, and is not yet carried out or given up
    late,       \* its deadline has passed
    blocks,     \* what the server holds now that keeps a swap point away (a subset of Blocks)
    stopping,   \* a stop was taken
    srv,        \* "serving", "swapped" (exec'd), "stopped"
    dropped,    \* ghost: an exec dropped something held
    overridden  \* ghost: an exec overrode a stop

vars == <<asked, late, blocks, stopping, srv, dropped, overridden>>

\* The verdict at the end of a round (swapVerdict over swapPointRefusal).
AtPoint(b, st) ==
    /\ "carried" \notin b
    /\ ("held" \notin b \/ Bug = "held_ignored")
    /\ (~st \/ Bug = "stop_ignored")
Verdict(a, lt, b, st) ==
    IF ~a THEN "none"
    ELSE IF AtPoint(b, st) THEN "swap"
    ELSE IF lt THEN "abandon"
    ELSE "wait"

Init ==
    /\ asked = FALSE /\ late = FALSE /\ blocks = {} /\ stopping = FALSE /\ srv = "serving"
    /\ dropped = FALSE /\ overridden = FALSE

Serving == srv = "serving"

\* During a round: a swap asked, its deadline passing, what the server holds changing, a stop taken.
Ask == Serving /\ ~asked /\ asked' = TRUE /\ late' = FALSE
    /\ UNCHANGED <<blocks, stopping, srv, dropped, overridden>>
Late == Serving /\ asked /\ ~late /\ late' = TRUE
    /\ UNCHANGED <<asked, blocks, stopping, srv, dropped, overridden>>
Hold(b) == Serving /\ blocks' = b /\ b # blocks
    /\ UNCHANGED <<asked, late, stopping, srv, dropped, overridden>>
StopTaken == Serving /\ ~stopping /\ stopping' = TRUE
    /\ UNCHANGED <<asked, late, blocks, srv, dropped, overridden>>

\* The end of the round: the swap's verdict, then a stop taken ends the loop.
RoundEnd ==
    /\ Serving
    /\ LET v == Verdict(asked, late, blocks, stopping) IN
       IF v = "swap"
       THEN /\ srv' = "swapped"
            /\ asked' = FALSE /\ late' = FALSE
            /\ dropped' = (dropped \/ "held" \in blocks)
            /\ overridden' = (overridden \/ stopping)
            /\ UNCHANGED <<blocks, stopping>>
       ELSE /\ asked' = (v = "wait")
            /\ late' = (late /\ v = "wait")
            /\ srv' = IF stopping THEN "stopped" ELSE srv
            /\ UNCHANGED <<blocks, stopping, dropped, overridden>>

\* The image swapped to serves, or the stopped server's service starts it again: the next round begins afresh, with
\* nothing asked, held or stopping (the ghosts are kept).
Again == srv # "serving" /\ srv' = "serving" /\ asked' = FALSE /\ late' = FALSE /\ blocks' = {} /\ stopping' = FALSE
    /\ UNCHANGED <<dropped, overridden>>

Next == Ask \/ Late \/ (\E b \in SUBSET Blocks : Hold(b)) \/ StopTaken \/ RoundEnd \/ Again

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ asked \in BOOLEAN /\ late \in BOOLEAN /\ blocks \subseteq Blocks /\ stopping \in BOOLEAN
    /\ srv \in {"serving", "swapped", "stopped"} /\ dropped \in BOOLEAN /\ overridden \in BOOLEAN

\* The exec never drops what the server holds and the record does not carry.
ExecDropsNothing == ~dropped

\* A stop taken is never overridden by an exec in its round: the server stops.
StopWins == ~overridden

=============================================================================
