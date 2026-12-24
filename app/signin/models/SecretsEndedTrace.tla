------------------------- MODULE SecretsEndedTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the secret desk's memory   *)
(* of ended requests (app/signin/secrets.h SecretDesk, with room for Kept)   *)
(* is a behaviour of SecretsEnded.tla. The trace is written by             *)
(* app/signin/tests/secrets_ended_walk.cpp as SecretsEndedTraceData.tla beside   *)
(* this module: each record names the step and the code's state after it   *)
(* (each request's state and account, the ended requests the desk still    *)
(* remembers, whose value each account's file holds). Each step is the    *)
(* spec's, to the code's state; a step the spec cannot take there is a     *)
(* deadlock. The model's invariants are checked on the trace.              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, SecretsEndedTraceData

VARIABLES next, st, acct, kept, file, i

S == INSTANCE SecretsEnded WITH Accounts <- TraceAccounts, MaxRequests <- TraceMaxRequests, Kept <- TraceKept

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Step(r) ==
    CASE r.op = "ask"    -> S!Ask(r.a)
      [] r.op = "cancel" -> S!Cancel(r.id)
      [] r.op = "expire" -> S!Expire(r.id)
      [] r.op = "answer" -> S!Answer(r.id)
      [] OTHER           -> FALSE

Is(r) == next' = r.next /\ st' = r.st /\ acct' = r.acct /\ kept' = r.kept /\ file' = r.file

traceVars == <<next, st, acct, kept, file, i>>

TraceInit ==
    /\ S!Init /\ i = 2
    /\ LET r == Trace[1] IN next = r.next /\ st = r.st /\ acct = r.acct /\ kept = r.kept /\ file = r.file

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
KeptAgrees == S!KeptAgrees
KeptBounded == S!KeptBounded
=============================================================================
