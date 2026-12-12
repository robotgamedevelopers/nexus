---------------------- MODULE ClientTemplate -----------------------
EXTENDS ClientTemplateMerge, Sequences
CONSTANT Overwrite
VARIABLES revision, snapshot, local, seen, preserved
vars == <<revision, snapshot, local, seen, preserved>>

\* One client per instance, two fields. Publications include a deletion
\* and a field changed back to its first value while the client was away.
Values == << <<1,1>>, <<1,2>>, <<0,1>> >>
Changed == << <<1,1>>, <<1,2>>, <<3,3>> >>
Init ==
    /\ revision = 1 /\ snapshot = 0 /\ seen = 0
    /\ local = <<2,2>> /\ preserved = TRUE
Publish ==
    /\ revision < Len(Values)
    /\ revision' = revision + 1
    /\ UNCHANGED <<snapshot, local, seen, preserved>>
Connect ==
    /\ snapshot' = revision
    /\ UNCHANGED <<revision, local, seen, preserved>>
Edit ==
    /\ \E i \in 1..2 : local' = [local EXCEPT ![i] = 3]
    /\ UNCHANGED <<revision, snapshot, seen, preserved>>
Refuse ==
    /\ snapshot > 0 /\ snapshot' = 0
    /\ UNCHANGED <<revision, local, seen, preserved>>
Accept ==
    /\ snapshot > seen
    /\ local' = IF Overwrite THEN Values[snapshot]
                ELSE Merge(local, seen, Values[snapshot], Changed[snapshot])
    /\ preserved' = (\A i \in 1..2 :
            (Changed[snapshot][i] <= seen \/ (seen = 0 /\ Values[snapshot][i] = 0))
             => local'[i] = local[i])
    /\ seen' = snapshot /\ snapshot' = 0
    /\ UNCHANGED revision
Next == Publish \/ Connect \/ Edit \/ Refuse \/ Accept
Spec == Init /\ [][Next]_vars
OnlyTouchedFields == preserved
ReceiptBound == seen <= revision /\ (snapshot = 0 \/ snapshot \in seen..revision)
====================================================================
