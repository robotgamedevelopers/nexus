-------------------------- MODULE AppRestartTrace ---------------------------
(* Trace validation of the person's /stop and /restart: binds AppRestart.tla  *)
(* to a seeded run of the code (app/tests/restart_walk.cpp, which drives the  *)
(* real UnifiedServerEngine and records, after every operation, the state the *)
(* code holds as its public accessors and its driver host show it).           *)
(*                                                                            *)
(* TraceSpec, invariant Matches (AppRestartTrace.cfg). Record by record, the  *)
(* step from the record before must be the AppRestart action its operation    *)
(* names: the model takes Step(op, tab) from its own state, and what the code *)
(* shows of its state after must be the model's, field for field (Obs below). *)
(* A record the model cannot reach that way is rejected, and TLC prints which *)
(* fields differ. The model's state the code does not show (a restart's       *)
(* pending and seen marks, the hold for the person, a closing session, v2's   *)
(* restart_pending) follows from the steps, as the code's must.               *)
(*                                                                            *)
(* The rules along the trace (AppRestartObserved.cfg, and the survey cfg that *)
(* prints every record that breaks one): AppRestart's invariants, of the      *)
(* model's state while it follows the code, which Matches holds to the code.  *)
EXTENDS AppRestart, AppRestartTraceData

VARIABLES cursor,  \* the record the model is at
          bad      \* the operation of that record was not possible in the model's state before it

traceVars == <<tab, busStop, busAwait, curStop, out, last, ghost, cursor, bad>>

\* The harness of each AI is the walk's choice, written in the trace.
TraceCodexAIs == {CodexAI}
\* And the AIs whose starts wait for their definition and login.
TraceNeeds == NeedsAIs
TraceRecovery == TRUE

\* What the code shows of a tab: a stopped turn's stop line is seen by the driver's host only once written.
ObsTab(x) ==
    [proc |-> x.proc, need |-> x.need, boot |-> x.boot, turn |-> x.turn, intr |-> IF x.intr = "sent" THEN "sent" ELSE "no",
     q |-> x.q, stopped |-> x.stopped, down |-> x.down, wr |-> x.wr, stale |-> x.stale, said |-> x.said,
     bh |-> x.bh, bq |-> x.bq, w |-> x.w, fs |-> x.fs, sh |-> x.sh]
RecTab(x) ==
    [proc |-> x.proc, need |-> x.need, boot |-> x.boot, turn |-> x.turn, intr |-> x.intr, q |-> x.q, stopped |-> x.stopped,
     down |-> x.down, wr |-> x.wr, stale |-> x.stale, said |-> x.said, bh |-> x.bh, bq |-> x.bq, w |-> x.w,
     fs |-> x.fs, sh |-> x.sh]
RecOut(r) == [spawned |-> r.spawned, gave |-> r.gave, again |-> r.again, pre |-> r.pre, took |-> r.took,
              wrote |-> r.wrote, answer |-> r.answer]

TraceInit == Init /\ cursor = 1 /\ bad = FALSE

\* The engine's driver poll stops a tick once 2 ms of real time have passed (app/engine/driver_polling.h
\* kTimePerTick, steady_clock at engine.cpp tick_bus), and the tabs it did not reach are polled at the next tick. On a
\* loaded machine most walks have such ticks. The model polls every tab each tick (Round), and a step comes out the
\* same either way but in one thing: under QueuedIsBusy each dispatch of a message the booting driver only queued puts
\* another copy of it in the queue, so a tab polled a tick late takes more copies (seed 147 on hulk: two). How many
\* is a matter of real time; which messages, in which order, is not. So, with QueuedIsBusy only, the model takes the
\* code's count of copies when the code's queue is its own with some run of one message's copies longer, and holds
\* the code to everything else. With QueuedIsBusy fixed (out of Defects) the count is compared exactly again.
RECURSIVE Runs(_)
Runs(q) == IF Len(q) <= 1 THEN q
           ELSE IF q[1] # {} /\ q[1] = q[2] THEN Runs(Tail(q)) ELSE <<q[1]>> \o Runs(Tail(q))
LateQ(mq, cq) == IF Is("QueuedIsBusy") /\ Len(cq) > Len(mq) /\ Runs(cq) = Runs(mq) THEN cq ELSE mq
Late(N, r) == [N EXCEPT !.s["a1"].q = LateQ(N.s["a1"].q, r.s["a1"].q),
                        !.s["a2"].q = LateQ(N.s["a2"].q, r.s["a2"].q),
                        !.s["b1"].q = LateQ(N.s["b1"].q, r.s["b1"].q)]

\* A walk step advances the clock once. All polls within its Settle run at the same clock value.
Elapsed(op) == IF op = "init" THEN 0 ELSE IF op = "timeout" THEN 45001 ELSE 1
Age(value, delta) == IF value > delta THEN value - delta ELSE 0
Aged(C, delta) ==
    LET Tick(D, u) == [D EXCEPT !.s[u].rec.left = Age(@, delta), !.s[u].rec.window = Age(@, delta)] IN
    OverAll(Tick, C)

\* Step (AppRestart.tla), with recovery and retry state carried over from the previous model step.
TraceStep(op, t, r) ==
    LET before == Aged(Cur, Elapsed(op)) IN
    \E N0 \in {After(before, op, t)} : \E N \in {Late(N0, r)} :
        /\ tab' = N.s
        /\ busStop' = N.busStop
        /\ busAwait' = N.busAwait
        /\ curStop' = N.curStop
        /\ out' = N.o
        /\ last' = [op |-> op, tab |-> t]
        /\ ghost' = GhostNext(ghost, op, t, before, N)

TraceNext ==
    IF cursor < Len(Trace)
      THEN LET r == Trace[cursor + 1] IN
           /\ cursor' = cursor + 1
           /\ IF Can(Cur, r.op, r.tab)
                THEN TraceStep(r.op, r.tab, r) /\ bad' = FALSE
                ELSE UNCHANGED vars /\ bad' = TRUE
      ELSE UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext]_traceVars

\* The fields of the model's state and of the record that differ, in a fixed order, as text.
TabFields == <<"proc", "need", "boot", "turn", "intr", "q", "stopped", "down", "wr", "stale", "said", "bh", "bq", "w", "fs", "sh">>
AiList == <<"a", "b">>
OutFields == <<"spawned", "gave", "again", "pre", "took", "wrote", "answer">>
RecoveryFields == <<"kind", "left", "runs", "window">>

RECURSIVE FieldDiffs(_, _, _)
FieldDiffs(x, y, fs) ==
    IF fs = <<>> THEN <<>>
    ELSE (IF x[Head(fs)] # y[Head(fs)]
            THEN <<<<Head(fs), "model", ToString(x[Head(fs)]), "code", ToString(y[Head(fs)])>>>>
            ELSE <<>>) \o FieldDiffs(x, y, Tail(fs))

Named(name, diffs) == IF diffs = <<>> THEN <<>> ELSE <<<<name, diffs>>>>

\* What the model has no word for must not be there: a driver the manager believes alive that is not (unless the
\* session is closing) or the reverse, a driver running beside the one it holds, a steer of another AI's accepted and
\* not written.
Extra(x, m) ==
    (IF x.alive # (m.proc = "live" \/ m.closing)
       THEN <<<<"alive", "code", ToString(x.alive), "proc", m.proc>>>> ELSE <<>>)
    \o (IF x.strays # 0 THEN <<<<"strays", "code", ToString(x.strays)>>>> ELSE <<>>)
    \o (IF x.steers # 0 THEN <<<<"steers", "code", ToString(x.steers)>>>> ELSE <<>>)

TabDiffs(u, r, M) ==
    LET m == M.s[u]
        dispatch == [retryHeld |-> m.retryHeld, refused |-> (m.refused /\ m.proc = "none" /\ ~m.closing)] IN
    FieldDiffs(ObsTab(m), RecTab(r.s[u]), TabFields) \o Extra(r.s[u], m)
    \o FieldDiffs(m.rec, r.recovery[u], RecoveryFields)
    \o FieldDiffs(dispatch, r.dispatch[u], <<"retryHeld", "refused">>)

Differences ==
    LET r == Trace[cursor]
        M == Cur
    IN Named("a1", TabDiffs("a1", r, M))
       \o Named("a2", TabDiffs("a2", r, M))
       \o Named("b1", TabDiffs("b1", r, M))
       \o Named("step", FieldDiffs(M.o, RecOut(r), OutFields))
       \o Named("busStop", FieldDiffs(M.busStop, r.busStop, AiList))
       \o Named("curStop", FieldDiffs(M.curStop, r.curStop, AiList))
       \o Named("clock", FieldDiffs([elapsed |-> Elapsed(r.op)], r, <<"elapsed">>))

Matches ==
    LET r == Trace[cursor] IN
    IF bad THEN PrintT(<<"REJECTED at record", cursor, r.op, r.tab,
                         "the operation is not possible in the model's state">>) /\ FALSE
    ELSE IF Differences = <<>> THEN TRUE
    ELSE PrintT(<<"REJECTED at record", cursor, r.op, r.tab, Differences>>) /\ FALSE

-----------------------------------------------------------------------------
(* The rules, along the trace.                                                *)

ObsRestartAnswerTrue == RestartAnswerTrue
ObsRestartPendingIsReal == RestartPendingIsReal
ObsReadyIsSeenAlive == ReadyIsSeenAlive
ObsNoOldDriver == NoOldDriver /\ \A t \in Tabs : Trace[cursor].s[t].strays = 0
ObsBlankSlateHolds == BlankSlateHolds
ObsOnlyThatAi == OnlyThatAi
ObsHeldMailAfterPerson == HeldMailAfterPerson
ObsHoldOnlyWhileOwed == HoldOnlyWhileOwed
ObsHeldMailOnce == HeldMailOnce
ObsMailNeverLost == MailNeverLost
ObsStopStays == StopStays
ObsNothingStartsStopped == NothingStartsStopped
ObsStopEndsDriver == StopEndsDriver
ObsWaitIsReal == WaitIsReal
ObsOnlyThroughGate == OnlyThroughGate
ObsPromptKept == PromptKept

RECURSIVE FalseNames(_)
FalseNames(ps) == IF ps = <<>> THEN <<>> ELSE (IF Head(ps)[2] THEN <<>> ELSE <<Head(ps)[1]>>) \o FalseNames(Tail(ps))

\* Every rule broken at the record, printed record by record, and never failing: the whole trace is read, so a run
\* says which rules the code breaks and where, not only the first (AppRestartObservedSurvey.cfg).
ObsBroken ==
    LET all == << <<"RestartAnswerTrue", ObsRestartAnswerTrue>>, <<"RestartPendingIsReal", ObsRestartPendingIsReal>>,
                  <<"ReadyIsSeenAlive", ObsReadyIsSeenAlive>>, <<"NoOldDriver", ObsNoOldDriver>>,
                  <<"BlankSlateHolds", ObsBlankSlateHolds>>, <<"OnlyThatAi", ObsOnlyThatAi>>,
                  <<"HeldMailAfterPerson", ObsHeldMailAfterPerson>>, <<"HoldOnlyWhileOwed", ObsHoldOnlyWhileOwed>>,
                  <<"HeldMailOnce", ObsHeldMailOnce>>, <<"MailNeverLost", ObsMailNeverLost>>,
                  <<"StopStays", ObsStopStays>>, <<"NothingStartsStopped", ObsNothingStartsStopped>>,
                  <<"StopEndsDriver", ObsStopEndsDriver>>,
                  <<"WaitIsReal", ObsWaitIsReal>>, <<"OnlyThroughGate", ObsOnlyThroughGate>>,
                  <<"PromptKept", ObsPromptKept>> >>
    IN FalseNames(all)
ObsSurvey ==
    ObsBroken = <<>> \/ PrintT(<<"BROKEN at record", cursor, Trace[cursor].op, Trace[cursor].tab, ObsBroken>>)

=============================================================================
