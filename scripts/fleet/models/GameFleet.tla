------------------------------ MODULE GameFleet ------------------------------
(***************************************************************************)
(* Game Layer S5 & S6: Fleet Records (nova-config) and Fleet Orchestration *)
(* (nova-fleet) in Starlark.                                               *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Actors, Kinds, Names, Runs, MaxRev, Mode

Modes == {"ok", "unauthwrite", "unhistoredmutation", "duplicaterunid", "unapprovedapply", "overdueignored", "nonadminplay",
          "nonadminend"}
ASSUME Mode \in Modes
ASSUME MaxRev \in Nat

HasWriteGrant(a, k) ==
    \/ a = "admin"
    \/ (a = "ai_grant" /\ k \in Kinds)

HasPlayGrant(a) == a = "admin"

VARIABLES
    records,            \* [Kinds \X Names -> 0..MaxRev]
    invDigest,          \* 0..MaxRev
    approvedDigest,     \* 0..MaxRev
    guardOk,            \* BOOLEAN
    rev,                \* 0..MaxRev
    historyCount,       \* 0..MaxRev
    unauthWrites,       \* 0..2
    runState,           \* [Runs -> {"idle", "active", "done", "cancelled"}]
    runExecCount,       \* [Runs -> 0..2]
    unapprovedApplies,  \* 0..2
    nonAdminPlays,      \* 0..2
    rentedOverdue,      \* BOOLEAN
    overdueReported     \* BOOLEAN

vars == <<records, invDigest, approvedDigest, guardOk, rev, historyCount, unauthWrites,
          runState, runExecCount, unapprovedApplies, nonAdminPlays, rentedOverdue, overdueReported>>

TypeOK ==
    /\ records \in [Kinds \X Names -> 0..MaxRev]
    /\ invDigest \in 0..MaxRev
    /\ approvedDigest \in 0..MaxRev
    /\ guardOk \in BOOLEAN
    /\ rev \in 0..MaxRev
    /\ historyCount \in 0..MaxRev
    /\ unauthWrites \in 0..2
    /\ runState \in [Runs -> {"idle", "active", "done", "cancelled"}]
    /\ runExecCount \in [Runs -> 0..2]
    /\ unapprovedApplies \in 0..2
    /\ nonAdminPlays \in 0..2
    /\ rentedOverdue \in BOOLEAN
    /\ overdueReported \in BOOLEAN

Init ==
    /\ records = [p \in Kinds \X Names |-> 0]
    /\ invDigest = 0
    /\ approvedDigest = 0
    /\ guardOk = TRUE
    /\ rev = 0
    /\ historyCount = 0
    /\ unauthWrites = 0
    /\ runState = [r \in Runs |-> "idle"]
    /\ runExecCount = [r \in Runs |-> 0]
    /\ unapprovedApplies = 0
    /\ nonAdminPlays = 0
    /\ rentedOverdue = FALSE
    /\ overdueReported = FALSE

WriteRecord(a, k, n) ==
    /\ rev < MaxRev
    /\ LET auth == HasWriteGrant(a, k) IN
       /\ (auth \/ Mode = "unauthwrite")
       /\ rev' = rev + 1
       /\ records' = [records EXCEPT ![k, n] = rev + 1]
       /\ invDigest' = IF k = "machine" THEN rev + 1 ELSE invDigest
       /\ historyCount' = IF Mode = "unhistoredmutation" THEN historyCount ELSE historyCount + 1
       /\ unauthWrites' = IF auth THEN unauthWrites ELSE IF unauthWrites < 2 THEN unauthWrites + 1 ELSE 2
    /\ UNCHANGED <<approvedDigest, guardOk, runState, runExecCount, unapprovedApplies, nonAdminPlays,
                 rentedOverdue, overdueReported>>

ApproveDigest ==
    /\ approvedDigest # invDigest
    /\ approvedDigest' = invDigest
    /\ UNCHANGED <<records, invDigest, guardOk, rev, historyCount, unauthWrites, runState, runExecCount,
                 unapprovedApplies, nonAdminPlays, rentedOverdue, overdueReported>>

ToggleGuard(flag) ==
    /\ guardOk # flag
    /\ guardOk' = flag
    /\ UNCHANGED <<records, invDigest, approvedDigest, rev, historyCount, unauthWrites, runState, runExecCount,
                 unapprovedApplies, nonAdminPlays, rentedOverdue, overdueReported>>

ApplyPlay(a, r) ==
    /\ LET playAuth == HasPlayGrant(a)
           approved == (approvedDigest = invDigest /\ guardOk)
           fresh == (runState[r] = "idle")
       IN /\ (playAuth \/ Mode = "nonadminplay")
          /\ (approved \/ Mode = "unapprovedapply")
          /\ (fresh \/ (Mode = "duplicaterunid" /\ runExecCount[r] < 2))
          /\ runState' = [runState EXCEPT ![r] = "active"]
          /\ runExecCount' = [runExecCount EXCEPT ![r] = IF runExecCount[r] < 2 THEN runExecCount[r] + 1 ELSE 2]
          /\ nonAdminPlays' = IF playAuth THEN nonAdminPlays ELSE IF nonAdminPlays < 2 THEN nonAdminPlays + 1 ELSE 2
          /\ unapprovedApplies' = IF approved THEN unapprovedApplies ELSE IF unapprovedApplies < 2 THEN unapprovedApplies + 1 ELSE 2
    /\ UNCHANGED <<records, invDigest, approvedDigest, guardOk, rev, historyCount, unauthWrites,
                 rentedOverdue, overdueReported>>

RetryPlay(r) ==
    /\ runState[r] # "idle"
    /\ UNCHANGED vars

\* Ending a run (finished or cancelled) needs the play grant, as starting one does. An end by an actor without it
\* counts as a non-admin play; Mode "nonadminend" drops the guard (reversed witness).
EndPlay(a, r, to) ==
    /\ runState[r] = "active"
    /\ LET playAuth == HasPlayGrant(a) IN
       /\ (playAuth \/ Mode = "nonadminend")
       /\ runState' = [runState EXCEPT ![r] = to]
       /\ nonAdminPlays' = IF playAuth THEN nonAdminPlays ELSE IF nonAdminPlays < 2 THEN nonAdminPlays + 1 ELSE 2
    /\ UNCHANGED <<records, invDigest, approvedDigest, guardOk, rev, historyCount, unauthWrites,
                 runExecCount, unapprovedApplies, rentedOverdue, overdueReported>>

FinishPlay(a, r) == EndPlay(a, r, "done")

CancelPlay(a, r) == EndPlay(a, r, "cancelled")

SetRentedOverdue ==
    /\ ~rentedOverdue
    /\ rentedOverdue' = TRUE
    /\ overdueReported' = IF Mode = "overdueignored" THEN FALSE ELSE TRUE
    /\ UNCHANGED <<records, invDigest, approvedDigest, guardOk, rev, historyCount, unauthWrites,
                 runState, runExecCount, unapprovedApplies, nonAdminPlays>>

ClearRentedOverdue ==
    /\ rentedOverdue
    /\ rentedOverdue' = FALSE
    /\ overdueReported' = FALSE
    /\ UNCHANGED <<records, invDigest, approvedDigest, guardOk, rev, historyCount, unauthWrites,
                 runState, runExecCount, unapprovedApplies, nonAdminPlays>>

Stutter == UNCHANGED vars

Next ==
    \/ \E a \in Actors, k \in Kinds, n \in Names : WriteRecord(a, k, n)
    \/ ApproveDigest
    \/ ToggleGuard(FALSE) \/ ToggleGuard(TRUE)
    \/ \E a \in Actors, r \in Runs : ApplyPlay(a, r)
    \/ \E r \in Runs : RetryPlay(r)
    \/ \E a \in Actors, r \in Runs : FinishPlay(a, r) \/ CancelPlay(a, r)
    \/ SetRentedOverdue \/ ClearRentedOverdue
    \/ Stutter

Spec == Init /\ [][Next]_vars

AuthWriteOnly == unauthWrites = 0
HistoryExact == historyCount = rev
IdempotentRunId == \A r \in Runs : runExecCount[r] <= 1
ApprovedAndGuardedApply == unapprovedApplies = 0
OverdueAlerted == rentedOverdue => overdueReported
AuthorizedPlayOnly == nonAdminPlays = 0

=============================================================================
