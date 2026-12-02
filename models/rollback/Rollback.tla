----------------------------- MODULE Rollback ------------------------------
(***************************************************************************)
(* Store format against rollback (docs/formats.md, docs/builds.md): when   *)
(* build N+1 writes appended fields, unknown change kinds (even a record   *)
(* whose only change is an unknown kind) and unknown entry kinds with      *)
(* reader <= Writes(N), rolling back to build N opens and replays the      *)
(* store with no session lost; and when a build raises reader past         *)
(* Writes(N), switching back (or multi-hop downgrading) checks the store's *)
(* actual reader floor on disk: allowed when the store holds nothing above *)
(* Writes(N) (e.g. N+1 failed before writing), refused when it does.       *)
(*                                                                         *)
(* Each action is one step of src/store/store.cpp and                      *)
(* src/server/builds.cpp (`Builds::back`, `Builds::makeCurrent`,           *)
(* `builds::readDiskFormats`). The store holds one session with one entry  *)
(* at the start, written by build 1.                                       *)
(***************************************************************************)
EXTENDS Integers, TLC

CONSTANTS
    AllowedBuilds,  \* subset of {1, 2, 3}: 1=(3/3), 2=(5/3 appended), 3=(5/5 breaking reader)
    MaxBuildOps,    \* switches, rollbacks, opens, writes, compactions and stops
    Bug             \* "none", or one reversed witness's break

ASSUME AllowedBuilds \subseteq {1, 2, 3} /\ 1 \in AllowedBuilds

\* Build 1: base build (writes 3, reader 3).
\* Build 2: compatible newer build (writes 5, reader 3: appended fields, unknown change/entry kinds).
\* Build 3: breaking-reader newer build (writes 5, reader 5).
Writes(b) == IF b = 1 THEN 3 ELSE 5
Reader(b) == IF b = 3 THEN 5 ELSE 3

VARIABLES
    curBuild,       \* 1..3: builds/active/current
    prevBuild,      \* 0..3: builds/active/previous (0 = none)
    srvUp,          \* BOOLEAN: curBuild's server holds <dir>/store open
    maxReader,      \* 3 or 5: highest reader byte in <dir>/store on disk
    baseEntries,    \* Nat: sessions' entries durably in <dir>/store
    unknownChgRec,  \* BOOLEAN: log holds a record whose only change is unknown to build 1
    appendedTail,   \* BOOLEAN: store holds appended fields / unknown entry kind from build >= 2
    openFailed,     \* BOOLEAN: Store::open failed on curBuild
    buildOps

vars == <<curBuild, prevBuild, srvUp, maxReader, baseEntries, unknownChgRec, appendedTail, openFailed, buildOps>>

Init ==
    /\ curBuild = 1
    /\ prevBuild = 0
    /\ srvUp = FALSE
    /\ maxReader = 3
    /\ baseEntries = 1
    /\ unknownChgRec = FALSE
    /\ appendedTail = FALSE
    /\ openFailed = FALSE
    /\ buildOps = 0

SwitchBuild(b) ==
    /\ buildOps < MaxBuildOps
    /\ b \in AllowedBuilds \ {curBuild}
    \* Version rule (Placement): target reads what current declares its reader is.
    /\ Writes(b) >= Reader(curBuild)
    \* Store rule: when downgrading writes (e.g. 5/3 -> 3/3), check what the store on disk actually needs.
    /\ IF Writes(b) < Writes(curBuild) /\ Bug # "multihop_no_store_check"
       THEN ~srvUp /\ maxReader <= Writes(b)
       ELSE TRUE
    /\ prevBuild' = curBuild
    /\ curBuild' = b
    /\ buildOps' = buildOps + 1
    /\ UNCHANGED <<srvUp, maxReader, baseEntries, unknownChgRec, appendedTail, openFailed>>

RollbackBuild ==
    /\ buildOps < MaxBuildOps
    /\ prevBuild # 0
    \* If previous writes >= current writes and >= current reader, versions alone suffice; otherwise (rolling back to
    \* an older writer, including past a format bump that never wrote!), inspect the store under a shared lock (~srvUp)
    \* and allow iff maxReader <= Writes(prevBuild).
    /\ IF Writes(prevBuild) >= Writes(curBuild) /\ Writes(prevBuild) >= Reader(curBuild)
       THEN TRUE
       ELSE IF Bug = "blind_back"
            THEN ~srvUp
            ELSE ~srvUp /\ maxReader <= Writes(prevBuild)
    /\ curBuild' = prevBuild
    /\ prevBuild' = curBuild
    /\ buildOps' = buildOps + 1
    /\ UNCHANGED <<srvUp, maxReader, baseEntries, unknownChgRec, appendedTail, openFailed>>

SrvOpen ==
    /\ ~srvUp
    /\ buildOps < MaxBuildOps
    /\ LET badReader == maxReader > Writes(curBuild)
           badUnknown == (Bug = "refuse_unknown_change") /\ curBuild = 1 /\ unknownChgRec
       IN IF badReader \/ badUnknown
          THEN /\ openFailed' = TRUE
               /\ UNCHANGED srvUp
          ELSE /\ srvUp' = TRUE
               /\ UNCHANGED openFailed
    /\ buildOps' = buildOps + 1
    /\ UNCHANGED <<curBuild, prevBuild, maxReader, baseEntries, unknownChgRec, appendedTail>>

SrvWrite ==
    /\ srvUp
    /\ buildOps < MaxBuildOps
    /\ baseEntries' = baseEntries + 1
    /\ maxReader' = IF Reader(curBuild) > maxReader THEN Reader(curBuild) ELSE maxReader
    /\ unknownChgRec' = (unknownChgRec \/ curBuild = 2)
    /\ appendedTail' = (appendedTail \/ curBuild >= 2)
    /\ buildOps' = buildOps + 1
    /\ UNCHANGED <<curBuild, prevBuild, srvUp, openFailed>>

SrvCompact ==
    /\ srvUp
    /\ buildOps < MaxBuildOps
    /\ maxReader' = Reader(curBuild)
    /\ unknownChgRec' = FALSE
    /\ appendedTail' = (curBuild >= 2)
    /\ buildOps' = buildOps + 1
    /\ UNCHANGED <<curBuild, prevBuild, srvUp, baseEntries, openFailed>>

SrvStop ==
    /\ srvUp
    /\ buildOps < MaxBuildOps
    /\ srvUp' = FALSE
    /\ buildOps' = buildOps + 1
    /\ UNCHANGED <<curBuild, prevBuild, maxReader, baseEntries, unknownChgRec, appendedTail, openFailed>>

\* The bound reached: nothing more happens.
Finished ==
    /\ buildOps = MaxBuildOps
    /\ UNCHANGED vars

Next ==
    \/ \E b \in AllowedBuilds : SwitchBuild(b)
    \/ RollbackBuild
    \/ SrvOpen
    \/ SrvWrite
    \/ SrvCompact
    \/ SrvStop
    \/ Finished

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Invariants                                                              *)
-----------------------------------------------------------------------------

TypeOK ==
    /\ curBuild \in AllowedBuilds
    /\ prevBuild \in {0} \cup AllowedBuilds
    /\ srvUp \in BOOLEAN
    /\ maxReader \in {3, 5}
    /\ baseEntries \in Nat
    /\ unknownChgRec \in BOOLEAN
    /\ appendedTail \in BOOLEAN
    /\ openFailed \in BOOLEAN

\* The current build can always read every record and snapshot in <dir>/store.
CurAlwaysReadsStore ==
    maxReader <= Writes(curBuild)

\* Rolling back from a compatible newer build (appended fields, unknown change-only record, unknown entry kind) opens
\* cleanly and loses no session or entry.
RollbackReadable ==
    /\ ~openFailed
    /\ baseEntries >= 1

=============================================================================
