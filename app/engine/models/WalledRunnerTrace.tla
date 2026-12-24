------------------------- MODULE WalledRunnerTrace -------------------------
EXTENDS WalledRunner, WalledRunnerTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(e) ==
    CASE e.op = "open_conn"          -> OpenConn(e.conn)
      [] e.op = "close_conn"         -> CloseConn(e.conn)
      [] e.op = "submit"             -> SubmitRun(e.conn, e.broker)
      [] e.op = "spawn"              -> SpawnProcess(e.run)
      [] e.op = "register_cancel"    -> RegisterLiveCancel(e.run)
      [] e.op = "cancel_or_timeout"  -> CancelOrTimeout(e.run)
      [] e.op = "leader_exit"        -> LeaderExitGroupAlive(e.run)
      [] e.op = "sweep_group"        -> SweepGroupBeforeReap(e.run)
      [] e.op = "reap_leader"        -> ReapLeader(e.run)
      [] e.op = "final_drain"        -> FinalPipeDrainStep(e.run, e.eof)
      [] e.op = "finish_worker"      -> ClosePipesAndFinishWorker(e.run)
      [] e.op = "emit_chunk"         -> EmitStreamChunk(e.run)
      [] e.op = "drain_stream"       -> DrainStreamOnLoop(e.run)
      [] e.op = "deliver_completion" -> DeliverCompletion(e.run)
      [] e.op = "reclaim_worker"     -> ReclaimCompletedWorker(e.run)
      [] OTHER                       -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters ONLY at end of Trace (cursor = Len(Trace)); run WITHOUT -deadlock so any disabled step deadlocks immediately.
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET e == Trace[cursor] IN
    /\ nextRun = e.nextRun
    /\ \A c \in ConnSlots : connOpen[c] = e.connOpen[c]
    /\ \A r \in Runs :
        /\ phase[r] = e.phase[r]
        /\ groupAlive[r] = e.groupAlive[r]
        /\ leaderExited[r] = e.leaderExited[r]
        /\ leaderReaped[r] = e.leaderReaped[r]
        /\ pipesOpen[r] = e.pipesOpen[r]
        /\ drainSteps[r] = e.drainSteps[r]
        /\ streamQueued[r] = e.streamQueued[r]
        /\ retired[r] = e.retired[r]
        /\ repliesDelivered[r] = e.repliesDelivered[r]
        /\ brokerRun[r] = e.brokerRun[r]
        /\ scratch[r] = e.scratch[r]
        /\ seatRootsGranted[r] = e.seatRootsGranted[r]
=============================================================================
