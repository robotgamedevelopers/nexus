--------------------------- MODULE StoreAsideTrace ---------------------------
(* Trace validation: binds StoreAside.tla to a seeded run of the real store over MemFs (app/store/tests/store_aside_walk.cpp).
   Each record is one step, with what the disk held after it. A
   record the model has no step to ends the run early, which TLC reports as a deadlock. *)
EXTENDS StoreAside, StoreAsideTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "write"      -> Write
      [] r.op = "ack"        -> Ack
      [] r.op = "compact"    -> Compact
      [] r.op = "compacted"  -> Compacted
      [] r.op = "emptyfails" -> EmptyFails
      [] r.op = "tell"       -> Tell
      [] r.op = "putaway"    -> PutAway
      [] r.op = "powercut"   -> PowerCut
      [] r.op = "hurtbatch"  -> Hurting /\ HurtBatch(r.arg)
      [] r.op = "hurtend"    -> Hurting /\ HurtEnd(r.arg)
      [] r.op = "hurtfloor"  -> Hurting /\ HurtFloor
      [] r.op = "find"       -> Find
      [] r.op = "note"       -> Note
      [] r.op = "past"       -> Past
      [] r.op = "empty"      -> Empty
      [] OTHER               -> FALSE

\* What the record saw is what the step leads to: a step with more than one way out goes the code's way.
Saw(r) == r.observed =>
    /\ r.log = log' /\ r.snap = snap'.seq /\ r.floor = floor' /\ r.notes = nnotes' /\ r.pc = pc'
    /\ (r.pc = "open" => /\ r.seq = Max({snap'.seq} \cup Seqs(log'))
                         /\ r.has = snap'.has \cup {n \in Seqs(log') : n > snap'.seq})

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor']) /\ Saw(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
