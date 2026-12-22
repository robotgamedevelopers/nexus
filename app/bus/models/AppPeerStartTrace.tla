------------------------- MODULE AppPeerStartTrace -------------------------
(* Trace validation of row 2.6: binds AppPeerStart.tla to a seeded run of the *)
(* code (app/tests/peer_start_walk.cpp, which drives the real                 *)
(* UnifiedServerEngine and records, after every operation and the engine's    *)
(* settle, the state the code holds).                                         *)
(*                                                                            *)
(* Record by record, the model takes the AppPeerStart action the record's op  *)
(* names from its own state, then the bus's passes (Dispatch) one by one      *)
(* while one is enabled, as the engine's settle does. Its state after must be *)
(* the recorded one, field for field, and its passes and starts must be as    *)
(* many as the code's (the bus's delivery attempts, the host's spawns). A     *)
(* record the model cannot reach that way is rejected, and TLC prints which   *)
(* fields differ. The model's own invariants are checked of the same states.  *)
EXTENDS AppPeerStart, AppPeerStartTraceData, Sequences, TLC

VARIABLES cursor,   \* the record the model is at
          phase,    \* "op": the record's state is reached; "settle": the bus's passes after the op
          tries,    \* the bus's passes since the op
          spawned,  \* the starts since the op
          bad       \* the record's op was not possible in the model's state before it

traceVars == <<vars, cursor, phase, tries, spawned, bad>>

\* Whether the op is possible in the model's state (the guard of its action).
Can(r) ==
    CASE r.op = "send"       -> \E m \in Msgs : stage[m] = "unused"
      [] r.op = "done"       -> turn
      [] r.op = "exit"       -> running
      [] r.op = "stop"       -> ~stopped
      [] r.op = "prompt"     -> ~turn
      [] r.op = "signout"    -> ~signedOut
      [] r.op = "signin"     -> signedOut
      [] r.op = "creditsout" -> r.t > clock /\ r.t \in 1..MaxTime /\ creditsUntil = 0
      [] r.op = "tick"       -> clock < MaxTime
      [] r.op = "break"      -> ~failing
      [] r.op = "fix"        -> failing
      [] OTHER               -> FALSE

Step(r) ==
    CASE r.op = "send"       -> Send
      [] r.op = "done"       -> TurnDone
      [] r.op = "exit"       -> DriverEnds
      [] r.op = "stop"       -> PersonStops
      [] r.op = "prompt"     -> PersonPrompts
      [] r.op = "signout"    -> SignOut
      [] r.op = "signin"     -> SignIn
      [] r.op = "creditsout" -> CreditsOut(r.t)
      [] r.op = "tick"       -> Tick
      [] r.op \in {"break", "fix"} -> Breaks
      [] OTHER               -> FALSE

\* The engine's settle ends; a model that passes this often has not settled.
MaxPasses == 64

TraceInit == Init /\ cursor = 1 /\ phase = "op" /\ tries = 0 /\ spawned = 0 /\ bad = FALSE

TraceNext ==
    \/ /\ phase = "op" /\ ~bad /\ cursor < Len(Trace)
       /\ LET r == Trace[cursor + 1] IN
          /\ cursor' = cursor + 1 /\ phase' = "settle" /\ tries' = 0
          /\ IF Can(r)
               THEN Step(r) /\ bad' = FALSE /\ spawned' = IF started' THEN 1 ELSE 0
               ELSE UNCHANGED vars /\ bad' = TRUE /\ spawned' = 0
    \/ /\ phase = "settle" /\ ~bad
       /\ IF DispatchEnabled /\ tries < MaxPasses
            THEN /\ Dispatch /\ tries' = tries + 1 /\ spawned' = spawned + (IF started' THEN 1 ELSE 0)
                 /\ UNCHANGED <<cursor, phase, bad>>
            ELSE /\ phase' = "op"
                 /\ UNCHANGED <<vars, cursor, tries, spawned, bad>>
    \/ /\ (bad \/ (phase = "op" /\ cursor = Len(Trace)))
       /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext]_traceVars

\* The bus's retry time as the code keeps it: one that has passed is none.
Eff(t) == IF t <= clock THEN 0 ELSE t

\* The model's state and the record's, as records with the same fields.
ModelState ==
    [running |-> running, turn |-> turn, stopped |-> stopped, signedOut |-> signedOut, creditsUntil |-> creditsUntil,
     wake |-> wakeOwed, failedStarts |-> failedStarts, startsHeld |-> startsHeld, retry |-> Eff(retryAt),
     clock |-> clock, stage |-> stage, tried |-> tried, given |-> given, failing |-> failing, tries |-> tries,
     spawned |-> spawned]
RecState(r) ==
    [running |-> r.running, turn |-> r.turn, stopped |-> r.stopped, signedOut |-> r.signedOut,
     creditsUntil |-> r.creditsUntil, wake |-> r.wake, failedStarts |-> r.failedStarts, startsHeld |-> r.startsHeld,
     retry |-> r.retry, clock |-> r.clock, stage |-> [m \in Msgs |-> r.stage[m]],
     tried |-> [m \in Msgs |-> r.tried[m]], given |-> [m \in Msgs |-> r.given[m]], failing |-> r.failing,
     tries |-> r.tries, spawned |-> r.spawned]

Fields == <<"running", "turn", "stopped", "signedOut", "creditsUntil", "wake", "failedStarts", "startsHeld", "retry",
            "clock", "stage", "tried", "given", "failing", "tries", "spawned">>

RECURSIVE FieldDiffs(_, _, _)
FieldDiffs(x, y, fs) ==
    IF fs = <<>> THEN <<>>
    ELSE (IF x[Head(fs)] # y[Head(fs)]
            THEN <<<<Head(fs), "model", ToString(x[Head(fs)]), "code", ToString(y[Head(fs)])>>>>
            ELSE <<>>) \o FieldDiffs(x, y, Tail(fs))

\* What the model has one word for must be one in the code: the session manager's stop and the bus's.
Extra(r) == IF r.busStopped # r.stopped
              THEN <<<<"busStopped", "code", ToString(r.busStopped), "stopped", ToString(r.stopped)>>>>
              ELSE <<>>

Differences == LET r == Trace[cursor] IN FieldDiffs(ModelState, RecState(r), Fields) \o Extra(r)

Matches ==
    LET r == Trace[cursor] IN
    IF bad THEN PrintT(<<"REJECTED at record", cursor, r.op, "the operation is not possible in the model's state">>)
                /\ FALSE
    ELSE IF phase # "op" THEN TRUE
    ELSE IF Differences = <<>> THEN TRUE
    ELSE PrintT(<<"REJECTED at record", cursor, r.op, Differences>>) /\ FALSE

=============================================================================
