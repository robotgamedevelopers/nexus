---------------------------- MODULE LiveSwap ----------------------------
(***************************************************************************)
(* The live-swap caller (core/supervisor/live_swap.h) paired with the real *)
(* Supervisor state it observes and drives: phase, last_good, candidate,   *)
(* shun set, rollback_pending, rescue, restart mid-swap, and LiveSwap's    *)
(* own open / outcome / lkg / candidate fields.                            *)
(*                                                                         *)
(* Modes:                                                                  *)
(*   "caller"       - real implementation                                  *)
(*   "earlypromote" - promotes during probation before hold (NoEarlyPromote*)
(*   "shunabort"    - operator abort shuns candidate (OnlyCrashedShunned)  *)
(*   "noopabort"    - LiveSwap::abort skips rollback (AbortAdvances)       *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Builds, First, Mode
ASSUME First \in Builds
ASSUME Mode \in {"caller", "earlypromote", "shunabort", "noopabort"}

None == 0

VARIABLES
    phase,      \* Supervisor Phase: running, checking, ready_to_switch, probation,
                \*   rollback_pending, restarting_last_good, rescue
    lastGood,   \* Supervisor snapshot().last_good (in Builds \cup {None})
    supCand,    \* Supervisor snapshot().candidate (in Builds \cup {None})
    shun,       \* Supervisor record().shun build ids (subset of Builds)
    crashed,    \* Ghost: builds that actually crashed (never operator-aborted)
    lgAlive,    \* Whether last_good pair is alive
    probHeld,   \* Whether probation was held at least one step before promotion
    open,       \* LiveSwap::in_progress()
    outcome,    \* LiveSwap::outcome(): idle, in_progress, promoted, rolled_back, rescue, refused
    lkg,        \* LiveSwap::last_known_good()
    candidate,  \* LiveSwap::candidate()
    abortShun,  \* TRUE if rollback_pending came from crash (must shun), FALSE if operator abort
    abortStuck  \* Ghost (noopabort mode only): abort ran as a no-op

vars == <<phase, lastGood, supCand, shun, crashed, lgAlive, probHeld,
          open, outcome, lkg, candidate, abortShun, abortStuck>>

Init ==
    /\ phase = "running"
    /\ lastGood = First
    /\ supCand = None
    /\ shun = {}
    /\ crashed = {}
    /\ lgAlive = TRUE
    /\ probHeld = FALSE
    /\ open = FALSE
    /\ outcome = "idle"
    /\ lkg = None
    /\ candidate = None
    /\ abortShun = FALSE
    /\ abortStuck = FALSE

ObserveNext(p, lg) ==
    IF ~open THEN /\ open' = open /\ outcome' = outcome
    ELSE IF p = "rescue" THEN /\ open' = FALSE /\ outcome' = "rescue"
    ELSE IF p = "running" /\ candidate # None /\ lg = candidate THEN /\ open' = FALSE /\ outcome' = "promoted"
    ELSE IF p = "running" /\ lg = lkg THEN /\ open' = FALSE /\ outcome' = "rolled_back"
    ELSE /\ open' = TRUE /\ outcome' = "in_progress"

BeginOk(b) ==
    /\ ~open
    /\ phase \in {"running", "rescue"}
    /\ b \in Builds
    /\ b # lastGood
    /\ b \notin shun
    /\ phase' = "checking"
    /\ supCand' = b
    /\ probHeld' = FALSE
    /\ open' = TRUE
    /\ outcome' = "in_progress"
    /\ lkg' = lastGood
    /\ candidate' = b
    /\ abortShun' = FALSE
    /\ UNCHANGED <<lastGood, shun, crashed, lgAlive, abortStuck>>

BeginRefused(b) ==
    /\ ~open
    /\ b \in Builds \cup {None}
    /\ (b = None \/ b = lastGood \/ b \in shun \/ phase \notin {"running", "rescue"})
    /\ open' = FALSE
    /\ outcome' = "refused"
    /\ lkg' = lastGood
    /\ candidate' = None
    /\ UNCHANGED <<phase, lastGood, supCand, shun, crashed, lgAlive, probHeld, abortShun, abortStuck>>

BeginBusy(b) ==
    /\ open
    /\ b \in Builds
    /\ UNCHANGED vars

CheckPass ==
    /\ phase = "checking"
    /\ phase' = "ready_to_switch"
    /\ UNCHANGED <<lastGood, supCand, shun, crashed, lgAlive, probHeld,
                   open, outcome, lkg, candidate, abortShun, abortStuck>>

FrameSwitch ==
    /\ phase = "ready_to_switch"
    /\ phase' = "probation"
    /\ probHeld' = FALSE
    /\ UNCHANGED <<lastGood, supCand, shun, crashed, lgAlive,
                   open, outcome, lkg, candidate, abortShun, abortStuck>>

ProbationHold ==
    /\ phase = "probation"
    /\ probHeld' = TRUE
    /\ UNCHANGED <<phase, lastGood, supCand, shun, crashed, lgAlive,
                   open, outcome, lkg, candidate, abortShun, abortStuck>>

Promote ==
    /\ phase = "probation"
    /\ probHeld = TRUE
    /\ phase' = "running"
    /\ lastGood' = supCand
    /\ supCand' = None
    /\ lgAlive' = TRUE
    /\ ObserveNext("running", supCand)
    /\ UNCHANGED <<shun, crashed, probHeld, lkg, candidate, abortShun, abortStuck>>

\* Supervisor promotes directly via sup.step() before LiveSwap::observe runs (stale view).
SupPromoteUnobserved ==
    /\ phase = "probation"
    /\ probHeld = TRUE
    /\ open = TRUE
    /\ phase' = "running"
    /\ lastGood' = supCand
    /\ supCand' = None
    /\ lgAlive' = TRUE
    /\ UNCHANGED <<shun, crashed, probHeld, open, outcome, lkg, candidate, abortShun, abortStuck>>

\* LiveSwap::abort refreshes via observe(sup) first, sees promotion, refuses without rolling back.
AbortStale ==
    /\ open = TRUE
    /\ phase = "running"
    /\ candidate # None
    /\ lastGood = candidate
    /\ open' = FALSE
    /\ outcome' = "promoted"
    /\ UNCHANGED <<phase, lastGood, supCand, shun, crashed, lgAlive, probHeld, lkg, candidate, abortShun, abortStuck>>

EarlyPromote ==
    /\ Mode = "earlypromote"
    /\ phase = "probation"
    /\ probHeld = FALSE
    /\ phase' = "running"
    /\ lastGood' = supCand
    /\ supCand' = None
    /\ lgAlive' = TRUE
    /\ ObserveNext("running", supCand)
    /\ UNCHANGED <<shun, crashed, probHeld, lkg, candidate, abortShun, abortStuck>>

CandCrashCheck ==
    /\ phase \in {"checking", "ready_to_switch"}
    /\ supCand # None
    /\ shun' = shun \cup {supCand}
    /\ crashed' = crashed \cup {supCand}
    /\ supCand' = None
    /\ probHeld' = FALSE
    /\ IF lgAlive
       THEN /\ phase' = "running"
            /\ ObserveNext("running", lastGood)
       ELSE /\ phase' = "rescue"
            /\ ObserveNext("rescue", lastGood)
    /\ UNCHANGED <<lastGood, lgAlive, lkg, candidate, abortShun, abortStuck>>

CandCrashProbation ==
    /\ phase = "probation"
    /\ supCand # None
    /\ phase' = "rollback_pending"
    /\ crashed' = crashed \cup {supCand}
    /\ abortShun' = TRUE
    /\ probHeld' = FALSE
    /\ UNCHANGED <<lastGood, supCand, shun, lgAlive, open, outcome, lkg, candidate, abortStuck>>

LgIdleCrash ==
    /\ phase \in {"checking", "ready_to_switch", "probation"}
    /\ lgAlive = TRUE
    /\ lgAlive' = FALSE
    /\ UNCHANGED <<phase, lastGood, supCand, shun, crashed, probHeld,
                   open, outcome, lkg, candidate, abortShun, abortStuck>>

Abort ==
    /\ open = TRUE
    /\ phase \in {"checking", "ready_to_switch", "probation"}
    /\ IF Mode = "noopabort"
       THEN /\ abortStuck' = TRUE
            /\ UNCHANGED <<phase, lastGood, supCand, shun, crashed, lgAlive, probHeld,
                           open, outcome, lkg, candidate, abortShun>>
       ELSE IF phase = "probation"
       THEN /\ phase' = "rollback_pending"
            /\ abortShun' = (Mode = "shunabort")
            /\ probHeld' = FALSE
            /\ UNCHANGED <<lastGood, supCand, shun, crashed, lgAlive, open, outcome, lkg, candidate, abortStuck>>
       ELSE /\ supCand' = None
            /\ probHeld' = FALSE
            /\ shun' = IF Mode = "shunabort" THEN shun \cup {supCand} ELSE shun
            /\ IF lgAlive
               THEN /\ phase' = "running"
                    /\ ObserveNext("running", lastGood)
               ELSE /\ phase' = "rescue"
                    /\ ObserveNext("rescue", lastGood)
            /\ UNCHANGED <<lastGood, crashed, lgAlive, lkg, candidate, abortShun, abortStuck>>

FrameRollback ==
    /\ phase = "rollback_pending"
    /\ supCand # None
    /\ lgAlive = TRUE
    /\ shun' = IF abortShun THEN shun \cup {supCand} ELSE shun
    /\ supCand' = None
    /\ abortShun' = FALSE
    /\ probHeld' = FALSE
    /\ phase' = "running"
    /\ ObserveNext("running", lastGood)
    /\ UNCHANGED <<lastGood, crashed, lgAlive, lkg, candidate, abortStuck>>

FrameRollbackRestart ==
    /\ phase = "rollback_pending"
    /\ supCand # None
    /\ lgAlive = FALSE
    /\ lastGood # None
    /\ shun' = IF abortShun THEN shun \cup {supCand} ELSE shun
    /\ supCand' = None
    /\ abortShun' = FALSE
    /\ probHeld' = FALSE
    /\ phase' = "restarting_last_good"
    /\ lgAlive' = TRUE
    /\ ObserveNext("restarting_last_good", lastGood)
    /\ UNCHANGED <<lastGood, crashed, lkg, candidate, abortStuck>>

FrameRollbackRescue ==
    /\ phase = "rollback_pending"
    /\ supCand # None
    /\ lgAlive = FALSE
    /\ shun' = IF abortShun THEN shun \cup {supCand} ELSE shun
    /\ supCand' = None
    /\ abortShun' = FALSE
    /\ probHeld' = FALSE
    /\ phase' = "rescue"
    /\ ObserveNext("rescue", lastGood)
    /\ UNCHANGED <<lastGood, crashed, lgAlive, lkg, candidate, abortStuck>>

RestartLgSucceed ==
    /\ phase = "restarting_last_good"
    /\ phase' = "running"
    /\ lgAlive' = TRUE
    /\ ObserveNext("running", lastGood)
    /\ UNCHANGED <<lastGood, supCand, shun, crashed, probHeld, lkg, candidate, abortShun, abortStuck>>

RestartLgFail ==
    /\ phase = "restarting_last_good"
    /\ phase' = "rescue"
    /\ lgAlive' = FALSE
    /\ shun' = IF lastGood # None THEN shun \cup {lastGood} ELSE shun
    /\ crashed' = IF lastGood # None THEN crashed \cup {lastGood} ELSE crashed
    /\ lastGood' = None
    /\ ObserveNext("rescue", None)
    /\ UNCHANGED <<supCand, probHeld, lkg, candidate, abortShun, abortStuck>>

\* Process restart / power loss mid-swap: probation is cleared without shunning,
\* supervisor restarts last_good (or rescue), and LiveSwap is freshly constructed.
RestartMidSwap ==
    /\ phase \in {"checking", "ready_to_switch", "probation", "rollback_pending"}
    /\ phase' = IF lastGood # None THEN "restarting_last_good" ELSE "rescue"
    /\ supCand' = None
    /\ lgAlive' = (lastGood # None)
    /\ probHeld' = FALSE
    /\ open' = FALSE
    /\ outcome' = "idle"
    /\ lkg' = None
    /\ candidate' = None
    /\ abortShun' = FALSE
    /\ UNCHANGED <<lastGood, shun, crashed, abortStuck>>

Next ==
    \/ \E b \in Builds : BeginOk(b) \/ BeginBusy(b)
    \/ \E b \in Builds \cup {None} : BeginRefused(b)
    \/ CheckPass
    \/ FrameSwitch
    \/ ProbationHold
    \/ Promote
    \/ SupPromoteUnobserved
    \/ AbortStale
    \/ EarlyPromote
    \/ CandCrashCheck
    \/ CandCrashProbation
    \/ LgIdleCrash
    \/ Abort
    \/ FrameRollback
    \/ FrameRollbackRestart
    \/ FrameRollbackRescue
    \/ RestartLgSucceed
    \/ RestartLgFail
    \/ RestartMidSwap

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"running", "checking", "ready_to_switch", "probation",
                  "rollback_pending", "restarting_last_good", "rescue"}
    /\ lastGood \in Builds \cup {None}
    /\ supCand \in Builds \cup {None}
    /\ shun \subseteq Builds
    /\ crashed \subseteq Builds
    /\ lgAlive \in BOOLEAN
    /\ probHeld \in BOOLEAN
    /\ open \in BOOLEAN
    /\ outcome \in {"idle", "in_progress", "promoted", "rolled_back", "rescue", "refused"}
    /\ lkg \in Builds \cup {None}
    /\ candidate \in Builds \cup {None}
    /\ abortShun \in BOOLEAN
    /\ abortStuck \in BOOLEAN

NoEarlyPromote == (outcome = "promoted") => probHeld
OnlyCrashedShunned == shun \subseteq crashed
PromotedIsLastGood == (outcome = "promoted") => (lastGood = candidate /\ ~open)
RolledBackIsLkg == (outcome = "rolled_back") => (lastGood = lkg /\ ~open)
RescueNotOpen == (outcome = "rescue") => ~open
OpenMatchesInProgress == open <=> (outcome = "in_progress")
LastGoodNeverShunned == lastGood \notin shun
AbortAdvances == ~abortStuck

=============================================================================
