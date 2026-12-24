----------------------- MODULE AppDriversSignInTrace -----------------------
(* Trace validation: binds AppDriversSignIn.tla (Fault = "none") to a seeded walk of the real DriverSessionManager in
   app/drivers/tests/sign_in_walk.cpp: three Mock sessions of three AIs, s1 and s2 on account "a", s3 on "b". Each
   record is one step the walk took on the code, and what the code holds after it: each session's sign_in_held,
   whether a turn is open, its queue's length, and whether each account is signed out. A refused prompt is a step
   too: the model must refuse it in the same state. *)
EXTENDS Naturals, Sequences, TLC, AppDriversSignInTraceData

VARIABLES clock, held, trial, out, open, queue, goOn, due, queued, taken, autoWhileOut, goOnWithQueue, goOnEarly, cursor

TraceAccountOf == ("s1" :> "a") @@ ("s2" :> "a") @@ ("s3" :> "b")

M == INSTANCE AppDriversSignIn WITH Sessions <- {"s1", "s2", "s3"}, Accounts <- {"a", "b"},
                                    AccountOf <- TraceAccountOf, Again <- {"s2", "s3"}, MaxQueue <- 1000, MaxTime <- 100000,
                                    Backoff <- 2, Fault <- "none"

allVars == <<clock, held, trial, out, open, queue, goOn, due, queued, taken, autoWhileOut, goOnWithQueue, goOnEarly,
             cursor>>

TraceStep(r) ==
    CASE r.op = "tick"           -> M!Tick
      [] r.op = "mail"           -> M!Mail(r.s)
      [] r.op = "mail_refused"   -> M!MailRefused(r.s)
      [] r.op = "person"         -> M!Person(r.s) \/ M!PersonAgain(r.s)
      [] r.op = "person_refused" -> M!PersonRefused(r.s)
      [] r.op = "wake"           -> M!Wake(r.s)
      [] r.op = "wake_refused"   -> M!MailRefused(r.s)
      [] r.op = "nocred"         -> M!NoCredential(r.s)
      [] r.op = "done"           -> M!Done(r.s) \/ M!DoneProves(r.s)
      [] r.op = "goon"           -> M!GoOn(r.s)
      [] r.op = "signin"         -> M!SignIn(r.a)
      [] OTHER -> FALSE

TraceInit == M!Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ TraceStep(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ \A s \in {"s1", "s2", "s3"}:
        /\ r.held[s] = held[s]
        /\ r.open[s] = (open[s] # "none")
        /\ r.queue[s] = Len(queue[s])
    /\ r.outA = ("a" \in out)
    /\ r.outB = ("b" \in out)
    /\ r.clock = clock

TraceTypeOK == M!TypeOK
TraceHeldOpensNothing == M!HeldOpensNothing
TraceHeldMeansSignedOut == M!HeldMeansSignedOut
TraceNoAutoOpenWhileSignedOut == M!NoAutoOpenWhileSignedOut
TraceGoOnOnlyWhenNothingWaits == M!GoOnOnlyWhenNothingWaits
TraceGoOnAfterBackoff == M!GoOnAfterBackoff
TraceNoQueuedPromptLost == M!NoQueuedPromptLost
=============================================================================
