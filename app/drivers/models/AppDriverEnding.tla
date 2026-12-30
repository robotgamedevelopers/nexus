--------------------------- MODULE AppDriverEnding ---------------------------
(***************************************************************************)
(* One driver is ended: DriverEnding (app/drivers/driver_ending.h).        *)
(*                                                                         *)
(*   phase   what the server did last: "closed" its input, "termed" it     *)
(*           (SIGTERM) or "killed" it                                      *)
(*   waited  the seconds since then                                        *)
(*   server  the server itself is ending, and waits for no driver past its *)
(*           kill; else a fresh driver may be waiting for this one to go   *)
(*   driver  "runs" or "gone"                                              *)
(*   deaf    it ends neither for its closed input nor for SIGTERM          *)
(*   done    the server is through with it                                 *)
(*   hurried history: a step was taken before the one before had its time  *)
(*                                                                         *)
(* A kill can be refused, or be slow to take effect: it is tried again     *)
(* until the driver has gone. Bug "forgets": the server was through with a *)
(* driver once it had asked for the kill, whatever came of it.             *)
(***************************************************************************)
EXTENDS Integers, TLC
CONSTANTS Bug, Grace
VARIABLES phase, waited, driver, deaf, done, hurried, server
vars == <<phase, waited, driver, deaf, done, hurried, server>>
First == IF Bug = "no_time" THEN 0 ELSE Grace

Init == phase = "closed" /\ waited = 0 /\ driver = "runs" /\ deaf \in BOOLEAN /\ done = FALSE /\ hurried = FALSE
        /\ server \in BOOLEAN
Exits == driver = "runs" /\ (~deaf \/ phase = "killed") /\ driver' = "gone" /\ UNCHANGED <<phase, waited, deaf, done, hurried, server>>
Term == ~done /\ driver = "runs" /\ phase = "closed" /\ waited >= First /\ phase' = "termed" /\ waited' = 0 /\ hurried' = (hurried \/ waited < Grace) /\ UNCHANGED <<driver, deaf, done, server>>
Through == driver = "gone" \/ (phase = "killed" /\ (server \/ Bug = "forgets"))
Kills(d) == ~done /\ ~Through /\ phase \in {"termed", "killed"} /\ waited >= Grace /\ phase' = "killed" /\ waited' = 0 /\ driver' = d /\ hurried' = (hurried \/ waited < Grace) /\ UNCHANGED <<deaf, done, server>>
Kill == Kills("gone") \/ Kills("runs")
Done == ~done /\ Through /\ done' = TRUE /\ UNCHANGED <<phase, waited, driver, deaf, hurried, server>>
Due == ~done /\ ~Through /\ ((phase = "closed" /\ waited >= First) \/ (phase # "closed" /\ waited >= Grace))
Second == ~done /\ ~Due /\ waited < Grace + 1 /\ waited' = waited + 1 /\ UNCHANGED <<phase, driver, deaf, done, hurried, server>>
Next == Exits \/ Term \/ Kill \/ Done \/ Second
\* A kill tried again and again takes effect in the end (SF).
Spec == Init /\ [][Next]_vars /\ WF_vars(Term) /\ WF_vars(Kill) /\ SF_vars(Kills("gone")) /\ WF_vars(Done) /\ WF_vars(Second)

\* Each step has its whole time before the next.
HasItsTime == ~hurried
\* Through with it means gone, so that no second driver runs beside it on its conversation.
NeverLeftBehind == done => driver = "gone" \/ (server /\ phase = "killed")
AlwaysEnds == <>done
=============================================================================
