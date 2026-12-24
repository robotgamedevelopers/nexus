-------------------------- MODULE AppBusKeptTrace --------------------------
(* The real BusEngine's steps (app/bus/tests/kept_walk.cpp) as AppBusKept's: every step below is an action of the model,
   and a record it has no action for stops the trace, which TLC reports as a deadlock. The walk's store writes down what
   the bus asks of it, in order:
     load     the bus read the store whole: the model reads only when what it keeps is not usable
     commit   the store then holds `goal`: the model begins from what it keeps, writes or erases each record that
              differs, one after another, and commits. A bus that did not read when it had to cannot begin
     refused  the same, wanted and refused (a conflict, or a disk error)
     outside  another wrote one record
     take     a reader took a snapshot
     view     what the bus says it holds (kept) and what the reader's snapshot reads now (reads) *)
EXTENDS AppBusKept, TLC, AppBusKeptTraceData
VARIABLE cursor

r == Trace[cursor]
Next1 == cursor' = cursor + 1
Differs == {k \in Keys : Value(work.rows, k) # r.goal[k]}
Least(S) == CHOOSE k \in S : \A j \in S : k <= j

Operation(Last) ==
    IF ~work.on THEN Begin /\ UNCHANGED cursor
    ELSE IF Differs # {}
    THEN LET k == Least(Differs) IN
         (IF r.goal[k] = None THEN Erase(k) ELSE Write(k, r.goal[k])) /\ UNCHANGED cursor
    ELSE Last /\ Next1

TraceNext ==
    IF cursor > Len(Trace) THEN UNCHANGED <<vars, cursor>>
    ELSE CASE r.op = "load" -> Load /\ Next1
           [] r.op = "commit" -> Operation(Commit)
           [] r.op = "refused" -> Operation(Refused)
           [] r.op = "outside" -> (\E k \in {k \in Keys : store.recs[k] # r.goal[k]} :
                                       Outside(k, r.goal[k]) /\ store'.recs = r.goal) /\ Next1
           [] r.op = "take" -> TakeRead /\ Next1
           [] r.op = "view" -> /\ Usable /\ Reads(kept.rows) = r.kept
                               /\ read.on => Reads(read.rows) = r.reads
                               /\ UNCHANGED vars /\ Next1

TraceSpec == Init /\ cursor = 1 /\ [][TraceNext]_<<vars, cursor>>
=============================================================================
