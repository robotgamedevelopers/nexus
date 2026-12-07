------------------------- MODULE AppWindowHandover -------------------------
(* Engine Layer A11: Window Handover State Preservation across Core L7 Swaps.
   Verifies open tabs, active tab, scroll positions, drafts/quoted images, selections,
   undo-close stack, and lock posture survive live engine swap without loss or corruption. *)
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS MaxTabs, Bug

VARIABLES openTabs, activeTab, scrollMap, draftMap, selMap, closedTabs, locked,
          snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked,
          committedOk, corruptRejected

vars == <<openTabs, activeTab, scrollMap, draftMap, selMap, closedTabs, locked,
          snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked,
          committedOk, corruptRejected>>

Tabs == 1..MaxTabs

ZeroScroll == [t \in Tabs |-> 0]
ZeroDraft  == [t \in Tabs |-> 0]
ZeroSel    == [t \in Tabs |-> FALSE]

TypeOK ==
    /\ openTabs \subseteq Tabs
    /\ activeTab \in ({0} \cup Tabs)
    /\ activeTab \in (IF openTabs = {} THEN {0} ELSE openTabs)
    /\ scrollMap \in [Tabs -> 0..1]
    /\ draftMap \in [Tabs -> 0..1]
    /\ selMap \in [Tabs -> BOOLEAN]
    /\ closedTabs \subseteq Tabs
    /\ openTabs \cap closedTabs = {}
    /\ locked \in BOOLEAN
    /\ snapValid \in BOOLEAN
    /\ committedOk \in BOOLEAN
    /\ corruptRejected \in BOOLEAN

ResetSnap ==
    /\ snapValid' = FALSE
    /\ snapTabs' = {}
    /\ snapActive' = 0
    /\ snapScroll' = ZeroScroll
    /\ snapDraft' = ZeroDraft
    /\ snapSel' = ZeroSel
    /\ snapClosed' = {}
    /\ snapLocked' = FALSE

Init ==
    /\ openTabs = {1}
    /\ activeTab = 1
    /\ scrollMap = ZeroScroll
    /\ draftMap = ZeroDraft
    /\ selMap = ZeroSel
    /\ closedTabs = {}
    /\ locked = FALSE
    /\ snapValid = FALSE
    /\ snapTabs = {}
    /\ snapActive = 0
    /\ snapScroll = ZeroScroll
    /\ snapDraft = ZeroDraft
    /\ snapSel = ZeroSel
    /\ snapClosed = {}
    /\ snapLocked = FALSE
    /\ committedOk = TRUE
    /\ corruptRejected = TRUE

OpenTab(t) ==
    /\ ~snapValid
    /\ t \notin openTabs /\ t \notin closedTabs
    /\ openTabs' = openTabs \cup {t}
    /\ activeTab' = IF activeTab = 0 THEN t ELSE activeTab
    /\ UNCHANGED <<scrollMap, draftMap, selMap, closedTabs, locked,
                   snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

EditTab(t, s, d, sel) ==
    /\ ~snapValid
    /\ t \in openTabs
    /\ activeTab' = t
    /\ scrollMap' = [scrollMap EXCEPT ![t] = s]
    /\ draftMap' = [draftMap EXCEPT ![t] = d]
    /\ selMap' = [selMap EXCEPT ![t] = sel]
    /\ UNCHANGED <<openTabs, closedTabs, locked,
                   snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

CloseTab(t) ==
    /\ ~snapValid
    /\ t \in openTabs
    /\ openTabs' = openTabs \ {t}
    /\ closedTabs' = closedTabs \cup {t}
    /\ activeTab' = IF openTabs' = {} THEN 0 ELSE IF activeTab = t THEN CHOOSE x \in openTabs' : TRUE ELSE activeTab
    /\ UNCHANGED <<scrollMap, draftMap, selMap, locked,
                   snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

UndoClose(t) ==
    /\ ~snapValid
    /\ t \in closedTabs
    /\ closedTabs' = closedTabs \ {t}
    /\ openTabs' = openTabs \cup {t}
    /\ activeTab' = t
    /\ UNCHANGED <<scrollMap, draftMap, selMap, locked,
                   snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

StartSwap ==
    /\ ~snapValid
    /\ snapValid' = TRUE
    /\ snapTabs' = openTabs
    /\ snapActive' = activeTab
    /\ snapScroll' = scrollMap
    /\ snapDraft' = draftMap
    /\ snapSel' = selMap
    /\ snapClosed' = closedTabs
    /\ snapLocked' = locked
    /\ UNCHANGED <<openTabs, activeTab, scrollMap, draftMap, selMap, closedTabs, locked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

FinishSwap ==
    /\ snapValid
    /\ openTabs' = IF Bug = "lose_tab" /\ snapTabs # {} THEN snapTabs \ {CHOOSE x \in snapTabs : TRUE} ELSE snapTabs
    /\ activeTab' = IF openTabs' = {} THEN 0 ELSE IF snapActive \in openTabs' THEN snapActive ELSE CHOOSE x \in openTabs' : TRUE
    /\ scrollMap' = IF Bug = "reset_scroll" THEN ZeroScroll ELSE snapScroll
    /\ draftMap' = IF Bug = "drop_draft" THEN ZeroDraft ELSE snapDraft
    /\ selMap' = snapSel
    /\ closedTabs' = snapClosed
    /\ locked' = IF Bug = "lock_bypass" THEN FALSE ELSE snapLocked
    /\ committedOk' =
        /\ openTabs' = snapTabs
        /\ activeTab' = snapActive
        /\ scrollMap' = snapScroll
        /\ draftMap' = snapDraft
        /\ selMap' = snapSel
        /\ closedTabs' = snapClosed
        /\ locked' = snapLocked
    /\ ResetSnap
    /\ corruptRejected' = TRUE

FailSwapRollback ==
    /\ snapValid
    /\ ResetSnap
    /\ UNCHANGED <<openTabs, activeTab, scrollMap, draftMap, selMap, closedTabs, locked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

CorruptApply ==
    /\ IF Bug = "corrupt_apply"
          THEN /\ corruptRejected' = FALSE /\ openTabs' = {} /\ activeTab' = 0
          ELSE /\ corruptRejected' = TRUE /\ UNCHANGED <<openTabs, activeTab>>
    /\ UNCHANGED <<scrollMap, draftMap, selMap, closedTabs, locked,
                   snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked>>
    /\ committedOk' = TRUE

ToggleLock ==
    /\ ~snapValid
    /\ locked' = ~locked
    /\ UNCHANGED <<openTabs, activeTab, scrollMap, draftMap, selMap, closedTabs,
                   snapValid, snapTabs, snapActive, snapScroll, snapDraft, snapSel, snapClosed, snapLocked>>
    /\ committedOk' = TRUE /\ corruptRejected' = TRUE

Next ==
    \/ \E t \in Tabs : OpenTab(t)
    \/ \E t \in openTabs, s \in 0..1, d \in 0..1, sel \in BOOLEAN : EditTab(t, s, d, sel)
    \/ \E t \in openTabs : CloseTab(t)
    \/ \E t \in closedTabs : UndoClose(t)
    \/ StartSwap
    \/ FinishSwap
    \/ FailSwapRollback
    \/ CorruptApply
    \/ ToggleLock

Spec == Init /\ [][Next]_vars

HandoverPreservesState == committedOk
NoCorruptCommit == corruptRejected
=============================================================================
