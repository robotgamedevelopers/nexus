---------------------------- MODULE V1GateTrace ----------------------------
(* Trace validation: binds V1Gate.tla to seeded runs of the real gate (nexus::app::migration::release_v1_gate) in
   app/migration/tests/importer_gate_walk.cpp. Each record is one step, with the state the code, v1's lock and the v2
   store were in after it. *)
EXTENDS V1Gate, V1GateTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "v1_start"       -> V1Start
      [] r.op = "v1_stop"        -> V1Stop
      [] r.op = "v1_work"        -> V1Work
      [] r.op = "engine_open"    -> EngineOpen
      [] r.op = "engine_close"   -> EngineClose
      [] r.op = "gate_locked"    -> GateLock
      [] r.op = "gate_refused"   -> GateRefusedV1 \/ GateRefusedV2 \/ GateRefusedStale \/ GateRefusedPart
      [] r.op = "gate_committed" -> GateCommit
      [] r.op = "gate_done"      -> GateDone
      [] r.op = "import"         -> Import
      [] OTHER                   -> FALSE

TraceInit == Init /\ v1 = Trace[1].v1 /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.v1 = v1
    /\ r.lock = lock
    /\ r.phase = phase
    /\ r.gated = gated
    /\ r.live = live
    /\ r.engineOpen = engineOpen
    /\ r.moved = moved
    /\ r.whole = whole
=============================================================================
