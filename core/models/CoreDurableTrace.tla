--------------------------- MODULE CoreDurableTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real durable_replace   *)
(* is a behaviour of CoreDurable.tla (Mode "replace").                     *)
(* core/tests/durable_walk.cpp writes version after version of a file in a *)
(* seeded walk, each through internal::durable_replace_until, stopped at a  *)
(* random step as a process that died there (then written again) or run   *)
(* whole, and writes CoreDurableTraceData.tla: Trace[1] the start, then one *)
(* record per step the code took; a call's last record (and a death) with  *)
(* what a reader then finds: the target's version (-1 for not whole) and    *)
(* whether the temporary exists.                                            *)
(* The code cannot see the disk apart from memory, so the trace takes no    *)
(* write-back or power-failure step; the model checks those.               *)
(***************************************************************************)
EXTENDS CoreDurable, CoreDurableTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"    -> Open
      [] r.op = "write"   -> Write
      [] r.op = "sync"    -> Sync
      [] r.op = "close"   -> Close
      [] r.op = "rename"  -> Rename
      [] r.op = "syncdir" -> SyncDir
      [] r.op = "die"     -> Die
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* Checked where the code looked: after each call (its last record) and at a death.
Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.target = VersionOf(dataMem[dirMem["target"]])
        /\ r.temp = (dirMem["temp"] # 0)
=============================================================================
