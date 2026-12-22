--------------------------- MODULE V1ToV2Handover ---------------------------
(* Formal specification of Nexus 2's atomic 2-phase v1.0.38/v1.0.39 -> v2 live
   state migration, OS-locked quiescence, L3/L7 probation health + store-parity
   gate, post-probe v1_byte_identical re-verification BEFORE unit swap,
   ServiceController activation, and fail-safe rollback to v1 or L9 Rescue
   (app/migration/handover.h). *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Domains,      \* Persistent state domains migrated from v1.0.38/v1.0.39 to v2
    MaxAttempts,  \* Bound on handover attempts (including retry after rollback)
    MaxWrites,    \* Bound on live client/server writes per epoch
    Bug           \* "none" or negative witness fault name

VARIABLES
    phase,             \* "V1Running" | "DryRunOk" | "Quiesced" | "Snapshotted" | "Importing"
                       \* | "CutoverProbation" | "V2Committed" | "RolledBackToV1" | "L9Rescue"
    activeEngine,      \* "v1" | "quiesced" | "v2_probation" | "v2" | "rescue"
    serviceOwner,      \* "v1" | "v2_staged" | "v2" | "rescue" (launchd / systemd + macOS overlay)
    v1DiskHash,        \* 1 = handover engine left v1 untouched; 2 = engine mutated v1 in place
    v1BaselineHash,    \* 0 = none; 1 = sha256+mtime_ns+size+ino manifest captured at Phase 1b
    v1Quiesced,        \* TRUE while OS advisory locks (.cutover.lock + kept-drafts.lock) held
    v1Bootable,        \* TRUE while v1.0.38/v1.0.39 fallback binary/service can boot cleanly
    v1ConcurrentDirty, \* TRUE if an uncooperative concurrent writer mutated any v1 file post-snapshot
    imported,          \* Subset of Domains staged and validated for v2
    a2Committed,       \* TRUE once A2/A3/A9 atomic multi-record commit & SNA2 compact succeed
    l3LastGood,        \* "v1" | "v2"
    l3Probation,       \* "none" | "v2"
    l3Shun,            \* Subset of {"v2"}
    cutoverMarker,     \* "absent" | "staged" | "probation" | "committed" | "rolled_back"
    v2Health,          \* "none" | "probing" | "pass" | "fail"
    v2Fenced,          \* TRUE when v2 directory is fenced against serving writes
    v1EpochWrites,     \* Post-snapshot live writes accepted by v1 (only after rollback)
    v2LiveWrites,      \* Post-cutover live writes accepted by v2 (only after commit)
    attempts,          \* Number of handover attempts started
    stopped            \* TRUE once the engine failed stop on a failed commit write: only a boot runs next

\* Every variable but stopped: the steps of a running engine name these, and Next keeps stopped for them.
state == <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
           v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
           l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
           v1EpochWrites, v2LiveWrites, attempts>>
vars == <<state, stopped>>

Phases == {
    "V1Running", "DryRunOk", "Quiesced", "Snapshotted", "Importing",
    "CutoverProbation", "V2Committed", "RolledBackToV1", "L9Rescue"
}

Engines == {"v1", "quiesced", "v2_probation", "v2", "rescue"}
ServiceOwners == {"v1", "v2_staged", "v2", "rescue"}
Markers == {"absent", "staged", "probation", "committed", "rolled_back"}
HealthStates == {"none", "probing", "pass", "fail"}

Init ==
    /\ phase = "V1Running"
    /\ activeEngine = "v1"
    /\ serviceOwner = "v1"
    /\ v1DiskHash = 1
    /\ v1BaselineHash = 0
    /\ v1Quiesced = FALSE
    /\ v1Bootable = TRUE
    /\ v1ConcurrentDirty = FALSE
    /\ imported = {}
    /\ a2Committed = FALSE
    /\ l3LastGood = "v1"
    /\ l3Probation = "none"
    /\ l3Shun = {}
    /\ cutoverMarker = "absent"
    /\ v2Health = "none"
    /\ v2Fenced = TRUE
    /\ v1EpochWrites = 0
    /\ v2LiveWrites = 0
    /\ attempts = 0
    /\ stopped = FALSE

DryRunVerify ==
    /\ phase = "V1Running"
    /\ phase' = "DryRunOk"
    /\ UNCHANGED <<activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, v2LiveWrites, attempts>>

FinishDryRun ==
    /\ phase = "DryRunOk"
    /\ phase' = "V1Running"
    /\ UNCHANGED <<activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, v2LiveWrites, attempts>>

BeginQuiesce ==
    /\ phase \in {"V1Running", "RolledBackToV1"}
    /\ attempts < MaxAttempts
    /\ phase' = "Quiesced"
    /\ activeEngine' = "quiesced"
    /\ serviceOwner' = "v1"
    /\ v1Quiesced' = TRUE
    /\ v1BaselineHash' = 0
    /\ v1ConcurrentDirty' = FALSE
    /\ imported' = {}
    /\ a2Committed' = FALSE
    /\ l3Probation' = "none"
    /\ l3Shun' = {}
    /\ cutoverMarker' = "absent"
    /\ v2Health' = "none"
    /\ v2Fenced' = TRUE
    /\ v1EpochWrites' = 0
    /\ attempts' = attempts + 1
    /\ UNCHANGED <<v1DiskHash, v1Bootable, l3LastGood, v2LiveWrites>>

FaultySnapshotWithoutQuiesce ==
    /\ Bug = "skip_quiesce"
    /\ phase = "V1Running"
    /\ attempts < MaxAttempts
    /\ phase' = "Snapshotted"
    /\ activeEngine' = "v1"
    /\ v1Quiesced' = FALSE
    /\ v1BaselineHash' = v1DiskHash
    /\ attempts' = attempts + 1
    /\ UNCHANGED <<serviceOwner, v1DiskHash, v1Bootable, v1ConcurrentDirty, imported,
                   a2Committed, l3LastGood, l3Probation, l3Shun, cutoverMarker,
                   v2Health, v2Fenced, v1EpochWrites, v2LiveWrites>>

CaptureV1Snapshot ==
    /\ phase = "Quiesced"
    /\ v1Quiesced
    /\ phase' = "Snapshotted"
    /\ v1BaselineHash' = v1DiskHash
    /\ v1DiskHash' = IF Bug = "mutate_v1" THEN 2 ELSE v1DiskHash
    /\ UNCHANGED <<activeEngine, serviceOwner, v1Quiesced, v1Bootable,
                   v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, v2LiveWrites, attempts>>

BeginImport ==
    /\ phase = "Snapshotted"
    /\ v1DiskHash = v1BaselineHash
    /\ ~v1ConcurrentDirty
    /\ phase' = "Importing"
    /\ l3Probation' = "v2"
    /\ cutoverMarker' = "staged"
    /\ UNCHANGED <<activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Shun, v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

ImportDomain(d) ==
    /\ phase = "Importing"
    /\ d \notin imported
    /\ imported' = imported \cup {d}
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, v1ConcurrentDirty, a2Committed,
                   l3LastGood, l3Probation, l3Shun, cutoverMarker, v2Health,
                   v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

\* Enter probation with live launchd/systemd unit files STILL owned by v1 ("v1"):
\* unit files are never modified before v2 health + store-parity + post-probe v1_byte_identical pass!
EnterCutoverProbation ==
    /\ phase = "Importing"
    /\ (imported = Domains \/ Bug = "incomplete_import")
    /\ v1DiskHash = v1BaselineHash
    /\ ~v1ConcurrentDirty
    /\ phase' = "CutoverProbation"
    /\ activeEngine' = "v2_probation"
    /\ serviceOwner' = IF Bug = "early_unit_swap" THEN "v2_staged" ELSE "v1"
    /\ a2Committed' = (imported = Domains)
    /\ cutoverMarker' = "probation"
    /\ v2Health' = "probing"
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable,
                   v1ConcurrentDirty, imported, l3LastGood, l3Probation, l3Shun,
                   v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

\* Models an uncooperative writer appending to a v1 file during staging or health probe.
ConcurrentV1Write ==
    /\ phase \in {"Importing", "CutoverProbation"}
    /\ serviceOwner = "v1"
    /\ v2Health /= "pass"
    /\ ~v1ConcurrentDirty
    /\ v1ConcurrentDirty' = TRUE
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, v2LiveWrites, attempts>>

\* Fail-closed refusal on ConcurrentV1Mutation: live unit file remains untouched ("v1").
AbortOnConcurrentV1Mutation ==
    /\ phase \in {"Importing", "CutoverProbation"}
    /\ v1ConcurrentDirty
    /\ serviceOwner = "v1"
    /\ v2Fenced' = TRUE
    /\ l3LastGood' = "v1"
    /\ l3Probation' = "none"
    /\ cutoverMarker' = "rolled_back"
    /\ a2Committed' = FALSE
    /\ v2Health' = "none"
    /\ IF v1Bootable /\ v1DiskHash = v1BaselineHash
       THEN /\ phase' = "RolledBackToV1"
            /\ activeEngine' = "v1"
            /\ serviceOwner' = "v1"
            /\ v1Quiesced' = FALSE
            /\ v1ConcurrentDirty' = FALSE
       ELSE /\ phase' = "L9Rescue"
            /\ activeEngine' = "rescue"
            /\ serviceOwner' = "rescue"
            /\ v1Quiesced' = v1Quiesced
            /\ v1ConcurrentDirty' = v1ConcurrentDirty
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Bootable, imported, l3Shun,
                   v1EpochWrites, v2LiveWrites, attempts>>

AbortPreCutover ==
    /\ phase \in {"Quiesced", "Snapshotted", "Importing"}
    /\ ~v1ConcurrentDirty
    /\ v2Fenced' = TRUE
    /\ l3Probation' = "none"
    /\ cutoverMarker' = "rolled_back"
    /\ a2Committed' = FALSE
    /\ v2Health' = "none"
    /\ IF (v1Bootable \/ Bug = "abort_ignores_unbootable") /\ (v1BaselineHash = 0 \/ v1DiskHash = v1BaselineHash)
       THEN /\ phase' = "RolledBackToV1"
            /\ activeEngine' = "v1"
            /\ serviceOwner' = "v1"
            /\ v1Quiesced' = FALSE
       ELSE /\ phase' = "L9Rescue"
            /\ activeEngine' = "rescue"
            /\ serviceOwner' = "rescue"
            /\ v1Quiesced' = v1Quiesced
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Bootable, v1ConcurrentDirty,
                   imported, l3LastGood, l3Shun, v1EpochWrites, v2LiveWrites, attempts>>

\* v1's fallback may be found unbootable at any point while it is stopped: from quiescence on, so before probation
\* too, and then an abort before probation ends in L9 Rescue (handover.cpp emits "v1_unbootable" right after
\* "quiesce"; roadmap row 5.5).
InjectV1Unbootable ==
    /\ phase \in {"Quiesced", "Snapshotted", "Importing", "CutoverProbation"}
    /\ (phase = "CutoverProbation" => v2Health = "probing")
    /\ v1Bootable
    /\ v1Bootable' = FALSE
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, v2LiveWrites, attempts>>

\* Only AFTER v2 passes health & store-equivalence AND post-probe v1_byte_identical
\* (~v1ConcurrentDirty /\ v1DiskHash = v1BaselineHash) may unit files be swapped on disk!
StageServiceUnits ==
    /\ phase = "CutoverProbation"
    /\ v2Health = "probing"
    /\ serviceOwner = "v1"
    /\ a2Committed
    /\ imported = Domains
    /\ v1DiskHash = v1BaselineHash
    /\ (~v1ConcurrentDirty \/ Bug = "ignore_late_v1_mutation")
    /\ v2Health' = "pass"
    /\ serviceOwner' = "v2_staged"
    /\ UNCHANGED <<phase, activeEngine, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Fenced, v1EpochWrites,
                   v2LiveWrites, attempts>>

\* The commit after activation is three durable steps, in the order execute_cutover takes them
\* (app/migration/handover.cpp): the L3 commit, the fence's removal, then cutover.marker "committed".
\* recover_interrupted reads only the marker, so the cutover is committed (and reported Ok) only once the
\* marker says so. A failed fence removal or marker write fails stop (FailStop): the state it leaves, never
\* committed, is the next boot's to roll back (row 3.8, JOBS-1).
L3Commit ==
    /\ phase = "CutoverProbation"
    /\ v2Health = "pass"
    /\ serviceOwner = "v2_staged"
    /\ a2Committed
    /\ imported = Domains
    /\ v1DiskHash = v1BaselineHash
    /\ (~v1ConcurrentDirty \/ Bug = "ignore_late_v1_mutation")
    /\ l3Probation = "v2"
    /\ l3LastGood' = "v2"
    /\ l3Probation' = "none"
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3Shun, cutoverMarker,
                   v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

\* The rollback of an activated v2 (live units swapped, ServiceController activated): the units and v1's
\* service come back, L3 shuns v2, the fence goes back on and the marker says rolled_back.
RollbackActivated ==
    /\ v2Health' = "fail"
    /\ l3LastGood' = "v1"
    /\ l3Probation' = "none"
    /\ l3Shun' = l3Shun \cup {"v2"}
    /\ cutoverMarker' = "rolled_back"
    /\ v2Fenced' = TRUE
    /\ IF v1Bootable /\ v1DiskHash = v1BaselineHash /\ ~v1ConcurrentDirty
       THEN /\ phase' = "RolledBackToV1"
            /\ activeEngine' = "v1"
            /\ serviceOwner' = IF Bug = "strand_service" THEN "v2_staged" ELSE "v1"
            /\ v1Quiesced' = FALSE
       ELSE /\ phase' = "L9Rescue"
            /\ activeEngine' = "rescue"
            /\ serviceOwner' = "rescue"
            /\ v1Quiesced' = v1Quiesced
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Bootable, v1ConcurrentDirty,
                   imported, a2Committed, v1EpochWrites, v2LiveWrites, attempts>>

\* Activation, the final v1 check or the L3 commit itself failed: before the L3 commit (l3Probation still v2).
FailActivationAndRollback ==
    /\ phase = "CutoverProbation"
    /\ serviceOwner = "v2_staged"
    /\ l3Probation = "v2"
    /\ RollbackActivated

AfterL3Commit ==
    /\ phase = "CutoverProbation"
    /\ serviceOwner = "v2_staged"
    /\ l3LastGood = "v2"
    /\ l3Probation = "none"

RemoveFence ==
    /\ AfterL3Commit
    /\ v2Fenced
    /\ v2Fenced' = FALSE
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v1EpochWrites, v2LiveWrites, attempts>>

\* A failed commit write fails stop: the failure is reported, nothing in memory or on disk changes, and
\* nothing but a boot (RecoverCommitted, RecoverRollback) runs next.
FailStop ==
    /\ stopped' = TRUE
    /\ UNCHANGED state

\* RemoveFence's twin: v2.fenced could not be removed.
FenceRemovalFails ==
    /\ AfterL3Commit
    /\ v2Fenced
    /\ FailStop

\* cutover.marker says "committed": only now is the cutover committed and reported Ok.
CommitMarker ==
    /\ AfterL3Commit
    /\ ~v2Fenced
    /\ cutoverMarker = "probation"
    /\ cutoverMarker' = "committed"
    /\ phase' = "V2Committed"
    /\ activeEngine' = "v2"
    /\ serviceOwner' = "v2"
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable,
                   v1ConcurrentDirty, imported, a2Committed, l3LastGood, l3Probation, l3Shun,
                   v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

\* CommitMarker's twins: the "committed" marker write failed. Either it failed before its rename, so the
\* marker still says probation (MarkerWriteLost), or after it, at the final directory sync, so the marker says
\* committed but is not known durable (MarkerWriteUncertain, reported "uncertain"). Both fail stop.
\* Bug "ignore_marker_fail" is v2 at a172a85b1: the lost write is ignored and the cutover reported committed.
MarkerWriteLost ==
    /\ AfterL3Commit
    /\ ~v2Fenced
    /\ cutoverMarker = "probation"
    /\ IF Bug = "ignore_marker_fail"
       THEN /\ phase' = "V2Committed"
            /\ activeEngine' = "v2"
            /\ serviceOwner' = "v2"
            /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable,
                           v1ConcurrentDirty, imported, a2Committed, l3LastGood, l3Probation, l3Shun,
                           cutoverMarker, v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts,
                           stopped>>
       ELSE FailStop

MarkerWriteUncertain ==
    /\ AfterL3Commit
    /\ ~v2Fenced
    /\ cutoverMarker = "probation"
    /\ cutoverMarker' = "committed"
    /\ stopped' = TRUE
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, v1ConcurrentDirty, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

MarkerWriteFails == MarkerWriteLost \/ MarkerWriteUncertain

FaultyPromoteUnhealthy ==
    /\ Bug = "promote_unhealthy"
    /\ phase = "CutoverProbation"
    /\ phase' = "V2Committed"
    /\ activeEngine' = "v2"
    /\ serviceOwner' = "v2"
    /\ l3LastGood' = "v2"
    /\ l3Probation' = "none"
    /\ cutoverMarker' = "committed"
    /\ v2Health' = "fail"
    /\ v2Fenced' = FALSE
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable,
                   v1ConcurrentDirty, imported, a2Committed, l3Shun,
                   v1EpochWrites, v2LiveWrites, attempts>>

FailHealthGateAndRollback ==
    /\ phase = "CutoverProbation"
    /\ v2Health = "probing"
    /\ serviceOwner = "v1"
    /\ v2Health' = "fail"
    /\ IF Bug = "drop_rollback"
       THEN UNCHANGED <<phase, activeEngine, serviceOwner, v1Quiesced,
                        v1ConcurrentDirty, l3LastGood, l3Probation, l3Shun,
                        cutoverMarker, v2Fenced>>
       ELSE /\ l3LastGood' = "v1"
            /\ l3Probation' = "none"
            /\ l3Shun' = l3Shun \cup {"v2"}
            /\ cutoverMarker' = "rolled_back"
            /\ v2Fenced' = TRUE
            /\ IF v1Bootable /\ v1DiskHash = v1BaselineHash
               THEN /\ phase' = "RolledBackToV1"
                    /\ activeEngine' = "v1"
                    /\ serviceOwner' = "v1"
                    /\ v1Quiesced' = FALSE
                    /\ v1ConcurrentDirty' = FALSE
               ELSE /\ phase' = "L9Rescue"
                    /\ activeEngine' = "rescue"
                    /\ serviceOwner' = "rescue"
                    /\ v1Quiesced' = v1Quiesced
                    /\ v1ConcurrentDirty' = v1ConcurrentDirty
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Bootable, imported, a2Committed,
                   v1EpochWrites, v2LiveWrites, attempts>>

V1AcceptLiveWrite ==
    /\ phase = "RolledBackToV1"
    /\ activeEngine = "v1"
    /\ serviceOwner = "v1"
    /\ v2Fenced
    /\ v1EpochWrites < MaxWrites
    /\ v1EpochWrites' = v1EpochWrites + 1
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, v1ConcurrentDirty, imported, a2Committed,
                   l3LastGood, l3Probation, l3Shun, cutoverMarker, v2Health,
                   v2Fenced, v2LiveWrites, attempts>>

V2AcceptLiveWrite ==
    /\ phase = "V2Committed"
    /\ activeEngine = "v2"
    /\ serviceOwner = "v2"
    /\ ~v2Fenced
    /\ v2LiveWrites < MaxWrites
    /\ v2LiveWrites' = v2LiveWrites + 1
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, v1ConcurrentDirty, imported, a2Committed,
                   l3LastGood, l3Probation, l3Shun, cutoverMarker, v2Health,
                   v2Fenced, v1EpochWrites, attempts>>

FaultySplitBrainWrite ==
    /\ Bug = "split_brain"
    /\ phase \in {"RolledBackToV1", "CutoverProbation"}
    /\ v2LiveWrites < MaxWrites
    /\ v2LiveWrites' = v2LiveWrites + 1
    /\ v1EpochWrites' = IF phase = "RolledBackToV1" /\ v1EpochWrites = 0 THEN 1 ELSE v1EpochWrites
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, v1ConcurrentDirty, imported, a2Committed,
                   l3LastGood, l3Probation, l3Shun, cutoverMarker, v2Health,
                   v2Fenced, attempts>>

\* A boot after a crash at any point (HandoverEngine::recover_interrupted) reads only cutover.marker:
\* "committed" keeps v2 (the fence stays as the disk has it); any other marker rolls back to v1, or to
\* L9 Rescue when v1 cannot come back.
RecoverCommitted ==
    /\ cutoverMarker = "committed"
    /\ stopped' = FALSE
    /\ phase' = "V2Committed"
    /\ activeEngine' = "v2"
    /\ serviceOwner' = "v2"
    /\ l3LastGood' = "v2"
    /\ l3Probation' = "none"
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable, v1ConcurrentDirty,
                   imported, a2Committed, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, v2LiveWrites, attempts>>

\* On disk L3 says v1 after it: rollback_probation leaves last_good at v1, and a committed v2 is stepped back
\* (step_back_good_ring), never left as a shunned last_good.
RecoverRollback ==
    /\ cutoverMarker # "committed"
    /\ stopped' = FALSE
    /\ v2Fenced' = TRUE
    /\ l3LastGood' = "v1"
    /\ l3Probation' = "none"
    /\ l3Shun' = l3Shun \cup {"v2"}
    /\ cutoverMarker' = "rolled_back"
    /\ IF v1Bootable /\ (v1BaselineHash = 0 \/ v1DiskHash = v1BaselineHash) /\ ~v1ConcurrentDirty
       THEN /\ phase' = "RolledBackToV1"
            /\ activeEngine' = "v1"
            /\ serviceOwner' = "v1"
            /\ v1Quiesced' = FALSE
            /\ v1ConcurrentDirty' = FALSE
       ELSE /\ phase' = "L9Rescue"
            /\ activeEngine' = "rescue"
            /\ serviceOwner' = "rescue"
            /\ v1Quiesced' = v1Quiesced
            /\ v1ConcurrentDirty' = v1ConcurrentDirty
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Bootable, imported, a2Committed, v2Health,
                   v1EpochWrites, v2LiveWrites, attempts>>

Stutter ==
    /\ phase \in {"V1Running", "V2Committed", "RolledBackToV1", "L9Rescue"}
    /\ UNCHANGED vars

\* The steps of a running engine; a failed-stop engine takes none of them.
Running ==
    \/ DryRunVerify
    \/ FinishDryRun
    \/ BeginQuiesce
    \/ FaultySnapshotWithoutQuiesce
    \/ CaptureV1Snapshot
    \/ BeginImport
    \/ \E d \in Domains : ImportDomain(d)
    \/ EnterCutoverProbation
    \/ ConcurrentV1Write
    \/ AbortOnConcurrentV1Mutation
    \/ AbortPreCutover
    \/ InjectV1Unbootable
    \/ StageServiceUnits
    \/ L3Commit
    \/ RemoveFence
    \/ CommitMarker
    \/ FailActivationAndRollback
    \/ FaultyPromoteUnhealthy
    \/ FailHealthGateAndRollback
    \/ V1AcceptLiveWrite
    \/ V2AcceptLiveWrite
    \/ FaultySplitBrainWrite
    \/ Stutter

Next ==
    \/ ~stopped /\ Running /\ UNCHANGED stopped
    \/ ~stopped /\ FenceRemovalFails
    \/ ~stopped /\ MarkerWriteFails
    \/ RecoverCommitted
    \/ RecoverRollback

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ phase \in Phases
    /\ activeEngine \in Engines
    /\ serviceOwner \in ServiceOwners
    /\ v1DiskHash \in {1, 2}
    /\ v1BaselineHash \in {0, 1, 2}
    /\ v1Quiesced \in BOOLEAN
    /\ v1Bootable \in BOOLEAN
    /\ v1ConcurrentDirty \in BOOLEAN
    /\ imported \subseteq Domains
    /\ a2Committed \in BOOLEAN
    /\ l3LastGood \in {"v1", "v2"}
    /\ l3Probation \in {"none", "v2"}
    /\ l3Shun \subseteq {"v2"}
    /\ cutoverMarker \in Markers
    /\ v2Health \in HealthStates
    /\ v2Fenced \in BOOLEAN
    /\ v1EpochWrites \in 0..MaxWrites
    /\ v2LiveWrites \in 0..MaxWrites
    /\ attempts \in 0..MaxAttempts
    /\ stopped \in BOOLEAN

V1ByteIdenticalPreserved ==
    /\ v1DiskHash = 1
    /\ (v1BaselineHash /= 0 => v1DiskHash = v1BaselineHash)
    /\ ((phase = "V2Committed" \/ serviceOwner \in {"v2_staged", "v2"}) => ~v1ConcurrentDirty)

SnapshotQuiesced ==
    (phase \in {"Snapshotted", "Importing", "CutoverProbation", "V2Committed"})
        => (v1Quiesced /\ v1BaselineHash = v1DiskHash)

ZeroDataLossOnCommit ==
    (phase \in {"CutoverProbation", "V2Committed"} \/ cutoverMarker \in {"probation", "committed"})
        => (imported = Domains /\ a2Committed)

HealthGateEnforced ==
    /\ (phase = "V2Committed" \/ activeEngine = "v2" \/ l3LastGood = "v2" \/ cutoverMarker = "committed")
           => (v2Health = "pass" /\ l3Probation = "none")
    /\ (phase = "CutoverProbation" => v2LiveWrites = 0)

NoSplitBrainWrites ==
    /\ ~(v1EpochWrites > 0 /\ v2LiveWrites > 0)
    /\ (activeEngine /= "v2" => v2LiveWrites = 0)
    /\ (v2Fenced => v2LiveWrites = 0)
    /\ (phase \in {"RolledBackToV1", "L9Rescue"} => v2Fenced)
    /\ (phase = "V2Committed" => v1EpochWrites = 0)

FailSafeRollbackOrRescue ==
    (v2Health = "fail")
        => (/\ phase \in {"RolledBackToV1", "L9Rescue"}
            /\ activeEngine \in {"v1", "rescue"}
            /\ "v2" \in l3Shun
            /\ l3LastGood = "v1"
            /\ v2Fenced)

\* The engine is in V2Committed (execute_cutover's Ok) only with cutover.marker "committed": the next boot
\* rolls any other marker back (row 3.8, JOBS-1).
CommittedOnlyWithMarker ==
    phase = "V2Committed" => cutoverMarker = "committed"

\* Once v2 has taken a live write nothing, a boot's recovery included, hands the host back to v1: that
\* would drop every v2 write since the cutover. The model leaves out HandoverEngine::rollback_to_v1 from a
\* committed marker (handover.cpp, rollback_to_v1): the person's own rollback, which does drop v2's writes.
NoRollbackAfterV2Writes ==
    v2LiveWrites > 0 => (phase = "V2Committed" /\ activeEngine = "v2")

\* A hand-back to v1 needs a v1 that boots: otherwise it is L9 Rescue.
RollbackNeedsBootableV1 ==
    phase = "RolledBackToV1" => v1Bootable

ServiceUnitConsistent ==
    /\ (phase \in {"V1Running", "DryRunOk", "Quiesced", "Snapshotted",
                   "Importing", "RolledBackToV1"} => serviceOwner = "v1")
    /\ (phase = "CutoverProbation" /\ v2Health /= "pass" => serviceOwner = "v1")
    /\ (serviceOwner \in {"v2_staged", "v2"}
           => (v2Health = "pass" /\ ~v1ConcurrentDirty /\ v1DiskHash = v1BaselineHash
               /\ a2Committed /\ imported = Domains))
    /\ (phase = "V2Committed" => serviceOwner = "v2")
    /\ (phase = "L9Rescue" => serviceOwner = "rescue")

=============================================================================
