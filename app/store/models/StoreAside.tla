----------------------------- MODULE StoreAside -----------------------------
(***************************************************************************)
(* A damaged log opens as a prefix with no hole. A damaged snapshot is    *)
(* refused: open does not yield an empty state while a snapshot existed.  *)
(*                                                                         *)
(* Bug = "none"      the recovery above.                                   *)
(* Bug = "dropsnap"  reversed: open empty although a snapshot existed.     *)
(* Bug = "afterhole" reversed: apply a record that sits after a hole.      *)
(*                                                                         *)
(* A batch header has no clock. The model uses record numbers only.        *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Bug

VARIABLES
    snapshot,   \* "absent" or "present": a snapshot file existed
    damaged,    \* the snapshot bytes do not check
    log,        \* sequence of "ok" or "bad" record slots
    opened,
    applied,    \* record numbers applied: 0 is the snapshot, 1..k the log prefix
    refused

vars == <<snapshot, damaged, log, opened, applied, refused>>

MaxLen == 3
Slots == {"ok", "bad"}

PossibleLogs ==
    { <<>> }
    \union { <<a>> : a \in Slots }
    \union { <<a, b>> : a \in Slots, b \in Slots }
    \union { <<a, b, c>> : a \in Slots, b \in Slots, c \in Slots }

\* Longest prefix of intact slots with no hole. The next slot, if any, is bad.
\* IF does not read the slot past the end.
HoleFreePrefix(lg) ==
    LET n == Len(lg)
        stops(k) == IF k = n THEN TRUE ELSE lg[k + 1] = "bad"
    IN CHOOSE k \in 0..n :
        /\ \A i \in 1..k : lg[i] = "ok"
        /\ stops(k)

Init ==
    /\ snapshot \in {"absent", "present"}
    /\ damaged \in BOOLEAN
    /\ (damaged => snapshot = "present")
    /\ log \in PossibleLogs
    /\ opened = FALSE
    /\ applied = <<>>
    /\ refused = FALSE

\* Apply only the intact prefix. A damaged snapshot is not opened empty.
Open ==
    /\ ~opened /\ ~refused
    /\ IF damaged THEN
         /\ refused' = TRUE
         /\ opened' = FALSE
         /\ applied' = <<>>
         /\ UNCHANGED <<snapshot, damaged, log>>
       ELSE
         LET k == HoleFreePrefix(log)
             seqs == [i \in 1..k |-> i]
             base == IF snapshot = "present" THEN <<0>> ELSE <<>>
         IN /\ opened' = TRUE
            /\ refused' = FALSE
            /\ applied' = base \o seqs
            /\ UNCHANGED <<snapshot, damaged, log>>

\* Reversed witness: discard the snapshot and open with nothing applied.
DropSnap ==
    /\ Bug = "dropsnap"
    /\ ~opened
    /\ snapshot = "present"
    /\ opened' = TRUE
    /\ applied' = <<>>
    /\ refused' = FALSE
    /\ UNCHANGED <<snapshot, damaged, log>>

\* Reversed witness: apply one intact record that sits after the first hole.
\* An empty later set disables the action, so CHOOSE is not run on it.
AfterHole ==
    /\ Bug = "afterhole"
    /\ ~opened
    /\ LET k == HoleFreePrefix(log)
           later == {j \in 1..Len(log) : j > k /\ log[j] = "ok"}
       IN IF later = {} THEN FALSE
          ELSE /\ opened' = TRUE
               /\ refused' = FALSE
               /\ applied' = LET j == CHOOSE x \in later : TRUE
                             IN [i \in 1..(k + 1) |-> IF i <= k THEN i ELSE j]
               /\ UNCHANGED <<snapshot, damaged, log>>

Next == Open \/ DropSnap \/ AfterHole

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ snapshot \in {"absent", "present"}
    /\ damaged \in BOOLEAN
    /\ (damaged => snapshot = "present")
    /\ log \in PossibleLogs
    /\ opened \in BOOLEAN
    /\ refused \in BOOLEAN
    /\ applied \in Seq(0..MaxLen)

\* Applied record numbers are a hole-free prefix: nothing past the first bad slot.
AppliedIsPrefix ==
    \/ ~opened
    \/ LET k == HoleFreePrefix(log)
           nums == {applied[i] : i \in DOMAIN applied}
       IN /\ \A n \in nums : n = 0 \/ n \in 1..k
          /\ \A i, j \in DOMAIN applied : i < j => applied[i] < applied[j]

\* A successful open is not empty when a snapshot existed.
SnapshotNotEmptied ==
    ~(opened /\ snapshot = "present" /\ applied = <<>>)

=============================================================================
