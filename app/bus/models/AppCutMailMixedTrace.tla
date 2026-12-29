------------------------ MODULE AppCutMailMixedTrace ------------------------
\* The original random walk flattens a turn into a list of messages.
\* Here each transition consumes one real EngineBusWakeSink offer and its
\* outcome. The plan depends only on the fixture number. Refused attempts
\* must be silent, and every final bus receipt must name its accepting take.
EXTENDS AppCutMailMixedData, AppCutMailMixedCases

VARIABLE cursor
Plan == Expected(Scenario)
Limit == IF Scenario \in {8101, 8102} THEN 16777216 ELSE 1048576
Replaying == Scenario \in {8103, 8106}
Replayed(id) == (Scenario = 8103 /\ id \in {1,2}) \/ (Scenario = 8106 /\ id = 2)
Rows == Observed.rows
InBatch(ids) == {ids[k] : k \in DOMAIN ids}
Self(id) == Plan.owners[id] = "self"
Large(id) == Scenario \in {8103,8104,8105,8107} /\ id \in {1,2}

\* In these fixtures both large bodies contain 600 KiB of plain ASCII
\* apiece. Their concatenation cannot fit even before adding the envelope.
\* Deferral of mixed ownership takes precedence when a queue already exists.
CheckTake(j) ==
    LET a == Attempts[j]
        spec == Plan.calls[j]
        ids == InBatch(spec.ids)
    IN /\ a.ids = spec.ids /\ a.rendered = spec.ids
       /\ a.peer = (\E id \in ids : ~Self(id))
       /\ a.own = (\E id \in ids : Self(id))
       /\ a.steer = (Scenario = 8104)
       /\ a.attempt > 0
       /\ a.fresh = IF j = 1 THEN ~Replaying ELSE Plan.calls[j-1].split # "none" /\ ~Replaying
       /\ Scenario = 8101 => a.emitted = 1
       /\ Scenario = 8102 => a.emitted = IF j = 4 THEN 1 ELSE 0
       /\ (Scenario = 8105 /\ j = 4) => a.emitted = 1
       /\ Replaying => a.emitted = 0
       /\ j > 1 => a.attempt > Attempts[j-1].attempt
       /\ (a.rank > 0) = Replaying
       /\ a.rank = Attempts[1].rank
       /\ a.split = spec.split
       /\ a.accepted = ~spec.busy
       /\ a.busy = spec.busy
       /\ spec.busy => a.emitted = 0
       /\ (a.bytes > Limit) = (Large(1) /\ {1,2} \subseteq ids)
       /\ spec.split # "none" =>
           /\ j < Len(Attempts)
           /\ LET next == Attempts[j+1]
                  n == Len(next.ids)
              IN /\ next.fresh = a.fresh
                 /\ n > 0 /\ n < Len(a.ids)
                 /\ next.ids = SubSeq(a.ids,1,n)
                 /\ IF spec.split = "oldest"
                       THEN n = 1 /\ a.bytes > Limit
                       ELSE /\ \A k \in 1..n : Self(a.ids[k]) = Self(a.ids[1])
                            /\ Self(a.ids[n+1]) # Self(a.ids[1])

\* Sequences retain duplicates. Go-on has token 0, never a peer receipt.
CheckReceipt(id) ==
    LET row == Rows[id]
        took == {j \in DOMAIN Plan.calls :
                    ~Plan.calls[j].busy /\ id \in InBatch(Plan.calls[j].ids)}
    IN /\ row.token = id /\ row.owner = Plan.owners[id]
       /\ row.stage = 3 /\ row.attempt > 0
       /\ row.marked = Replayed(id)
       /\ Large(id) => row.bytes = 614408
       /\ IF Scenario = 8106 /\ id = 1
             THEN took = {} /\ row.attempt = Checkpoint.rows[id].attempt
             ELSE \E j \in took : took = {j} /\ row.attempt = Attempts[j].attempt

\* Mock frames name a turn. Compare against the driver's state sampled at write time.
ActiveWrites(snapshot) ==
    \A k \in DOMAIN snapshot.writes :
        LET w == snapshot.writes[k] IN w.active > 0 /\ w.turn = w.active

CheckBoundary ==
    CASE Scenario = 8102 ->
        /\ Checkpoint.writes = <<>> /\ Checkpoint.queue = <<>>
        /\ Checkpoint.opening = Attempts[2].attempt
        /\ Checkpoint.unwritten = <<Checkpoint.opening>>
        /\ Checkpoint.rows[1].attempt = Checkpoint.opening
        /\ Checkpoint.rows[1].stage = 3
        /\ Checkpoint.rows[2].attempt = 0 /\ Checkpoint.rows[2].stage = 0
      [] Scenario = 8104 ->
        /\ Checkpoint.turn > 0
        /\ Observed.turn = Checkpoint.turn
      [] Scenario = 8105 ->
        /\ Len(Checkpoint.writes) = 1 /\ Checkpoint.writes[1].ids = <<0>>
        /\ Attempts[3].emitted = 1
        /\ Checkpoint.queue = <<[ids |-> <<1>>, attempt |-> Attempts[3].attempt, rank |-> 0]>>
        /\ Checkpoint.rows[1].attempt = Attempts[3].attempt
        /\ Checkpoint.rows[1].stage = 3
        /\ \A k \in {2,3} : Checkpoint.rows[k].stage = 0 /\ Checkpoint.rows[k].attempt = 0
      [] Replaying ->
        /\ \A id \in DOMAIN Rows :
            /\ Checkpoint.rows[id].stage = 3 /\ ~Checkpoint.rows[id].marked
            /\ Checkpoint.rows[id].attempt < Attempts[1].rank
            /\ Attempts[1].rank < Attempts[1].attempt
        /\ IF Scenario = 8106
              THEN /\ Checkpoint.rows[1].attempt = Checkpoint.rows[2].attempt
                   /\ Len(Checkpoint.writes) = 1 /\ Checkpoint.writes[1].ids = <<1,2>>
              ELSE /\ Checkpoint.rows[1].attempt # Checkpoint.rows[2].attempt
                   /\ Parked.writes = <<>>
                   /\ Parked.queue = <<[ids |-> <<1>>, attempt |-> Attempts[2].attempt, rank |-> Attempts[1].rank],
                                        [ids |-> <<2>>, attempt |-> Attempts[3].attempt, rank |-> Attempts[1].rank],
                                        [ids |-> <<3>>, attempt |-> 0, rank |-> 0]>>
      [] OTHER -> TRUE

MixedMatches ==
    /\ Scenario \in Cases
    /\ Len(Attempts) = Len(Plan.calls)
    /\ Len(Rows) = Len(Plan.owners)
    /\ cursor > 0 => CheckTake(cursor)
    /\ cursor = Len(Attempts) =>
        /\ CheckBoundary
        /\ Scenario \notin {8101,8102} => ActiveWrites(Checkpoint) /\ ActiveWrites(Observed)
        /\ Observed.queue = <<>> /\ Observed.unwritten = <<>>
        /\ \A id \in DOMAIN Rows :
            /\ CheckReceipt(id)
            /\ IF Scenario \in {8101,8104} THEN TRUE ELSE Rows[id].serial = Checkpoint.rows[id].serial
        /\ Len(Observed.writes) = Len(Plan.writes)
        /\ \A k \in DOMAIN Plan.writes :
            LET w == Observed.writes[k] IN
            /\ w.ids = Plan.writes[k] /\ w.bytes <= Limit
            /\ Scenario \in {8101,8102} => w.inputIds = w.ids
            /\ Scenario \notin {8101,8102} =>
                /\ w.steer = (Scenario = 8104)
                /\ IF Scenario = 8104 THEN w.turn = Checkpoint.turn
                   ELSE w.turn > 0 /\ (k > 1 => w.turn > Observed.writes[k-1].turn)
            /\ w.marked = (\E id \in InBatch(w.ids) : Replayed(id))

Init == cursor = 0
Next == IF cursor < Len(Attempts) THEN cursor' = cursor+1 ELSE UNCHANGED cursor
Spec == Init /\ [][Next]_cursor
=============================================================================
