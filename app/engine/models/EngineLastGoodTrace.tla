------------------------- MODULE EngineLastGoodTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a seeded walk of the real             *)
(* LastGoodBundle over a real StarlarkHost, a real game tree on disk and a *)
(* real A2 store on the crash-simulating MemFs                             *)
(* (app/tests/engine_last_good_walk.cpp) is a behaviour of                 *)
(* EngineLastGood.tla (Mode "code"), state by state.                       *)
(***************************************************************************)
EXTENDS EngineLastGood, EngineLastGoodTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "edit"           -> Edit(r.disk)
      [] r.op = "upgrade"        -> Upgrade
      [] r.op = "boot"           -> Boot
      [] r.op = "open_ok"        -> OpenOk
      [] r.op = "keep"           -> Keep
      [] r.op = "keep_fails"     -> KeepFails
      [] r.op = "reload"         -> Reload
      [] r.op = "reload_refused" -> ReloadRefused
      [] r.op = "crash"          -> Crash
      [] OTHER                   -> FALSE

TraceInit ==
    /\ cursor = 1
    /\ Init
    /\ disk = Trace[1].disk

TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ disk = r.disk
    /\ keptSrc = r.keptSrc
    /\ keptSum = r.keptSum
    /\ booted = r.booted
    /\ opened = r.opened
    /\ source = r.source
    /\ live = r.live
    /\ pending = r.pending
    /\ told = r.told
    /\ keptCompiles = r.keptCompiles
=============================================================================
