-------------------------- MODULE AppRuntimeTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real AppHost +         *)
(* AppModule manifest/rollback/channel/process/heartbeat/rescue code       *)
(* (app/tests/runtime_walk.cpp) is a behaviour of AppRuntime.tla.          *)
(***************************************************************************)
EXTENDS AppRuntime, AppRuntimeTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "handshake"      -> DoHandshake(r.majOk, r.minOk, r.rollbackOk, r.nowMs)
      [] r.op = "adopt_handover" -> AdoptHandover
      [] r.op = "adopt_lent"     -> AdoptLent
      [] r.op = "mark_ready"     -> MarkReady(r.nowMs)
      [] r.op = "queue_ch"       -> QueueChannel
      [] r.op = "flush_one"      -> FlushOne
      [] r.op = "begin_drain"    -> BeginDrain
      [] r.op = "emit_handover"  -> EmitHandover
      [] r.op = "tick_clock"     -> AdvanceClock(r.nowMs)
      [] r.op = "send_beat"      -> SendHeartbeat(r.nowMs)
      [] r.op = "recv_beat"      -> RecvHeartbeat(r.nowMs)
      [] r.op = "recv_input"     -> RecvInput(r.rescue)
      [] r.op = "close"          -> CloseHost
      [] r.op = "reset"          -> ResetHost(r.requireHandover, r.expectedHeld, r.beatTimeout)
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ phase = r.phase
    /\ requireHandover = r.requireHandover
    /\ expectedHeld = r.expectedHeld
    /\ beatTimeout = r.beatTimeout
    /\ handoverAdopted = r.handoverAdopted
    /\ heldAdopted = r.heldAdopted
    /\ pendingOutbound = r.pendingOutbound
    /\ nowMs = r.nowMs
    /\ (phase /= "refused" => (lastBeatSentMs = r.lastBeatSentMs /\ lastPeerBeatMs = r.lastPeerBeatMs))
    /\ rescueDelivered = r.rescueDelivered
=============================================================================
