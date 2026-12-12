------------------------------- MODULE FirstOpen -------------------------------
(* Each record captures the image just before an operation (ack follows commit).
   The walk independently reboots every image, dropping unsynced names and bytes. *)
EXTENDS Naturals, Sequences, FirstOpenData

(* Check the walk by operation, independent of the number of flushes. *)
CutCoverage ==
    {"mkdir", "list", "open_append", "syncdir", "write", "sync", "ack"}
        \subseteq {Trace[j].op : j \in DOMAIN Trace}

VARIABLE i
Init == i = 1
Next == IF i < Len(Trace) THEN i' = i + 1 ELSE UNCHANGED i
Spec == Init /\ [][Next]_i

PublishedBeforeLog ==
    Trace[i].op \in {"open_append", "syncdir", "write", "sync", "ack"} => Trace[i].published

FirstAckDurable ==
    /\ Trace[Len(Trace)].op = "ack"
    /\ Trace[i].recovered = (Trace[i].op = "ack")

(* At the terminal cut, compare the sequence served by a writable reopen
   with the sequence after immediately rebooting the same disk image. *)
ReplayDurable == i = Len(Trace) => (Served = 1 /\ AfterPowerLoss = Served)
================================================================================
