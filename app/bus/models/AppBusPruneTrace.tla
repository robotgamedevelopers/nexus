--------------------------- MODULE AppBusPruneTrace ---------------------------
(* app_bus_prune_walk's records (AppBusPruneTraceData) replayed through AppBusPrune: each step is the action the  *)
(* walk took on the real BusEngine, and after each the code's own state must be the model's (Matches).            *)
EXTENDS AppBusPrune, AppBusPruneTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "send"     -> Send(r.from, r.to)
      [] r.op = "take"     -> Take(r.msgs, r.wakes, r.timers, r.tells)
      [] r.op = "deliver"  -> Deliver(r.msgs, r.wakes, r.timers)
      [] r.op = "archive"  -> Archive(r.sess, r.cont, r.unsure)
      [] r.op = "restore"  -> Restore(r.sess)
      [] r.op = "schedule" -> Schedule(r.wnum)
      [] r.op = "aside"    -> SetAsideWake(r.wnum)
      [] r.op = "revive"   -> ReviveWake(r.wnum)
      [] r.op = "timer"    -> ScheduleTimer(r.tnum)
      [] r.op = "tick"     -> Tick
      [] r.op = "none"     -> Idle
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.arch = arch
    /\ r.msg_count = msgCount
    /\ r.msg_to = msgTo
    /\ r.msg_from = msgFrom
    /\ r.stage = stage
    /\ r.told = told
    /\ r.wake = wake
    /\ r.mark = mark
    /\ r.aside = aside
    /\ r.fired = lastFired
    /\ r.tset = tset
    /\ r.tdue = tdue
    /\ r.tout = tout
    /\ r.tout_idx = toutIdx
    /\ r.tmark = tmark
=============================================================================
