-------------------------- MODULE AppRestartTrace ---------------------------
(* Trace validation of the person's /stop and /restart: binds AppRestart.tla  *)
(* to a seeded run of the code (app/tests/restart_walk.cpp, which drives the  *)
(* real UnifiedServerEngine and records, after every operation, the state the *)
(* code holds). Two checks of the same trace:                                 *)
(*                                                                            *)
(* TraceSpec, invariant Matches (AppRestartTrace.cfg). Record by record, the  *)
(* step from the record before must be the AppRestart action its operation    *)
(* names: the model takes Step(op, tab) from its own state, and its state     *)
(* after must be the recorded one, field for field. A record the model cannot *)
(* reach that way is rejected, and TLC prints which fields differ.            *)
(*                                                                            *)
(* ObservedSpec, the Obs invariants (AppRestartObserved.cfg). AppRestart's    *)
(* invariants, stated of the recorded states themselves with the ghost        *)
(* computed from the recorded operations: which of the owner's rules the code *)
(* breaks, whatever the model's actions say.                                  *)
EXTENDS AppRestart, AppRestartTraceData

VARIABLES cursor,  \* the record the model is at
          bad,     \* the operation of that record was not possible in the model's state before it
          og       \* the ghost of the recorded states (ObservedSpec)

traceVars == <<tab, busStop, busAwait, curStop, out, last, ghost, cursor, bad, og>>

\* The harness of each AI is the walk's choice, written in the trace.
TraceCodexAIs == {CodexAI}

\* A record's state as AppRestart's state record.
RecTab(x) ==
    [proc |-> x.proc, boot |-> x.boot, turn |-> x.turn, intr |-> x.intr, q |-> x.q, stopped |-> x.stopped,
     awaitP |-> x.awaitP, pending |-> x.pending, seen |-> x.seen, down |-> x.down, wr |-> x.wr,
     closing |-> x.closing, stale |-> x.stale,
     said |-> x.said, bh |-> x.bh, bq |-> x.bq]
RecState(r) ==
    [s |-> [a1 |-> RecTab(r.s.a1), a2 |-> RecTab(r.s.a2), b1 |-> RecTab(r.s.b1)],
     busStop |-> r.busStop, busAwait |-> r.busAwait, curStop |-> r.curStop,
     o |-> [spawned |-> r.spawned, gave |-> r.gave, again |-> r.again, pre |-> r.pre, took |-> r.took,
            wrote |-> r.wrote, answer |-> r.answer]]

RecLast(r) == [op |-> r.op, tab |-> r.tab]

TraceInit == Init /\ cursor = 1 /\ bad = FALSE /\ og = Ghost0

TraceNext ==
    IF cursor < Len(Trace)
      THEN LET r == Trace[cursor + 1] IN
           /\ cursor' = cursor + 1
           /\ og' = og
           /\ IF Can(Cur, r.op, r.tab)
                THEN Step(r.op, r.tab) /\ bad' = FALSE
                ELSE UNCHANGED vars /\ bad' = TRUE
      ELSE UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext]_traceVars

\* The fields of the model's state and of the record that differ, in a fixed order, as text.
TabFields == <<"proc", "boot", "turn", "intr", "q", "stopped", "awaitP", "pending", "seen", "down", "wr", "closing",
               "stale", "said", "bh", "bq">>
AiList == <<"a", "b">>
OutFields == <<"spawned", "gave", "again", "pre", "took", "wrote", "answer">>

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
Extra(x) ==
    (IF x.alive # (x.proc = "live" \/ x.closing)
       THEN <<<<"alive", "code", ToString(x.alive), "proc", x.proc>>>> ELSE <<>>)
    \o (IF x.strays # 0 THEN <<<<"strays", "code", ToString(x.strays)>>>> ELSE <<>>)
    \o (IF x.steers # 0 THEN <<<<"steers", "code", ToString(x.steers)>>>> ELSE <<>>)

Differences ==
    LET r == Trace[cursor]
        R == RecState(r)
        M == Cur
    IN Named("a1", FieldDiffs(M.s.a1, R.s.a1, TabFields) \o Extra(r.s.a1))
       \o Named("a2", FieldDiffs(M.s.a2, R.s.a2, TabFields) \o Extra(r.s.a2))
       \o Named("b1", FieldDiffs(M.s.b1, R.s.b1, TabFields) \o Extra(r.s.b1))
       \o Named("step", FieldDiffs(M.o, R.o, OutFields))
       \o Named("busStop", FieldDiffs(M.busStop, R.busStop, AiList))
       \o Named("busAwait", FieldDiffs(M.busAwait, R.busAwait, AiList))
       \o Named("curStop", FieldDiffs(M.curStop, R.curStop, AiList))

Matches ==
    LET r == Trace[cursor] IN
    IF bad THEN PrintT(<<"REJECTED at record", cursor, r.op, r.tab,
                         "the operation is not possible in the model's state">>) /\ FALSE
    ELSE IF Differences = <<>> THEN TRUE
    ELSE PrintT(<<"REJECTED at record", cursor, r.op, r.tab, Differences>>) /\ FALSE

-----------------------------------------------------------------------------
(* The rules, of the code's recorded states.                                  *)

ObsInit == Init /\ cursor = 1 /\ bad = FALSE /\ og = Ghost0

ObsNext ==
    IF cursor < Len(Trace)
      THEN LET r == Trace[cursor + 1] IN
           /\ cursor' = cursor + 1
           /\ og' = GhostNext(og, r.op, r.tab, RecState(Trace[cursor]), RecState(r))
           /\ UNCHANGED <<tab, busStop, busAwait, curStop, out, last, ghost, bad>>
      ELSE UNCHANGED traceVars

ObservedSpec == ObsInit /\ [][ObsNext]_traceVars

Obs == RecState(Trace[cursor])
ObsLast == RecLast(Trace[cursor])

ObsRestartAnswerTrue == RestartAnswerTrueOf(Obs, og, ObsLast)
ObsRestartPendingIsReal == RestartPendingIsRealOf(Obs, og, ObsLast)
ObsReadyIsSeenAlive == ReadyIsSeenAliveOf(Obs, og, ObsLast)
ObsNoOldDriver == NoOldDriverOf(Obs, og, ObsLast) /\ \A t \in Tabs : Trace[cursor].s[t].strays = 0
ObsBlankSlateHolds == BlankSlateOf(Obs, og, ObsLast)
ObsOnlyThatAi == OnlyThatAiOf(Obs, og, ObsLast)
ObsHeldMailAfterPerson == HeldMailAfterPersonOf(Obs, og, ObsLast)
ObsHoldOnlyWhileOwed == HoldOnlyWhileOwedOf(Obs, og, ObsLast)
ObsHeldMailOnce == HeldMailOnceOf(Obs, og, ObsLast)
ObsMailNeverLost == MailNeverLostOf(Obs, og, ObsLast)
ObsStopStays == StopStaysOf(Obs, og, ObsLast)
ObsNothingStartsStopped == NothingStartsStoppedOf(Obs, og, ObsLast)

RECURSIVE FalseNames(_)
FalseNames(ps) == IF ps = <<>> THEN <<>> ELSE (IF Head(ps)[2] THEN <<>> ELSE <<Head(ps)[1]>>) \o FalseNames(Tail(ps))

\* Every rule the recorded state breaks, printed record by record, and never failing: the whole trace is read, so
\* a run says which rules the code breaks and where, not only the first (AppRestartObservedSurvey.cfg).
ObsBroken ==
    LET all == << <<"RestartAnswerTrue", ObsRestartAnswerTrue>>, <<"RestartPendingIsReal", ObsRestartPendingIsReal>>,
                  <<"ReadyIsSeenAlive", ObsReadyIsSeenAlive>>, <<"NoOldDriver", ObsNoOldDriver>>,
                  <<"BlankSlateHolds", ObsBlankSlateHolds>>, <<"OnlyThatAi", ObsOnlyThatAi>>,
                  <<"HeldMailAfterPerson", ObsHeldMailAfterPerson>>, <<"HoldOnlyWhileOwed", ObsHoldOnlyWhileOwed>>,
                  <<"HeldMailOnce", ObsHeldMailOnce>>, <<"MailNeverLost", ObsMailNeverLost>>,
                  <<"StopStays", ObsStopStays>>, <<"NothingStartsStopped", ObsNothingStartsStopped>> >>
    IN FalseNames(all)
ObsSurvey ==
    ObsBroken = <<>> \/ PrintT(<<"BROKEN at record", cursor, Trace[cursor].op, Trace[cursor].tab, ObsBroken>>)

=============================================================================
