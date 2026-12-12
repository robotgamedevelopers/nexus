---------------------- MODULE ClientTemplate -----------------------
EXTENDS ClientTemplateMerge, Sequences
CONSTANTS Overwrite, SkipFlush
VARIABLES revision, durable, snapshot, local, seen, preserved
vars == <<revision, durable, snapshot, local, seen, preserved>>

\* One client per instance, two fields. Publications include a deletion
\* and a field changed back to its first value while the client was away.
Values == << <<1,1>>, <<1,2>>, <<0,1>> >>
Changed == << <<1,1>>, <<1,2>>, <<3,3>> >>
Init ==
    /\ revision = 1 /\ durable = 1 /\ snapshot = 0 /\ seen = 0
    /\ local = <<2,2>> /\ preserved = TRUE
\* Rename makes a new revision visible even if the next directory sync
\* fails or the server process exits. A crash can roll it back until
\* either publication or a connecting reader syncs the directory.
Publish ==
    /\ revision < Len(Values)
    /\ revision' = revision + 1
    /\ UNCHANGED <<durable, snapshot, local, seen, preserved>>
Flush ==
    /\ durable < revision
    /\ durable' = revision
    /\ UNCHANGED <<revision, snapshot, local, seen, preserved>>
PowerLoss ==
    /\ revision' = durable
    /\ snapshot' = 0
    /\ UNCHANGED <<durable, local, seen, preserved>>
Connect ==
    /\ snapshot' = revision
    /\ durable' = IF SkipFlush THEN durable ELSE revision
    /\ UNCHANGED <<revision, local, seen, preserved>>
Edit ==
    /\ \E i \in 1..2 : local' = [local EXCEPT ![i] = 3]
    /\ UNCHANGED <<revision, durable, snapshot, seen, preserved>>
Refuse ==
    /\ snapshot > 0 /\ snapshot' = 0
    /\ UNCHANGED <<revision, durable, local, seen, preserved>>
Accept ==
    /\ snapshot > seen
    /\ local' = IF Overwrite THEN Values[snapshot]
                ELSE Merge(local, seen, Values[snapshot], Changed[snapshot])
    /\ preserved' = (\A i \in 1..2 :
            (Changed[snapshot][i] <= seen \/ (seen = 0 /\ Values[snapshot][i] = 0))
             => local'[i] = local[i])
    /\ seen' = snapshot /\ snapshot' = 0
    /\ UNCHANGED <<revision, durable>>
Next == Publish \/ Flush \/ PowerLoss \/ Connect \/ Edit \/ Refuse \/ Accept
Spec == Init /\ [][Next]_vars
OnlyTouchedFields == preserved
OnlyDurableOffers == seen <= durable /\ snapshot <= durable
ReceiptBound == seen <= revision /\ (snapshot = 0 \/ snapshot \in seen..revision)
====================================================================
