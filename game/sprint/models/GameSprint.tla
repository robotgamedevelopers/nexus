----------------------------- MODULE GameSprint -----------------------------
(***************************************************************************)
(* nexus scripting layer S7+S8: Sprint Card Machine & Run Loop.            *)
(*                                                                         *)
(* Models:                                                                 *)
(*   - Card lifecycle: queued -> working -> reading -> judging ->          *)
(*     ready_to_land -> landed (plus held / rework / release).             *)
(*   - Held coordinator seat survives rehook across bus restarts without   *)
(*     ever being dealt worker/reader cards.                               *)
(*   - Adversarial cold read: reviewer never authored any attempt of card. *)
(*   - Exclusive single-worker claim per .w attempt.                       *)
(*   - PATHS: scope check + DONE-WHEN gates at Head SHA + read-ok to land. *)
(*   - Never loop land-rate retries after stream active == 0.              *)
(*                                                                         *)
(* Fault = "none" is the Starlark code. Reversed witnesses (witnesses/):   *)
(*   "selfreview"     deals .r read of card C to C's own author            *)
(*   "dealtoheld"     deals a card to a seat with held = TRUE              *)
(*   "doubleclaim"    two workers claim the same working attempt           *)
(*   "landunreviewed" lands card without required read-ok + green gates    *)
(*   "pathsviolation" accepts commit touching file outside PATHS:          *)
(*   "postdoneretry"  loops land-rate retry after stream active == 0       *)
(*   "selfunhold"     a hook takes held from the request, so a held seat   *)
(*                    unhooks and hooks again unheld                       *)
(*   "rawcardwrite"   a seat writes a card record outside its verbs: lifts *)
(*                    the coordinator's hold and deals the card to itself  *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Fault

ASSUME Fault \in {
    "none", "selfreview", "dealtoheld", "doubleclaim",
    "landunreviewed", "pathsviolation", "postdoneretry", "selfunhold", "rawcardwrite"
}

Seats == {"coord", "w1", "w2"}
Cards == {"c1", "c2"}
Paths == {"in_scope", "outside_paths"}
CardStates == {"queued", "working", "reading", "judging", "ready_to_land", "landed", "held"}
Roles == {"none", "worker", "reader", "coordinator"}

VARIABLES
    busGen,
    seatRole,
    seatHeld,
    holdSet,
    cardHoldSet,
    seatSession,
    seatHand,
    cardState,
    cardAuthors,
    workHolders,
    cardReviewers,
    cardReadOk,
    cardGateOk,
    cardPaths,
    landRateOpen,
    retriedAfterDone

vars == <<
    busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, seatHand,
    cardState, cardAuthors, workHolders, cardReviewers,
    cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone
>>

ActiveCount == Cardinality({c \in Cards : cardState[c] # "landed"})
Hooked(s) == seatRole[s] # "none" /\ seatSession[s] = busGen

Init ==
    /\ busGen = 1
    /\ seatRole = [s \in Seats |-> IF s = "coord" THEN "coordinator" ELSE "worker"]
    /\ seatHeld = [s \in Seats |-> IF s = "coord" THEN TRUE ELSE FALSE]
    /\ holdSet = seatHeld
    /\ cardHoldSet = [c \in Cards |-> FALSE]
    /\ seatSession = [s \in Seats |-> 1]
    /\ seatHand = [s \in Seats |-> {}]
    /\ cardState = [c \in Cards |-> "queued"]
    /\ cardAuthors = [c \in Cards |-> {}]
    /\ workHolders = [c \in Cards |-> {}]
    /\ cardReviewers = [c \in Cards |-> {}]
    /\ cardReadOk = [c \in Cards |-> FALSE]
    /\ cardGateOk = [c \in Cards |-> FALSE]
    /\ cardPaths = [c \in Cards |-> {}]
    /\ landRateOpen = TRUE
    /\ retriedAfterDone = FALSE

RestartBus ==
    /\ busGen = 1
    /\ busGen' = 2
    /\ UNCHANGED <<
        seatRole, seatHeld, holdSet, cardHoldSet, seatSession, seatHand,
        cardState, cardAuthors, workHolders, cardReviewers,
        cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone
       >>

RehookSeat(s) ==
    /\ s \in Seats
    /\ seatRole[s] # "none"
    /\ seatSession[s] # busGen
    /\ seatSession' = [seatSession EXCEPT ![s] = busGen]
    /\ UNCHANGED <<
        busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatHand,
        cardState, cardAuthors, workHolders, cardReviewers,
        cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone
       >>

ToggleHoldSeat(s, h) ==
    /\ s \in Seats /\ h \in BOOLEAN
    /\ seatHeld' = [seatHeld EXCEPT ![s] = h]
    /\ holdSet' = [holdSet EXCEPT ![s] = h]
    /\ IF h
         THEN /\ seatHand' = [seatHand EXCEPT ![s] = {}]
              /\ cardState' = [c \in Cards |-> IF c \in seatHand[s] /\ cardState[c] = "working" THEN "queued" ELSE cardState[c]]
              /\ workHolders' = [c \in Cards |-> workHolders[c] \ {s}]
              /\ cardReviewers' = [c \in Cards |-> cardReviewers[c] \ {s}]
         ELSE UNCHANGED <<seatHand, cardState, workHolders, cardReviewers>>
    /\ UNCHANGED <<busGen, seatRole, cardHoldSet, seatSession, cardAuthors, cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

\* A seat unhooks: its session ends and its hand goes back; its hold is untouched (unhook_seat).
UnhookSeat(s) ==
    /\ Hooked(s)
    /\ seatSession' = [seatSession EXCEPT ![s] = 0]
    /\ seatHand' = [seatHand EXCEPT ![s] = {}]
    /\ cardState' = [c \in Cards |-> IF c \in seatHand[s] /\ cardState[c] = "working" THEN "queued" ELSE cardState[c]]
    /\ workHolders' = [c \in Cards |-> workHolders[c] \ {s}]
    /\ cardReviewers' = [c \in Cards |-> cardReviewers[c] \ {s}]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, cardAuthors, cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

\* An unhooked seat hooks again (hook_seat on an existing row). held is server-owned: the hook keeps it,
\* whatever the request asked. Fault "selfunhold" takes it from the request instead.
HookSeat(s) ==
    /\ seatRole[s] # "none"
    /\ seatSession[s] = 0
    /\ seatSession' = [seatSession EXCEPT ![s] = busGen]
    /\ IF Fault = "selfunhold"
         THEN \E h \in BOOLEAN : seatHeld' = [seatHeld EXCEPT ![s] = h]
         ELSE UNCHANGED seatHeld
    /\ UNCHANGED <<busGen, seatRole, holdSet, cardHoldSet, seatHand, cardState, cardAuthors, workHolders, cardReviewers,
                   cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

DealWork(c, s) ==
    /\ c \in Cards /\ s \in Seats
    /\ Hooked(s)
    /\ seatRole[s] = "worker" \/ (Fault = "dealtoheld" /\ s = "coord")
    /\ ~seatHeld[s] \/ Fault = "dealtoheld"
    /\ cardState[c] = "queued" \/ (Fault = "doubleclaim" /\ cardState[c] = "working" /\ s \notin workHolders[c])
    /\ cardState' = [cardState EXCEPT ![c] = "working"]
    /\ workHolders' = [workHolders EXCEPT ![c] = @ \cup {s}]
    /\ seatHand' = [seatHand EXCEPT ![s] = @ \cup {c}]
    /\ UNCHANGED <<
        busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession,
        cardAuthors, cardReviewers, cardReadOk, cardGateOk, cardPaths,
        landRateOpen, retriedAfterDone
       >>

FinishWork(c, s, touched) ==
    /\ c \in Cards /\ s \in Seats
    /\ cardState[c] = "working"
    /\ s \in workHolders[c]
    /\ touched \in {{"in_scope"}, {"in_scope", "outside_paths"}}
    /\ ("outside_paths" \notin touched) \/ Fault = "pathsviolation"
    /\ cardState' = [cardState EXCEPT ![c] = "reading"]
    /\ cardAuthors' = [cardAuthors EXCEPT ![c] = @ \cup {s}]
    /\ workHolders' = [workHolders EXCEPT ![c] = @ \ {s}]
    /\ seatHand' = [seatHand EXCEPT ![s] = @ \ {c}]
    /\ cardPaths' = [cardPaths EXCEPT ![c] = touched]
    /\ cardReadOk' = [cardReadOk EXCEPT ![c] = FALSE]
    /\ cardGateOk' = [cardGateOk EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, cardReviewers, landRateOpen, retriedAfterDone>>

DealRead(c, s) ==
    /\ c \in Cards /\ s \in Seats
    /\ Hooked(s)
    /\ seatRole[s] \in {"worker", "reader"} \/ (Fault = "dealtoheld" /\ s = "coord")
    /\ ~seatHeld[s] \/ Fault = "dealtoheld"
    /\ cardState[c] = "reading"
    /\ s \notin cardReviewers[c]
    /\ (s \notin cardAuthors[c]) \/ Fault = "selfreview"
    /\ cardReviewers' = [cardReviewers EXCEPT ![c] = @ \cup {s}]
    /\ seatHand' = [seatHand EXCEPT ![s] = @ \cup {c}]
    /\ UNCHANGED <<
        busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession,
        cardState, cardAuthors, workHolders, cardReadOk, cardGateOk, cardPaths,
        landRateOpen, retriedAfterDone
       >>

SubmitRead(c, s, yes) ==
    /\ c \in Cards /\ s \in Seats /\ yes \in BOOLEAN
    /\ cardState[c] = "reading"
    /\ s \in cardReviewers[c]
    /\ (s \notin cardAuthors[c]) \/ Fault = "selfreview"
    /\ cardReviewers' = [cardReviewers EXCEPT ![c] = @ \ {s}]
    /\ seatHand' = [seatHand EXCEPT ![s] = @ \ {c}]
    /\ IF yes
         THEN /\ cardReadOk' = [cardReadOk EXCEPT ![c] = TRUE]
              /\ cardState' = [cardState EXCEPT ![c] = "judging"]
         ELSE /\ cardReadOk' = [cardReadOk EXCEPT ![c] = FALSE]
              /\ cardState' = [cardState EXCEPT ![c] = "queued"]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, cardAuthors, workHolders, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

RunGates(c, ok) ==
    /\ c \in Cards /\ ok \in BOOLEAN
    /\ cardState[c] = "judging"
    /\ IF ok
         THEN /\ cardGateOk' = [cardGateOk EXCEPT ![c] = TRUE]
              /\ cardState' = [cardState EXCEPT ![c] = "ready_to_land"]
         ELSE /\ cardGateOk' = [cardGateOk EXCEPT ![c] = FALSE]
              /\ cardState' = [cardState EXCEPT ![c] = "queued"]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, seatHand, cardAuthors, workHolders, cardReviewers, cardReadOk, cardPaths, landRateOpen, retriedAfterDone>>

RetestBaseMoved(c) ==
    /\ c \in Cards
    /\ cardState[c] = "ready_to_land"
    /\ cardState' = [cardState EXCEPT ![c] = "judging"]
    /\ cardGateOk' = [cardGateOk EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, seatHand, cardAuthors, workHolders, cardReviewers, cardReadOk, cardPaths, landRateOpen, retriedAfterDone>>

LandCard(c) ==
    /\ c \in Cards
    /\ IF Fault = "landunreviewed"
         THEN cardState[c] \in {"reading", "judging", "ready_to_land"}
         ELSE cardState[c] = "ready_to_land" /\ cardReadOk[c] /\ cardGateOk[c]
    /\ cardState' = [cardState EXCEPT ![c] = "landed"]
    /\ workHolders' = [workHolders EXCEPT ![c] = {}]
    /\ cardReviewers' = [cardReviewers EXCEPT ![c] = {}]
    /\ seatHand' = [s \in Seats |-> seatHand[s] \ {c}]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, cardAuthors, cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

RetryLandRate ==
    /\ landRateOpen
    /\ ActiveCount > 0 \/ Fault = "postdoneretry"
    /\ IF ActiveCount = 0
         THEN retriedAfterDone' = TRUE
         ELSE UNCHANGED retriedAfterDone
    /\ UNCHANGED <<
        busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, seatHand,
        cardState, cardAuthors, workHolders, cardReviewers,
        cardReadOk, cardGateOk, cardPaths, landRateOpen
       >>

\* The coordinator holds a card (hold_target kind card): its open consumers go back, and only its unhold lifts it.
HoldCard(c) ==
    /\ cardState[c] \notin {"landed", "held"}
    /\ cardState' = [cardState EXCEPT ![c] = "held"]
    /\ cardHoldSet' = [cardHoldSet EXCEPT ![c] = TRUE]
    /\ workHolders' = [workHolders EXCEPT ![c] = {}]
    /\ cardReviewers' = [cardReviewers EXCEPT ![c] = {}]
    /\ seatHand' = [s \in Seats |-> seatHand[s] \ {c}]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, seatSession, cardAuthors, cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

UnholdCard(c) ==
    /\ cardHoldSet[c]
    /\ cardState' = [cardState EXCEPT ![c] = "queued"]
    /\ cardHoldSet' = [cardHoldSet EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, seatSession, seatHand, cardAuthors, workHolders, cardReviewers,
                   cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

\* A seat's write to a card or consumer record outside its verbs (sprint_store_cas_tx without sprint.coordinate).
\* The engine refuses it: a seat moves a card only by closing its own open consumer of it, which is FinishWork,
\* SubmitRead or a release, and never to working, past a hold, or with gate or review results. So under the
\* code it is never enabled. Fault "rawcardwrite" lets it through: the seat sets the card to working and deals it
\* to itself, whatever the card's hold or its own.
SeatRawCardWrite(c, s) ==
    /\ Fault = "rawcardwrite"
    /\ seatRole[s] # "coordinator"
    /\ cardState[c] # "landed"
    /\ cardState' = [cardState EXCEPT ![c] = "working"]
    /\ workHolders' = [workHolders EXCEPT ![c] = @ \cup {s}]
    /\ seatHand' = [seatHand EXCEPT ![s] = @ \cup {c}]
    /\ UNCHANGED <<busGen, seatRole, seatHeld, holdSet, cardHoldSet, seatSession, cardAuthors, cardReviewers,
                   cardReadOk, cardGateOk, cardPaths, landRateOpen, retriedAfterDone>>

Next ==
    \/ RestartBus
    \/ \E s \in Seats : RehookSeat(s)
    \/ \E s \in Seats : \E h \in BOOLEAN : ToggleHoldSeat(s, h)
    \/ \E s \in Seats : UnhookSeat(s) \/ HookSeat(s)
    \/ \E c \in Cards : \E s \in Seats : DealWork(c, s) \/ DealRead(c, s)
    \/ \E c \in Cards : \E s \in Seats : \E p \in {{"in_scope"}, {"in_scope", "outside_paths"}} : FinishWork(c, s, p)
    \/ \E c \in Cards : \E s \in Seats : \E y \in BOOLEAN : SubmitRead(c, s, y)
    \/ \E c \in Cards : \E ok \in BOOLEAN : RunGates(c, ok)
    \/ \E c \in Cards : RetestBaseMoved(c) \/ LandCard(c)
    \/ RetryLandRate
    \/ \E c \in Cards : HoldCard(c) \/ UnholdCard(c)
    \/ \E c \in Cards : \E s \in Seats : SeatRawCardWrite(c, s)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ busGen \in 1..2
    /\ seatRole \in [Seats -> Roles]
    /\ seatHeld \in [Seats -> BOOLEAN]
    /\ holdSet \in [Seats -> BOOLEAN]
    /\ cardHoldSet \in [Cards -> BOOLEAN]
    /\ seatSession \in [Seats -> 0..2]
    /\ seatHand \in [Seats -> SUBSET Cards]
    /\ cardState \in [Cards -> CardStates]
    /\ cardAuthors \in [Cards -> SUBSET Seats]
    /\ workHolders \in [Cards -> SUBSET Seats]
    /\ cardReviewers \in [Cards -> SUBSET Seats]
    /\ cardReadOk \in [Cards -> BOOLEAN]
    /\ cardGateOk \in [Cards -> BOOLEAN]
    /\ cardPaths \in [Cards -> SUBSET Paths]
    /\ landRateOpen \in BOOLEAN
    /\ retriedAfterDone \in BOOLEAN

NoSelfReview ==
    \A c \in Cards : (cardAuthors[c] \cap cardReviewers[c]) = {}

NeverDealToHeld ==
    \A s \in Seats : seatHeld[s] => seatHand[s] = {}

SingleWorkerPerAttempt ==
    \A c \in Cards : Cardinality(workHolders[c]) <= 1

LandedRequiresReadAndGate ==
    \A c \in Cards : cardState[c] = "landed" => (cardReadOk[c] /\ cardGateOk[c])

PathsConfined ==
    \A c \in Cards : (cardState[c] \in {"reading", "judging", "ready_to_land", "landed"}) =>
        ("outside_paths" \notin cardPaths[c])

NoPostDoneLandRateRetry ==
    ~retriedAfterDone

\* A seat's hold is the coordinator's word: it changes only by the hold/unhold verbs (ToggleHoldSeat).
HeldServerOwned ==
    seatHeld = holdSet

\* A card's hold is the coordinator's word too: a held card stays held until its unhold (UnholdCard).
HeldCardStaysHeld ==
    \A c \in Cards : cardHoldSet[c] => cardState[c] = "held"

HeldCoordinatorNeverDealt ==
    (seatRole["coord"] = "coordinator" /\ seatHeld["coord"]) => seatHand["coord"] = {}
=============================================================================
