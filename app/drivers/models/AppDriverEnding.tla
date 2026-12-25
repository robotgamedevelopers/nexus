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
(*   hurried history: a step was taken before the one before had its time  *)
(***************************************************************************)
EXTENDS Integers, TLC
CONSTANTS Bug, Grace
VARIABLES phase, waited, driver, deaf, done, hurried
vars == <<phase, waited, driver, deaf, done, hurried>>
First == IF Bug = "no_time" THEN 0 ELSE Grace

Init == phase = "closed" /\ waited = 0 /\ driver = "runs" /\ deaf \in BOOLEAN /\ done = FALSE /\ hurried = FALSE
Exits == driver = "runs" /\ ~deaf /\ driver' = "gone" /\ UNCHANGED <<phase, waited, deaf, done, hurried>>
Term == ~done /\ driver = "runs" /\ phase = "closed" /\ waited >= First /\ phase' = "termed" /\ waited' = 0 /\ hurried' = (hurried \/ waited < Grace) /\ UNCHANGED <<driver, deaf, done>>
Kill == ~done /\ driver = "runs" /\ phase = "termed" /\ waited >= Grace /\ phase' = "killed" /\ waited' = 0 /\ driver' = "gone" /\ hurried' = (hurried \/ waited < Grace) /\ UNCHANGED <<deaf, done>>
Done == ~done /\ driver = "gone" /\ done' = TRUE /\ UNCHANGED <<phase, waited, driver, deaf, hurried>>
Due == ~done /\ driver = "runs" /\ ((phase = "closed" /\ waited >= First) \/ (phase = "termed" /\ waited >= Grace))
Second == ~done /\ ~Due /\ waited < Grace + 1 /\ waited' = waited + 1 /\ UNCHANGED <<phase, driver, deaf, done, hurried>>
Next == Exits \/ Term \/ Kill \/ Done \/ Second
Spec == Init /\ [][Next]_vars /\ WF_vars(Term) /\ WF_vars(Kill) /\ WF_vars(Done) /\ WF_vars(Second)

\* Each step has its whole time before the next.
HasItsTime == ~hurried
NeverLeftBehind == done => driver = "gone"
AlwaysEnds == <>done
=============================================================================
