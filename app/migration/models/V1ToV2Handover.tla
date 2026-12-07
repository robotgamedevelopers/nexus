--------------------------- MODULE V1ToV2Handover ---------------------------
(* Formal specification of Nexus 2's atomic 2-phase v1.0.38 -> v2 live state
   migration, macOS launchd / Linux systemd service cutover, L3/L7 probation
   health gate, and instant fail-safe rollback to v1.0.38 or L9 Rescue
   (app/migration/handover.h). *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Domains,      \* Persistent state domains migrated from v1.0.38 to v2
    MaxAttempts,  \* Bound on handover attempts (including retry after rollback)
    MaxWrites,    \* Bound on live client/server writes per epoch
    Bug           \* "none" or negative witness fault name

VARIABLES
    phase,            \* "V1Running" | "DryRunOk" | "Quiesced" | "Snapshotted" | "Importing"
                      \* | "CutoverProbation" | "V2Committed" | "RolledBackToV1" | "L9Rescue"
    activeEngine,     \* "v1" | "quiesced" | "v2_probation" | "v2" | "rescue"
    serviceOwner,     \* "v1" | "v2_staged" | "v2" | "rescue" (launchd / systemd + macOS overlay)
    v1DiskHash,       \* 1 = authentic untouched v1.0.38 tree; 2 = mutated in place
    v1BaselineHash,   \* 0 = none; 1 = SHA-256 manifest captured at Phase 1 snapshot
    v1Quiesced,       \* TRUE once v1 store + client draft/composer locks quiesced
    v1Bootable,       \* TRUE while v1.0.38 fallback binary/service can boot cleanly
    imported,         \* Subset of Domains staged and validated for v2
    a2Committed,      \* TRUE once A2/A3/A9 atomic multi-record commit & SNA2 compact succeed
    l3LastGood,       \* "v1" | "v2"
    l3Probation,      \* "none" | "v2"
    l3Shun,           \* Subset of {"v2"}
    cutoverMarker,    \* "absent" | "staged" | "probation" | "committed" | "rolled_back"
    v2Health,         \* "none" | "probing" | "pass" | "fail"
    v2Fenced,         \* TRUE when v2 directory is fenced against serving writes
    v1EpochWrites,    \* Post-snapshot live writes accepted by v1 (only after rollback)
    v2LiveWrites,     \* Post-cutover live writes accepted by v2 (only after commit)
    attempts          \* Number of handover attempts started

vars == <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
          v1Bootable, imported, a2Committed, l3LastGood, l3Probation, l3Shun,
          cutoverMarker, v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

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

DryRunVerify ==
    /\ phase = "V1Running"
    /\ phase' = "DryRunOk"
    /\ UNCHANGED <<activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, imported, a2Committed, l3LastGood, l3Probation, l3Shun,
                   cutoverMarker, v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

FinishDryRun ==
    /\ phase = "DryRunOk"
    /\ phase' = "V1Running"
    /\ UNCHANGED <<activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, imported, a2Committed, l3LastGood, l3Probation, l3Shun,
                   cutoverMarker, v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

BeginQuiesce ==
    /\ phase \in {"V1Running", "RolledBackToV1"}
    /\ attempts < MaxAttempts
    /\ phase' = "Quiesced"
    /\ activeEngine' = "quiesced"
    /\ serviceOwner' = "v1"
    /\ v1Quiesced' = TRUE
    /\ v1BaselineHash' = 0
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
    /\ UNCHANGED <<serviceOwner, v1DiskHash, v1Bootable, imported, a2Committed,
                   l3LastGood, l3Probation, l3Shun, cutoverMarker, v2Health,
                   v2Fenced, v1EpochWrites, v2LiveWrites>>

CaptureV1Snapshot ==
    /\ phase = "Quiesced"
    /\ v1Quiesced
    /\ phase' = "Snapshotted"
    /\ v1BaselineHash' = v1DiskHash
    /\ v1DiskHash' = IF Bug = "mutate_v1" THEN 2 ELSE v1DiskHash
    /\ UNCHANGED <<activeEngine, serviceOwner, v1Quiesced, v1Bootable, imported,
                   a2Committed, l3LastGood, l3Probation, l3Shun, cutoverMarker,
                   v2Health, v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

BeginImport ==
    /\ phase = "Snapshotted"
    /\ v1DiskHash = v1BaselineHash
    /\ phase' = "Importing"
    /\ l3Probation' = "v2"
    /\ cutoverMarker' = "staged"
    /\ UNCHANGED <<activeEngine, serviceOwner, v1DiskHash, v1BaselineHash, v1Quiesced,
                   v1Bootable, imported, a2Committed, l3LastGood, l3Shun, v2Health,
                   v2Fenced, v1EpochWrites, v2LiveWrites, attempts>>

ImportDomain(d) ==
    /\ phase = "Importing"
    /\ d \notin imported
    /\ imported' = imported \cup {d}
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, a2Committed, l3LastGood, l3Probation,
                   l3Shun, cutoverMarker, v2Health, v2Fenced, v1EpochWrites,
                   v2LiveWrites, attempts>>

EnterCutoverProbation ==
    /\ phase = "Importing"
    /\ (imported = Domains \/ Bug = "incomplete_import")
    /\ v1DiskHash = v1BaselineHash
    /\ phase' = "CutoverProbation"
    /\ activeEngine' = "v2_probation"
    /\ serviceOwner' = "v2_staged"
    /\ a2Committed' = (imported = Domains)
    /\ cutoverMarker' = "probation"
    /\ v2Health' = "probing"
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable, imported,
                   l3LastGood, l3Probation, l3Shun, v2Fenced, v1EpochWrites,
                   v2LiveWrites, attempts>>

AbortPreCutover ==
    /\ phase \in {"Quiesced", "Snapshotted", "Importing"}
    /\ v2Fenced' = TRUE
    /\ l3Probation' = "none"
    /\ cutoverMarker' = "rolled_back"
    /\ a2Committed' = FALSE
    /\ v2Health' = "none"
    /\ IF v1Bootable /\ (v1BaselineHash = 0 \/ v1DiskHash = v1BaselineHash)
       THEN /\ phase' = "RolledBackToV1"
            /\ activeEngine' = "v1"
            /\ serviceOwner' = "v1"
            /\ v1Quiesced' = FALSE
       ELSE /\ phase' = "L9Rescue"
            /\ activeEngine' = "rescue"
            /\ serviceOwner' = "rescue"
            /\ v1Quiesced' = v1Quiesced
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Bootable, imported, l3LastGood,
                   l3Shun, v1EpochWrites, v2LiveWrites, attempts>>

InjectV1Unbootable ==
    /\ phase = "CutoverProbation"
    /\ v1Bootable
    /\ v1Bootable' = FALSE
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, imported, a2Committed, l3LastGood, l3Probation,
                   l3Shun, cutoverMarker, v2Health, v2Fenced, v1EpochWrites,
                   v2LiveWrites, attempts>>

PassHealthGateAndCommit ==
    /\ phase = "CutoverProbation"
    /\ v2Health = "probing"
    /\ a2Committed
    /\ imported = Domains
    /\ v1DiskHash = v1BaselineHash
    /\ phase' = "V2Committed"
    /\ activeEngine' = "v2"
    /\ serviceOwner' = "v2"
    /\ l3LastGood' = "v2"
    /\ l3Probation' = "none"
    /\ cutoverMarker' = "committed"
    /\ v2Health' = "pass"
    /\ v2Fenced' = FALSE
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable, imported,
                   a2Committed, l3Shun, v1EpochWrites, v2LiveWrites, attempts>>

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
    /\ UNCHANGED <<v1DiskHash, v1BaselineHash, v1Quiesced, v1Bootable, imported,
                   a2Committed, l3Shun, v1EpochWrites, v2LiveWrites, attempts>>

FailHealthGateAndRollback ==
    /\ phase = "CutoverProbation"
    /\ v2Health = "probing"
    /\ v2Health' = "fail"
    /\ IF Bug = "drop_rollback"
       THEN UNCHANGED <<phase, activeEngine, serviceOwner, v1Quiesced, l3LastGood,
                        l3Probation, l3Shun, cutoverMarker, v2Fenced>>
       ELSE /\ l3LastGood' = "v1"
            /\ l3Probation' = "none"
            /\ l3Shun' = l3Shun \cup {"v2"}
            /\ cutoverMarker' = "rolled_back"
            /\ v2Fenced' = TRUE
            /\ IF v1Bootable /\ v1DiskHash = v1BaselineHash
               THEN /\ phase' = "RolledBackToV1"
                    /\ activeEngine' = "v1"
                    /\ serviceOwner' = IF Bug = "strand_service" THEN "v2_staged" ELSE "v1"
                    /\ v1Quiesced' = FALSE
               ELSE /\ phase' = "L9Rescue"
                    /\ activeEngine' = "rescue"
                    /\ serviceOwner' = "rescue"
                    /\ v1Quiesced' = v1Quiesced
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
                   v1Quiesced, v1Bootable, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v2LiveWrites, attempts>>

V2AcceptLiveWrite ==
    /\ phase = "V2Committed"
    /\ activeEngine = "v2"
    /\ serviceOwner = "v2"
    /\ ~v2Fenced
    /\ v2LiveWrites < MaxWrites
    /\ v2LiveWrites' = v2LiveWrites + 1
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced,
                   v1EpochWrites, attempts>>

FaultySplitBrainWrite ==
    /\ Bug = "split_brain"
    /\ phase \in {"RolledBackToV1", "CutoverProbation"}
    /\ v2LiveWrites < MaxWrites
    /\ v2LiveWrites' = v2LiveWrites + 1
    /\ v1EpochWrites' = IF phase = "RolledBackToV1" /\ v1EpochWrites = 0 THEN 1 ELSE v1EpochWrites
    /\ UNCHANGED <<phase, activeEngine, serviceOwner, v1DiskHash, v1BaselineHash,
                   v1Quiesced, v1Bootable, imported, a2Committed, l3LastGood,
                   l3Probation, l3Shun, cutoverMarker, v2Health, v2Fenced, attempts>>

Stutter ==
    /\ phase \in {"V1Running", "V2Committed", "RolledBackToV1", "L9Rescue"}
    /\ UNCHANGED vars

Next ==
    \/ DryRunVerify
    \/ FinishDryRun
    \/ BeginQuiesce
    \/ FaultySnapshotWithoutQuiesce
    \/ CaptureV1Snapshot
    \/ BeginImport
    \/ \E d \in Domains : ImportDomain(d)
    \/ EnterCutoverProbation
    \/ AbortPreCutover
    \/ InjectV1Unbootable
    \/ PassHealthGateAndCommit
    \/ FaultyPromoteUnhealthy
    \/ FailHealthGateAndRollback
    \/ V1AcceptLiveWrite
    \/ V2AcceptLiveWrite
    \/ FaultySplitBrainWrite
    \/ Stutter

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

V1ByteIdenticalPreserved ==
    /\ v1DiskHash = 1
    /\ (v1BaselineHash /= 0 => v1DiskHash = v1BaselineHash)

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

ServiceUnitConsistent ==
    /\ (phase \in {"V1Running", "DryRunOk", "RolledBackToV1"} => serviceOwner = "v1")
    /\ (phase = "V2Committed" => serviceOwner = "v2")
    /\ (phase = "L9Rescue" => serviceOwner = "rescue")

=============================================================================
