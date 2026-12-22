-------------------------- MODULE AppRestartTrace ---------------------------
(* The walk's trace, checked against the same facts as AppRestart. The trace  *)
(* is a list of records, so this check stays inside the 120s timeout. A full  *)
(* trace-equality of every engine state is not what this module does.         *)
EXTENDS AppRestartTraceData, Sequences, Integers, TLC

VARIABLE cursor

TraceInit == cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 ELSE UNCHANGED cursor
TraceSpec == TraceInit /\ [][TraceNext]_cursor

Matches ==
    LET r == Trace[cursor] IN
        /\ r.driver_stop = r.bus_stop
        /\ r.reported_ready => r.proc = "ready"
        /\ r.named_fail => ~r.reported_ready /\ r.driver_stop
        /\ r.del1 <= 1 /\ r.del2 <= 1
        /\ r.seen1 => r.place1 # "none" \/ r.taken1
        /\ r.seen2 => r.place2 # "none" \/ r.taken2
        /\ r.del1 > 0 => r.person
        /\ ~r.zombie
        /\ r.proc \in {"none", "starting", "ready", "dying"}

=============================================================================
