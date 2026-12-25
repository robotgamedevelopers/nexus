--------------------------- MODULE AppDriverEnding ---------------------------
(***************************************************************************)
(* A server that stops ends one driver: DriverEnding                       *)
(* (app/drivers/driver_ending.h).                                          *)
(*                                                                         *)
(*   phase   what the server did last: "closed" its input, "termed" it     *)
(*           (SIGTERM) or "killed" it                                      *)
(*   waited  the seconds since then                                        *)
(*   driver  "runs" or "gone"                                              *)
(*   deaf    it ends neither for its closed input nor for SIGTERM          *)
(*   done    the server is through with it                                 *)
(***************************************************************************)
EXTENDS Integers, TLC
CONSTANTS Bug, Grace
VARIABLES phase, waited, driver, deaf, done
vars == <<phase, waited, driver, deaf, done>>
First == IF Bug = "no_time" THEN 0 ELSE Grace

Init == phase = "closed" /\ waited = 0 /\ driver = "runs" /\ deaf \in BOOLEAN /\ done = FALSE
Exits == driver = "runs" /\ ~deaf /\ driver' = "gone" /\ UNCHANGED <<phase, waited, deaf, done>>
Term == ~done /\ driver = "runs" /\ phase = "closed" /\ waited >= First /\ phase' = "termed" /\ waited' = 0 /\ UNCHANGED <<driver, deaf, done>>
Kill == ~done /\ driver = "runs" /\ phase = "termed" /\ waited >= Grace /\ phase' = "killed" /\ waited' = 0 /\ driver' = "gone" /\ UNCHANGED <<deaf, done>>
Done == ~done /\ driver = "gone" /\ done' = TRUE /\ UNCHANGED <<phase, waited, driver, deaf>>
Due == ~done /\ driver = "runs" /\ ((phase = "closed" /\ waited >= First) \/ (phase = "termed" /\ waited >= Grace))
Second == ~done /\ ~Due /\ waited < Grace + 1 /\ waited' = waited + 1 /\ UNCHANGED <<phase, driver, deaf, done>>
Next == Exits \/ Term \/ Kill \/ Done \/ Second
Spec == Init /\ [][Next]_vars /\ WF_vars(Term) /\ WF_vars(Kill) /\ WF_vars(Done) /\ WF_vars(Second)

\* Each step has its whole time before the next.
HasItsTime == [][phase' # phase => waited >= Grace]_vars
NeverLeftBehind == done => driver = "gone"
AlwaysEnds == <>done
=============================================================================
