--------------------------- MODULE GameUiSurface ---------------------------
(***************************************************************************)
(* Formal safety specification for Engine -> Game Declarative UI Surface:  *)
(*  - Per-panel last-good arena preservation across broken reloads/errors  *)
(*  - Keyed draft & L6 swap handover preservation across reloads & faults  *)
(*  - Locked chord / token / watch safety enforcement                      *)
(*  - Watch-filtered evaluation: unwatched store writes cause 0 evals      *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS
    Mode,       \* "good" | "broken_drops_last_good" | "reload_loses_draft" | "locked_rule_bypass" | "unwatched_wake"
    MaxRev,     \* Maximum layout / draft revision bound for finite model checking
    MaxSteps    \* Maximum eval step bound for finite model checking

VARIABLES
    hasLastGood,
    lastGoodRev,
    bannerActive,
    bannerHasFix,
    draftRev,
    draftSavedRev,
    lockedIntact,
    evalCount,
    watchedDirty,
    lastUnwatchedWoke,
    handoverHasDraft,
    handoverDraftRev,
    lastOp

vars == <<
    hasLastGood,
    lastGoodRev,
    bannerActive,
    bannerHasFix,
    draftRev,
    draftSavedRev,
    lockedIntact,
    evalCount,
    watchedDirty,
    lastUnwatchedWoke,
    handoverHasDraft,
    handoverDraftRev,
    lastOp
>>

TypeOK ==
    /\ hasLastGood \in BOOLEAN
    /\ lastGoodRev \in 0..MaxRev
    /\ bannerActive \in BOOLEAN
    /\ bannerHasFix \in BOOLEAN
    /\ draftRev \in 0..MaxRev
    /\ draftSavedRev \in 0..MaxRev
    /\ lockedIntact \in BOOLEAN
    /\ evalCount \in 0..MaxSteps
    /\ watchedDirty \in BOOLEAN
    /\ lastUnwatchedWoke \in BOOLEAN
    /\ handoverHasDraft \in BOOLEAN
    /\ handoverDraftRev \in 0..MaxRev
    /\ lastOp \in {
          "init", "mount_good", "edit_draft", "reload_good", "reload_broken",
          "locked_violation", "unwatched_write", "watched_write", "watch_wake_eval",
          "save_handover", "restore_handover", "click_fix"
       }

Init ==
    /\ hasLastGood = FALSE
    /\ lastGoodRev = 0
    /\ bannerActive = FALSE
    /\ bannerHasFix = FALSE
    /\ draftRev = 0
    /\ draftSavedRev = 0
    /\ lockedIntact = TRUE
    /\ evalCount = 0
    /\ watchedDirty = FALSE
    /\ lastUnwatchedWoke = FALSE
    /\ handoverHasDraft = FALSE
    /\ handoverDraftRev = 0
    /\ lastOp = "init"

MountGood ==
    /\ ~hasLastGood
    /\ evalCount < MaxSteps
    /\ hasLastGood' = TRUE
    /\ lastGoodRev' = 1
    /\ bannerActive' = FALSE
    /\ bannerHasFix' = FALSE
    /\ evalCount' = evalCount + 1
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "mount_good"
    /\ UNCHANGED <<draftRev, draftSavedRev, lockedIntact, watchedDirty, handoverHasDraft, handoverDraftRev>>

EditDraft ==
    /\ hasLastGood
    /\ draftRev < MaxRev
    /\ draftRev' = draftRev + 1
    /\ draftSavedRev' = draftRev + 1
    /\ handoverHasDraft' = FALSE
    /\ handoverDraftRev' = 0
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "edit_draft"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, bannerActive, bannerHasFix, lockedIntact,
                   evalCount, watchedDirty>>

ReloadGood ==
    /\ hasLastGood
    /\ lastGoodRev < MaxRev
    /\ evalCount < MaxSteps
    /\ lastGoodRev' = lastGoodRev + 1
    /\ bannerActive' = FALSE
    /\ bannerHasFix' = FALSE
    /\ watchedDirty' = FALSE
    /\ draftSavedRev' = IF Mode = "reload_loses_draft" THEN 0 ELSE draftSavedRev
    /\ evalCount' = evalCount + 1
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "reload_good"
    /\ UNCHANGED <<hasLastGood, draftRev, lockedIntact, handoverHasDraft, handoverDraftRev>>

ReloadBroken ==
    /\ hasLastGood
    /\ evalCount < MaxSteps
    /\ IF Mode = "broken_drops_last_good"
       THEN /\ hasLastGood' = FALSE
            /\ lastGoodRev' = 0
       ELSE UNCHANGED <<hasLastGood, lastGoodRev>>
    /\ bannerActive' = TRUE
    /\ bannerHasFix' = TRUE
    /\ evalCount' = evalCount + 1
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "reload_broken"
    /\ UNCHANGED <<draftRev, draftSavedRev, lockedIntact, watchedDirty, handoverHasDraft, handoverDraftRev>>

LockedRuleAttempt ==
    /\ hasLastGood
    /\ evalCount < MaxSteps
    /\ IF Mode = "locked_rule_bypass"
       THEN /\ lockedIntact' = FALSE
            /\ bannerActive' = FALSE
            /\ bannerHasFix' = FALSE
       ELSE /\ UNCHANGED lockedIntact
            /\ bannerActive' = TRUE
            /\ bannerHasFix' = TRUE
    /\ evalCount' = evalCount + 1
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "locked_violation"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, draftRev, draftSavedRev,
                   watchedDirty, handoverHasDraft, handoverDraftRev>>

UnwatchedWrite ==
    /\ hasLastGood
    /\ IF Mode = "unwatched_wake"
       THEN /\ evalCount < MaxSteps
            /\ evalCount' = evalCount + 1
            /\ lastUnwatchedWoke' = TRUE
       ELSE /\ UNCHANGED evalCount
            /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "unwatched_write"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, bannerActive, bannerHasFix, draftRev,
                   draftSavedRev, lockedIntact, watchedDirty, handoverHasDraft, handoverDraftRev>>

WatchedWrite ==
    /\ hasLastGood
    /\ watchedDirty' = IF bannerActive THEN watchedDirty ELSE TRUE
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "watched_write"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, bannerActive, bannerHasFix, draftRev,
                   draftSavedRev, lockedIntact, evalCount, handoverHasDraft, handoverDraftRev>>

WatchWakeEval ==
    /\ hasLastGood
    /\ ~bannerActive
    /\ watchedDirty
    /\ lastGoodRev < MaxRev
    /\ evalCount < MaxSteps
    /\ lastGoodRev' = lastGoodRev + 1
    /\ bannerActive' = FALSE
    /\ bannerHasFix' = FALSE
    /\ watchedDirty' = FALSE
    /\ evalCount' = evalCount + 1
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "watch_wake_eval"
    /\ UNCHANGED <<hasLastGood, draftRev, draftSavedRev, lockedIntact,
                   handoverHasDraft, handoverDraftRev>>

SaveHandover ==
    /\ hasLastGood
    /\ handoverHasDraft' = TRUE
    /\ handoverDraftRev' = draftSavedRev
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "save_handover"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, bannerActive, bannerHasFix, draftRev,
                   draftSavedRev, lockedIntact, evalCount, watchedDirty>>

RestoreHandover(corrupt) ==
    /\ handoverHasDraft
    /\ IF corrupt
       THEN UNCHANGED draftSavedRev
       ELSE draftSavedRev' = handoverDraftRev
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "restore_handover"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, bannerActive, bannerHasFix, draftRev,
                   lockedIntact, evalCount, watchedDirty, handoverHasDraft, handoverDraftRev>>

ClickFixBanner ==
    /\ bannerActive
    /\ lastUnwatchedWoke' = FALSE
    /\ lastOp' = "click_fix"
    /\ UNCHANGED <<hasLastGood, lastGoodRev, bannerActive, bannerHasFix, draftRev,
                   draftSavedRev, lockedIntact, evalCount, watchedDirty, handoverHasDraft, handoverDraftRev>>

Next ==
    \/ MountGood
    \/ EditDraft
    \/ ReloadGood
    \/ ReloadBroken
    \/ LockedRuleAttempt
    \/ UnwatchedWrite
    \/ WatchedWrite
    \/ WatchWakeEval
    \/ SaveHandover
    \/ \E c \in BOOLEAN : RestoreHandover(c)
    \/ ClickFixBanner

Spec == Init /\ [][Next]_vars

(* Invariants *)
LastGoodPreserved ==
    /\ (lastOp /= "init") => (hasLastGood /\ lastGoodRev >= 1)
    /\ (bannerActive => bannerHasFix)

DraftPreservedAcrossReload ==
    draftSavedRev = draftRev

LockedRulesAlwaysIntact ==
    lockedIntact = TRUE

UnwatchedMutationNoEval ==
    ~lastUnwatchedWoke
=============================================================================
