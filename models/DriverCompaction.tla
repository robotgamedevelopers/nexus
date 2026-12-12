-------------------------- MODULE DriverCompaction --------------------------
\* One stream. MSP pairs by item ID. For Grok the terminal names no item,
\* so its adapter supplies the open start's ID after filtering replays.
EXTENDS Naturals, Sequences
VARIABLES active, closed, report
vars == <<active, closed, report>>
Init == /\ active = 0 /\ closed = {} /\ report = "none"

Step(op, key) ==
    LET start == op = "start" /\ active = 0 /\ key \notin closed
        finish == op \in {"ok", "failed"} /\ active = key
    IN /\ active' = IF start THEN key ELSE IF finish THEN 0 ELSE active
       /\ closed' = IF finish THEN closed \cup {key} ELSE closed
       /\ report' = IF start THEN "start" ELSE IF finish THEN op ELSE "none"

Next == \E op \in {"start", "ok", "failed"}, key \in 1..3 : Step(op, key)
Spec == Init /\ [][Next]_vars
NoReplay == active \notin closed
Paired == /\ (report = "start" => active # 0)
          /\ (report \in {"ok", "failed"} => active = 0 /\ closed # {})
=============================================================================
