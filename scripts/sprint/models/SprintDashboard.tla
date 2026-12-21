--------------------------- MODULE SprintDashboard ---------------------------
EXTENDS Naturals, FiniteSets

CONSTANT Fault
ASSUME Fault \in {"none", "GreyWait", "PostDoneRetry", "StaleAction"}

Cards == {"c1", "c2"}
Workers == {"w1"}
CardStates == {"pending", "active", "done"}
WaitKinds == {"none", "user", "review"}
PipLooks == {"grey", "pulse_blue", "red"}

VARIABLES
    cardState,
    workerWait,
    coordHeld,
    coordAssigned,
    displayedPip,
    postDoneRetryAttempted,
    staleActionAccepted,
    cardEpoch

vars == <<cardState, workerWait, coordHeld, coordAssigned,
          displayedPip, postDoneRetryAttempted, staleActionAccepted, cardEpoch>>

StreamActive == \E c \in Cards : cardState[c] # "done"

TypeOK ==
    /\ cardState \in [Cards -> CardStates]
    /\ workerWait \in [Workers -> WaitKinds]
    /\ coordHeld \in BOOLEAN
    /\ coordAssigned \in BOOLEAN
    /\ displayedPip \in [Workers -> PipLooks]
    /\ postDoneRetryAttempted \in BOOLEAN
    /\ staleActionAccepted \in BOOLEAN
    /\ cardEpoch \in [Cards -> {1, 2}]

Init ==
    /\ cardState = [c \in Cards |-> "pending"]
    /\ workerWait = [w \in Workers |-> "none"]
    /\ coordHeld = TRUE
    /\ coordAssigned = FALSE
    /\ displayedPip = [w \in Workers |-> "grey"]
    /\ postDoneRetryAttempted = FALSE
    /\ staleActionAccepted = FALSE
    /\ cardEpoch = [c \in Cards |-> 1]

ActivateCard(c) ==
    /\ c \in Cards
    /\ cardState[c] = "pending"
    /\ cardState' = [cardState EXCEPT ![c] = "active"]
    /\ cardEpoch' = IF c = "c1"
                    THEN [cardEpoch EXCEPT ![c] = IF cardEpoch[c] = 1 THEN 2 ELSE 1]
                    ELSE cardEpoch
    /\ UNCHANGED <<workerWait, coordHeld, coordAssigned, displayedPip,
                 postDoneRetryAttempted, staleActionAccepted>>

FinishCard(c) ==
    /\ c \in Cards
    /\ cardState[c] = "active"
    /\ cardState' = [cardState EXCEPT ![c] = "done"]
    /\ UNCHANGED <<workerWait, coordHeld, coordAssigned, displayedPip,
                 postDoneRetryAttempted, staleActionAccepted, cardEpoch>>

RequeueCard(c) ==
    /\ c \in Cards
    /\ cardState[c] = "done"
    /\ cardState' = [cardState EXCEPT ![c] = "pending"]
    /\ UNCHANGED <<workerWait, coordHeld, coordAssigned, displayedPip,
                 postDoneRetryAttempted, staleActionAccepted, cardEpoch>>

SetWorkerWait(w, wk) ==
    /\ w \in Workers
    /\ wk \in WaitKinds
    /\ workerWait' = [workerWait EXCEPT ![w] = wk]
    /\ displayedPip' = [displayedPip EXCEPT ![w] = IF wk = "none" THEN "grey" ELSE "pulse_blue"]
    /\ UNCHANGED <<cardState, coordHeld, coordAssigned, postDoneRetryAttempted, staleActionAccepted, cardEpoch>>

RefusePostDoneRetry ==
    /\ cardState' = [c \in Cards |-> "done"]
    /\ UNCHANGED <<workerWait, coordHeld, coordAssigned, displayedPip,
                 postDoneRetryAttempted, staleActionAccepted, cardEpoch>>

RefuseStaleAction ==
    UNCHANGED vars

RenderTick ==
    UNCHANGED vars

\* Fault witnesses
FaultGreyWait(w, wk) ==
    /\ Fault = "GreyWait"
    /\ w \in Workers
    /\ wk \in {"user", "review"}
    /\ workerWait' = [workerWait EXCEPT ![w] = wk]
    /\ displayedPip' = [displayedPip EXCEPT ![w] = "grey"]
    /\ UNCHANGED <<cardState, coordHeld, coordAssigned, postDoneRetryAttempted, staleActionAccepted, cardEpoch>>

FaultPostDoneRetry ==
    /\ Fault = "PostDoneRetry"
    /\ cardState' = [c \in Cards |-> "done"]
    /\ postDoneRetryAttempted' = TRUE
    /\ UNCHANGED <<workerWait, coordHeld, coordAssigned, displayedPip, staleActionAccepted, cardEpoch>>

FaultStaleAction ==
    /\ Fault = "StaleAction"
    /\ staleActionAccepted' = TRUE
    /\ UNCHANGED <<cardState, workerWait, coordHeld, coordAssigned, displayedPip, postDoneRetryAttempted, cardEpoch>>

Next ==
    \/ \E c \in Cards : ActivateCard(c) \/ FinishCard(c) \/ RequeueCard(c)
    \/ \E w \in Workers, wk \in WaitKinds : SetWorkerWait(w, wk)
    \/ RefusePostDoneRetry
    \/ RefuseStaleAction
    \/ RenderTick
    \/ \E w \in Workers, wk \in {"user", "review"} : FaultGreyWait(w, wk)
    \/ FaultPostDoneRetry
    \/ FaultStaleAction

Spec == Init /\ [][Next]_vars

\* Dashboard UI invariants
R239WaitPrecedence ==
    \A w \in Workers : (workerWait[w] # "none") => (displayedPip[w] = "pulse_blue")
NoPostDoneRetry == postDoneRetryAttempted = FALSE
NoStaleAction == staleActionAccepted = FALSE
HeldCoordNeverAssigned == coordHeld => ~coordAssigned
=============================================================================
