--------------------------- MODULE EngineAiFacts ---------------------------
(***************************************************************************)
(* What the server holds of one account and of the AIs on it               *)
(* (app/engine/ai_facts.h AiFacts): whether its provider refused its login  *)
(* or could not be reached, and which AI has proved it can run by answering *)
(* a turn since those facts last changed. Each session here is its AI's     *)
(* only one, all on the one account.                                        *)
(*                                                                          *)
(*   Answer  a session answers a turn: the account works, and that AI is   *)
(*           proved                                                         *)
(*   Refuse  its provider refuses the login: the session is held            *)
(*   Lift    the hold is lifted with no answer (/restart, /signin)          *)
(*   Lose    a turn could not reach the provider                            *)
(*   Open    the next turn opens, which clears the last one's error         *)
(*                                                                          *)
(* `fresh` and `works` are ghosts: the AI answered since the account's      *)
(* facts changed; the account's newest news is good.                        *)
(*                                                                          *)
(* Fault names a reversed witness (both were in the first draft):           *)
(*   "keepproof"   a proof is remembered with the facts it was given under, *)
(*                 so it counts again when they change back                 *)
(*   "holdcounts"  the account is refused while any session on it is held   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Sessions, Fault

VARIABLES held, err, refused, lost, proven, proofs, fresh, works

vars == <<held, err, refused, lost, proven, proofs, fresh, works>>

Refused == IF Fault = "holdcounts" THEN \E s \in Sessions : held[s] ELSE refused
Facts == <<refused, lost>>

Shown(s) ==
    IF lost \/ Refused THEN "not_ready"
    ELSE IF (IF Fault = "keepproof" THEN Facts \in proofs[s] ELSE proven[s]) THEN "ready"
    ELSE "unknown"

Init ==
    /\ held = [s \in Sessions |-> FALSE]
    /\ err = [s \in Sessions |-> FALSE]
    /\ refused = FALSE
    /\ lost = FALSE
    /\ proven = [s \in Sessions |-> FALSE]
    /\ proofs = [s \in Sessions |-> {}]
    /\ fresh = [s \in Sessions |-> FALSE]
    /\ works = TRUE

\* The account's facts become r and l, and `by` (one session, or none) answered in the same step.
Move(r, l, by) ==
    /\ refused' = r
    /\ lost' = l
    /\ LET moved == r # refused \/ l # lost
       IN /\ proven' = [s \in Sessions |-> s \in by \/ (~moved /\ proven[s])]
          /\ fresh' = [s \in Sessions |-> s \in by \/ (~moved /\ fresh[s])]
    /\ proofs' = [s \in Sessions |-> IF s \in by THEN proofs[s] \cup {<<r, l>>} ELSE proofs[s]]

Answer(s) ==
    /\ held' = [held EXCEPT ![s] = FALSE]
    /\ err' = [err EXCEPT ![s] = FALSE]
    /\ works' = TRUE
    /\ Move(FALSE, FALSE, {s})

Refuse(s) ==
    /\ ~held[s]
    /\ held' = [held EXCEPT ![s] = TRUE]
    /\ err' = [err EXCEPT ![s] = FALSE]
    /\ works' = FALSE
    /\ Move(TRUE, lost, {})

Lift(s) ==
    /\ held[s]
    /\ held' = [held EXCEPT ![s] = FALSE]
    /\ works' = TRUE
    /\ Move(FALSE, lost, {})
    /\ UNCHANGED err

Lose(s) ==
    /\ ~err[s] /\ ~held[s]
    /\ err' = [err EXCEPT ![s] = TRUE]
    /\ Move(refused, TRUE, {})
    /\ UNCHANGED <<held, works>>

Open(s) ==
    /\ err[s]
    /\ err' = [err EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<held, refused, lost, proven, proofs, fresh, works>>

Next == \E s \in Sessions : Answer(s) \/ Refuse(s) \/ Lift(s) \/ Lose(s) \/ Open(s)

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
TypeOK ==
    /\ held \in [Sessions -> BOOLEAN] /\ err \in [Sessions -> BOOLEAN]
    /\ refused \in BOOLEAN /\ lost \in BOOLEAN /\ works \in BOOLEAN
    /\ proven \in [Sessions -> BOOLEAN] /\ fresh \in [Sessions -> BOOLEAN]
    /\ proofs \in [Sessions -> SUBSET (BOOLEAN \X BOOLEAN)]

\* An AI shows ready only on an answer given since the facts last changed.
ReadyIsProven == \A s \in Sessions : Shown(s) = "ready" => fresh[s]

\* An account that worked after its last refusal asks no one to sign in, whatever another session still says.
WorksIsSignedIn == works => ~Refused
=============================================================================
