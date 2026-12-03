------------------------- MODULE ConfigJournalTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the config helper's      *)
(* store code (tools/config/local.go: Write, openLocal and the reader,     *)
(* entries) is a behaviour of ConfigJournal.tla.                           *)
(*                                                                         *)
(* The walk (journalWalk, tools/config/local_walk_test.go) writes at random *)
(* and crashes a write after its truncate, its append or its sync, keeping *)
(* any part of the journal a machine that stopped could keep. It writes    *)
(* ConfigJournalTraceData.tla: Trace, one record per step, the step's      *)
(* action and then what is on disk (state.json's inline entries, committed *)
(* length in entries and next id; the journal's entries, a torn last line  *)
(* as <<0, 0>>) and the history a fresh reader of the code sees.           *)
(*                                                                         *)
(* Each step takes the action the record names and pins the next state to  *)
(* the record, the model's View to the code's reader among it: a state the *)
(* code reached that the action does not give has no step, and TLC        *)
(* reports a deadlock. ConfigJournal's invariants are checked on the trace *)
(* too, HistoryExact among them: the code's reader sees exactly the        *)
(* committed writes.                                                       *)
(***************************************************************************)
EXTENDS ConfigJournal, ConfigJournalTraceData

VARIABLE l

traceVars == <<vars, l>>

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Pin(r) ==
    /\ inline' = r.inline
    /\ committed' = r.committed
    /\ nextId' = r.nextId
    /\ journal' = r.journal
    /\ pc' = r.pc
    /\ View' = r.view   \* the code's reader is the model's

Do(r) ==
    CASE r.op = "Truncate" -> Truncate
      [] r.op = "Append"   -> AppendEntry
      [] r.op = "Sync"     -> Sync
      [] r.op = "Commit"   -> Commit
      [] r.op = "Crash"    -> Crash
      [] OTHER             -> FALSE

TraceInit ==
    /\ l = 1
    /\ Init
    /\ inline = Trace[1].inline
    /\ committed = Trace[1].committed
    /\ nextId = Trace[1].nextId
    /\ journal = Trace[1].journal
    /\ View = Trace[1].view

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Do(Trace[l + 1])
    /\ Pin(Trace[l + 1])

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars
=============================================================================
