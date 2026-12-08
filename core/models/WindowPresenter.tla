-------------------------- MODULE WindowPresenter --------------------------
(***************************************************************************)
(* nexus core, layer 8: OS window, input, surface presenter, and atomic    *)
(* frame-boundary switch (core/window/).                                   *)
(*                                                                         *)
(* Mode "window" is the code. Reversed witnesses (witnesses/):             *)
(*   "blankswap"   switches to candidate before first frame or clears screen*)
(*                 (NoBlankOnSwap)                                         *)
(*   "rescueleak"  forwards rescue chord to app instead of intercepting    *)
(*                 (RescueNeverLeaked)                                     *)
(*   "crashdrop"   drops last finished surface when owner crashes/hangs    *)
(*                 (SurfacePreservedOnCrash)                               *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Mode

ASSUME Mode \in {"window", "blankswap", "rescueleak", "crashdrop"}

AppOwners == {"lg", "cand"}
AllOwners == {"none", "lg", "cand", "rescue"}
Sizes == {1, 2}

VARIABLES
    activeOwner,       \* "none", "lg", "cand", or "rescue" (input/logical target)
    presentedSurface,  \* "none", "lg", "cand", or "rescue" (visible on display)
    presentedSize,     \* {0, 1, 2}: actual pixel size of currently scanned-out surface
    swapPending,       \* TRUE while waiting for candidate first frame at boundary
    pendingOwner,      \* "none", "lg", or "cand"
    surfaceReady,      \* [AppOwners -> BOOLEAN]
    alive,             \* [AppOwners -> BOOLEAN]
    winSize,           \* {1, 2}
    surfSize,          \* [AppOwners -> {0, 1, 2}] latest ready surface size
    rescueSurface,     \* BOOLEAN: rescue pixel buffer initialized
    rescueMode,        \* BOOLEAN: kernel rescue view active
    preRescueOwner,    \* "none", "lg", or "cand" (recorded on rescue entry)
    stretched,         \* BOOLEAN: presented app surface scaled to new window size
    everPresented,     \* BOOLEAN: at least one frame has been presented
    blankOnSwap,       \* sticky fault latch
    rescueLeaked,      \* sticky fault latch
    crashDropped       \* sticky fault latch

vars == <<
    activeOwner, presentedSurface, presentedSize, swapPending, pendingOwner,
    surfaceReady, alive, winSize, surfSize, rescueSurface,
    rescueMode, preRescueOwner, stretched, everPresented, blankOnSwap, rescueLeaked, crashDropped
>>

Init ==
    /\ activeOwner = "none"
    /\ presentedSurface = "none"
    /\ presentedSize = 0
    /\ swapPending = FALSE
    /\ pendingOwner = "none"
    /\ surfaceReady = [o \in AppOwners |-> FALSE]
    /\ alive = [o \in AppOwners |-> FALSE]
    /\ winSize = 1
    /\ surfSize = [o \in AppOwners |-> 0]
    /\ rescueSurface = FALSE
    /\ rescueMode = FALSE
    /\ preRescueOwner = "none"
    /\ stretched = FALSE
    /\ everPresented = FALSE
    /\ blankOnSwap = FALSE
    /\ rescueLeaked = FALSE
    /\ crashDropped = FALSE

ActivateInitial(o) ==
    /\ o \in AppOwners
    /\ alive' = [alive EXCEPT ![o] = TRUE]
    /\ activeOwner' = IF activeOwner = "none" THEN o ELSE activeOwner
    /\ UNCHANGED <<
        presentedSurface, presentedSize, swapPending, pendingOwner, surfaceReady,
        winSize, surfSize, rescueSurface, rescueMode, preRescueOwner, stretched,
        everPresented, blankOnSwap, rescueLeaked, crashDropped
       >>

SubmitSurface(o, sz) ==
    /\ o \in AppOwners
    /\ sz \in Sizes
    /\ alive' = [alive EXCEPT ![o] = TRUE]
    /\ surfaceReady' = [surfaceReady EXCEPT ![o] = TRUE]
    /\ surfSize' = [surfSize EXCEPT ![o] = sz]
    /\ UNCHANGED <<
        activeOwner, presentedSurface, presentedSize, swapPending, pendingOwner,
        winSize, rescueSurface, rescueMode, preRescueOwner, stretched,
        everPresented, blankOnSwap, rescueLeaked, crashDropped
       >>

RequestSwap(o) ==
    /\ o \in AppOwners
    /\ ~rescueMode
    /\ alive' = [alive EXCEPT ![o] = TRUE]
    /\ swapPending' = TRUE
    /\ pendingOwner' = o
    /\ UNCHANGED <<
        activeOwner, presentedSurface, presentedSize, surfaceReady,
        winSize, surfSize, rescueSurface, rescueMode, preRescueOwner, stretched,
        everPresented, blankOnSwap, rescueLeaked, crashDropped
       >>

CommitFrame ==
    IF rescueMode THEN
        /\ rescueSurface' = TRUE
        /\ activeOwner' = "rescue"
        /\ presentedSurface' = "rescue"
        /\ presentedSize' = 0
        /\ stretched' = FALSE
        /\ everPresented' = TRUE
        /\ UNCHANGED <<
            swapPending, pendingOwner, surfaceReady, alive, winSize,
            surfSize, rescueMode, preRescueOwner, blankOnSwap, rescueLeaked, crashDropped
           >>
    ELSE IF swapPending THEN
        IF Mode = "blankswap" THEN
            /\ activeOwner' = pendingOwner
            /\ presentedSurface' = "none"
            /\ presentedSize' = 0
            /\ pendingOwner' = "none"
            /\ swapPending' = FALSE
            /\ blankOnSwap' = TRUE
            /\ stretched' = FALSE
            /\ UNCHANGED <<
                surfaceReady, alive, winSize, surfSize, rescueSurface,
                rescueMode, preRescueOwner, everPresented, rescueLeaked, crashDropped
               >>
        ELSE IF pendingOwner \in AppOwners /\ alive[pendingOwner] /\ surfaceReady[pendingOwner] THEN
            /\ activeOwner' = pendingOwner
            /\ presentedSurface' = pendingOwner
            /\ presentedSize' = surfSize[pendingOwner]
            /\ pendingOwner' = "none"
            /\ swapPending' = FALSE
            /\ stretched' = (surfSize[pendingOwner] # winSize)
            /\ everPresented' = TRUE
            /\ UNCHANGED <<
                surfaceReady, alive, winSize, surfSize, rescueSurface,
                rescueMode, preRescueOwner, blankOnSwap, rescueLeaked, crashDropped
               >>
        ELSE IF presentedSurface \in AppOwners /\ surfaceReady[presentedSurface] THEN
            /\ presentedSize' = surfSize[presentedSurface]
            /\ stretched' = (surfSize[presentedSurface] # winSize)
            /\ everPresented' = TRUE
            /\ UNCHANGED <<
                activeOwner, presentedSurface, swapPending, pendingOwner,
                surfaceReady, alive, winSize, surfSize, rescueSurface,
                rescueMode, preRescueOwner, blankOnSwap, rescueLeaked, crashDropped
               >>
        ELSE
            /\ stretched' = FALSE
            /\ UNCHANGED <<
                activeOwner, presentedSurface, presentedSize, swapPending, pendingOwner,
                surfaceReady, alive, winSize, surfSize, rescueSurface,
                rescueMode, preRescueOwner, everPresented, blankOnSwap, rescueLeaked, crashDropped
               >>
    ELSE
        LET tgt == IF presentedSurface \in AppOwners THEN presentedSurface
                   ELSE IF activeOwner \in AppOwners THEN activeOwner
                   ELSE "none"
        IN IF tgt \in AppOwners /\ surfaceReady[tgt] THEN
            /\ activeOwner' = tgt
            /\ presentedSurface' = tgt
            /\ presentedSize' = surfSize[tgt]
            /\ stretched' = (surfSize[tgt] # winSize)
            /\ everPresented' = TRUE
            /\ UNCHANGED <<
                swapPending, pendingOwner, surfaceReady, alive, winSize,
                surfSize, rescueSurface, rescueMode, preRescueOwner, blankOnSwap,
                rescueLeaked, crashDropped
               >>
        ELSE
            /\ UNCHANGED vars

Rollback(o) ==
    /\ o \in AppOwners
    /\ surfaceReady[o]
    /\ rescueMode' = FALSE
    /\ preRescueOwner' = "none"
    /\ swapPending' = FALSE
    /\ pendingOwner' = "none"
    /\ activeOwner' = o
    /\ presentedSurface' = o
    /\ presentedSize' = surfSize[o]
    /\ stretched' = (surfSize[o] # winSize)
    /\ everPresented' = TRUE
    /\ UNCHANGED <<
        surfaceReady, alive, winSize, surfSize, rescueSurface,
        blankOnSwap, rescueLeaked, crashDropped
       >>

OwnerCrash(o) ==
    /\ o \in AppOwners
    /\ alive' = [alive EXCEPT ![o] = FALSE]
    /\ swapPending' = IF pendingOwner = o THEN FALSE ELSE swapPending
    /\ pendingOwner' = IF pendingOwner = o THEN "none" ELSE pendingOwner
    /\ IF Mode = "crashdrop" /\ o = presentedSurface THEN
           /\ presentedSurface' = "none"
           /\ presentedSize' = 0
           /\ crashDropped' = TRUE
           /\ stretched' = FALSE
           /\ UNCHANGED <<activeOwner, rescueSurface, rescueMode, preRescueOwner, everPresented>>
       ELSE IF presentedSurface = "none" /\ ~rescueMode THEN
           /\ rescueMode' = TRUE
           /\ rescueSurface' = TRUE
           /\ preRescueOwner' = IF activeOwner \in AppOwners THEN activeOwner ELSE "none"
           /\ activeOwner' = "rescue"
           /\ presentedSurface' = "rescue"
           /\ presentedSize' = 0
           /\ stretched' = FALSE
           /\ everPresented' = TRUE
           /\ UNCHANGED crashDropped
       ELSE
           /\ UNCHANGED <<activeOwner, presentedSurface, presentedSize, rescueSurface, rescueMode, preRescueOwner, stretched, everPresented, crashDropped>>
    /\ UNCHANGED <<surfaceReady, winSize, surfSize, blankOnSwap, rescueLeaked>>

Resize(sz) ==
    /\ sz \in Sizes
    /\ winSize' = sz
    /\ stretched' = IF presentedSurface \in AppOwners
                    THEN (presentedSize # sz)
                    ELSE FALSE
    /\ UNCHANGED <<
        activeOwner, presentedSurface, presentedSize, swapPending, pendingOwner,
        surfaceReady, alive, surfSize, rescueSurface, rescueMode, preRescueOwner,
        everPresented, blankOnSwap, rescueLeaked, crashDropped
       >>

RescueChordEnter ==
    /\ ~rescueMode
    /\ IF Mode = "rescueleak" THEN
           /\ rescueLeaked' = TRUE
           /\ UNCHANGED <<
                activeOwner, presentedSurface, presentedSize, rescueSurface, rescueMode, preRescueOwner, stretched, everPresented
              >>
       ELSE
           /\ rescueMode' = TRUE
           /\ rescueSurface' = TRUE
           /\ preRescueOwner' = IF presentedSurface \in AppOwners THEN presentedSurface
                                ELSE IF activeOwner \in AppOwners THEN activeOwner
                                ELSE "none"
           /\ activeOwner' = "rescue"
           /\ presentedSurface' = "rescue"
           /\ presentedSize' = 0
           /\ stretched' = FALSE
           /\ everPresented' = TRUE
           /\ UNCHANGED rescueLeaked
    /\ UNCHANGED <<
        swapPending, pendingOwner, surfaceReady, alive, winSize,
        surfSize, blankOnSwap, crashDropped
       >>

RescueChordToggleExit(o) ==
    /\ rescueMode
    /\ o \in AppOwners
    /\ o = preRescueOwner
    /\ alive[o]
    /\ surfaceReady[o]
    /\ IF Mode = "rescueleak" THEN
           /\ rescueLeaked' = TRUE
           /\ UNCHANGED <<activeOwner, presentedSurface, presentedSize, swapPending, pendingOwner, rescueMode, preRescueOwner, stretched, everPresented>>
       ELSE
           /\ rescueMode' = FALSE
           /\ swapPending' = FALSE
           /\ pendingOwner' = "none"
           /\ preRescueOwner' = "none"
           /\ activeOwner' = o
           /\ presentedSurface' = o
           /\ presentedSize' = surfSize[o]
           /\ stretched' = (surfSize[o] # winSize)
           /\ everPresented' = TRUE
           /\ UNCHANGED rescueLeaked
    /\ UNCHANGED <<
        surfaceReady, alive, winSize,
        surfSize, rescueSurface, blankOnSwap, crashDropped
       >>

ExitRescue(o) ==
    /\ o \in AppOwners
    /\ surfaceReady[o]
    /\ rescueMode' = FALSE
    /\ swapPending' = FALSE
    /\ pendingOwner' = "none"
    /\ preRescueOwner' = "none"
    /\ activeOwner' = o
    /\ presentedSurface' = o
    /\ presentedSize' = surfSize[o]
    /\ stretched' = (surfSize[o] # winSize)
    /\ everPresented' = TRUE
    /\ UNCHANGED <<
        surfaceReady, alive, winSize, surfSize, rescueSurface,
        blankOnSwap, rescueLeaked, crashDropped
       >>

NormalInput ==
    /\ UNCHANGED vars

Next ==
    \/ \E o \in AppOwners : ActivateInitial(o)
    \/ \E o \in AppOwners, sz \in Sizes : SubmitSurface(o, sz)
    \/ \E o \in AppOwners : RequestSwap(o)
    \/ CommitFrame
    \/ \E o \in AppOwners : Rollback(o)
    \/ \E o \in AppOwners : OwnerCrash(o)
    \/ \E sz \in Sizes : Resize(sz)
    \/ RescueChordEnter
    \/ \E o \in AppOwners : RescueChordToggleExit(o)
    \/ \E o \in AppOwners : ExitRescue(o)
    \/ NormalInput

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ activeOwner \in AllOwners
    /\ presentedSurface \in AllOwners
    /\ presentedSize \in {0, 1, 2}
    /\ swapPending \in BOOLEAN
    /\ pendingOwner \in {"none", "lg", "cand"}
    /\ surfaceReady \in [AppOwners -> BOOLEAN]
    /\ alive \in [AppOwners -> BOOLEAN]
    /\ winSize \in Sizes
    /\ surfSize \in [AppOwners -> {0, 1, 2}]
    /\ rescueSurface \in BOOLEAN
    /\ rescueMode \in BOOLEAN
    /\ preRescueOwner \in {"none", "lg", "cand"}
    /\ stretched \in BOOLEAN
    /\ everPresented \in BOOLEAN
    /\ blankOnSwap \in BOOLEAN
    /\ rescueLeaked \in BOOLEAN
    /\ crashDropped \in BOOLEAN

NoBlankOnSwap ==
    /\ ~blankOnSwap
    /\ (presentedSurface \in AppOwners => surfaceReady[presentedSurface])

RescueNeverLeaked ==
    ~rescueLeaked

SurfacePreservedOnCrash ==
    /\ ~crashDropped
    /\ (everPresented => presentedSurface # "none")

RescueOwnsScreen ==
    rescueMode => (activeOwner = "rescue" /\ presentedSurface = "rescue")

ResizeStretchedUntilMatch ==
    (presentedSurface \in AppOwners) => (stretched <=> (presentedSize # winSize))

PreRescueOwnerValid ==
    (~rescueMode => preRescueOwner = "none")
=============================================================================
