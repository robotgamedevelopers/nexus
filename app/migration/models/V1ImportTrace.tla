--------------------------- MODULE V1ImportTrace ---------------------------
(* Trace validation: binds V1Import.tla to seeded runs of the real importer (nexus::app::migration::run_import and
   check_state_dir_openable) in app/migration/tests/importer_walk.cpp. Each record is one step the code took, with the
   state the code and the disk were in after it. The walk also plays a v1 that is still running: it changes a v1 file
   between the importer's steps (v1_write), saying whether the importer had already read that file in this read of v1
   (hit); the code must then read again (v1_changed) before it takes its snapshot (verified). *)
EXTENDS V1Import, V1ImportTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "begin"          -> Begin
      [] r.op = "read_kind"      -> ReadKind
      [] r.op = "v1_write"       -> V1Write(r.hit)
      [] r.op = "v1_changed"     -> Reread
      [] r.op = "verified"       -> Verified
      [] r.op = "refuse"         -> Refuse
      [] r.op = "start"          -> Start
      [] r.op = "write_kind"     -> WriteKind(r.kind)
      [] r.op = "seal"           -> Seal
      [] r.op = "unmark"         -> Unmark
      [] r.op = "crash"          -> Crash
      [] r.op = "engine_open"    -> EngineOpen
      [] r.op = "engine_refused" -> EngineRefused
      [] r.op = "engine_close"   -> EngineClose
      [] r.op = "clear"          -> Clear
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.dir = DirState
    /\ r.run = run
    /\ r.written = written
    /\ r.marker = marker
    /\ r.receipt = receipt
    /\ r.engineOpen = engineOpen
    /\ r.v1Changed = v1Changed
    /\ r.attempt = attempt
=============================================================================
