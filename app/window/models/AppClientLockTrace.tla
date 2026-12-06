------------------------ MODULE AppClientLockTrace -------------------------
EXTENDS Sequences, Integers, TLC, AppClientLockTraceData

VARIABLES cursor, stepValid

vars == <<cursor, stepValid>>

ValidRecord(r) ==
    /\ r.state \in {"locked", "prompting", "unlocked"}
    /\ (r.state # "unlocked") => (~r.frameDrew /\ ~r.audioPlayed /\ ~r.inputDelivered)
    /\ (r.op = "starlark") => r.refused
    /\ (r.op = "unlock") => (r.state = "unlocked")
    /\ (r.op = "relock" \/ r.op = "idle") => (r.state = "locked" /\ ~r.frameDrew)

Init ==
    /\ cursor = 1
    /\ stepValid = (Len(Trace) >= 1 /\ ValidRecord(Trace[1]))

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ stepValid' = ValidRecord(Trace[cursor'])
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches ==
    /\ stepValid
    /\ ValidRecord(Trace[cursor])
=============================================================================
