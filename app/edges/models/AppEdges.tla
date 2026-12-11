------------------------------ MODULE AppEdges ------------------------------
(***************************************************************************)
(* nexus engine, layer A12: Work Edges (app/edges/edges.h,                 *)
(* docs/design/nexus-2-layers.md A12, v2-git-domains, v2-git-caches,       *)
(* v2-sec-pq-tls, practice/push-guard).                                    *)
(*                                                                         *)
(* Mode "ok" is the implementation. Seven reversed witnesses:              *)
(*   "crossownercache"  Robot/Patrick AI reads Mas repo or Mas cache       *)
(*   "mergestalehead"   Forge merges PR after head SHA changed or CI red   *)
(*   "pathsescape"      Bench worker marks card PASS with PATHS escape     *)
(*   "classicalforge"   Forge TLS, Git SSH, Bench, or Play allows non-PQ   *)
(*   "unreservedbench"  Bench runs dealt job without ReservePool lease     *)
(*   "bypasspushguard"  Git push lands on protected branch / spoofed email *)
(*   "doubleplayrun"    Plays runner executes the same runId twice         *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Heads, ReserveCap, PlayIds, Mode, MaxAudits

ASSUME Mode \in {
    "ok",
    "crossownercache",
    "mergestalehead",
    "pathsescape",
    "classicalforge",
    "unreservedbench",
    "bypasspushguard",
    "doubleplayrun",
    "saveafterplay"
}
ASSUME ReserveCap = 2

Callers == {"patrick", "glenn"}
Domains == {"robot", "mas"}
RunStates == {"none", "running", "check", "applied", "cancelled", "interrupted"}

VARIABLES
    prState,               \* "none", "open", "merged"
    prHead,                \* 0 or Head in Heads
    ciHead,                \* 0 or Head in Heads
    ciGreen,               \* BOOLEAN
    resFree,               \* 0..ReserveCap
    benchReserved,         \* 0..ReserveCap
    benchActive,           \* BOOLEAN
    benchResult,           \* "none", "PASS", "FAIL"
    playState,             \* [PlayIds -> RunStates]
    playOwner,             \* [PlayIds -> {"none"} \cup Callers]
    playPersisted,         \* [PlayIds -> BOOLEAN]
    auditLen,              \* 0..MaxAudits
    faultCrossOwnerCache,
    faultMergeStaleHead,
    faultPathsEscape,
    faultClassicalCrypto,
    faultUnreservedBench,
    faultBypassPushGuard,
    faultDoublePlayRun,
    faultSaveAfterPlay

vars == <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
          playState, playOwner, playPersisted, auditLen, faultCrossOwnerCache, faultMergeStaleHead,
          faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard,
          faultDoublePlayRun, faultSaveAfterPlay>>

CanReadRepo(c, d) == d = "robot" \/ (c = "glenn" /\ d = "mas")
CanUseCache(c, d, m) == m = d /\ CanReadRepo(c, d)

Init ==
    /\ prState = "none"
    /\ prHead = 0
    /\ ciHead = 0
    /\ ciGreen = FALSE
    /\ resFree = ReserveCap
    /\ benchReserved = 0
    /\ benchActive = FALSE
    /\ benchResult = "none"
    /\ playState = [p \in PlayIds |-> "none"]
    /\ playOwner = [p \in PlayIds |-> "none"]
    /\ playPersisted = [p \in PlayIds |-> FALSE]
    /\ auditLen = 0
    /\ faultCrossOwnerCache = FALSE
    /\ faultMergeStaleHead = FALSE
    /\ faultPathsEscape = FALSE
    /\ faultClassicalCrypto = FALSE
    /\ faultUnreservedBench = FALSE
    /\ faultBypassPushGuard = FALSE
    /\ faultDoublePlayRun = FALSE
    /\ faultSaveAfterPlay = FALSE

----------------------------------------------------------------------------
\* Domain-scoped git clone & push guard

GitClone(caller, repoDom, cacheDom, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (CanUseCache(caller, repoDom, cacheDom) \/ Mode = "crossownercache")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultCrossOwnerCache' = (faultCrossOwnerCache \/ ~CanUseCache(caller, repoDom, cacheDom))
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

GitPush(caller, repoDom, guardedIssue, sshPq) ==
    /\ auditLen < MaxAudits
    /\ CanReadRepo(caller, repoDom)
    /\ (~guardedIssue \/ Mode = "bypasspushguard")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultBypassPushGuard' = (faultBypassPushGuard \/ guardedIssue)
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

----------------------------------------------------------------------------
\* Native PQ Forge PR & Merge gate

ForgeCreatePr(head, tlsPq) ==
    /\ prState = "none" /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ prState' = "open"
    /\ prHead' = head
    /\ ciHead' = 0
    /\ ciGreen' = FALSE
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<resFree, benchReserved, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

ForgeCheckCi(head, green, tlsPq) ==
    /\ prState = "open" /\ head = prHead /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ ciHead' = head
    /\ ciGreen' = green
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, resFree, benchReserved, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

ForgeUpdateHead(newHead) ==
    /\ prState = "open" /\ newHead # prHead
    /\ prHead' = newHead
    /\ UNCHANGED <<prState, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult, playState, auditLen,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

ForgeMergePr(expectedHead, tlsPq) ==
    /\ prState = "open" /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ LET fresh == (prHead = expectedHead /\ ciHead = expectedHead /\ ciGreen)
       IN /\ (fresh \/ Mode = "mergestalehead")
          /\ prState' = "merged"
          /\ faultMergeStaleHead' = (faultMergeStaleHead \/ ~fresh)
          /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
          /\ auditLen' = auditLen + 1
          /\ UNCHANGED <<prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult, playState,
                         faultCrossOwnerCache, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

ForgeReset ==
    /\ prState = "merged"
    /\ prState' = "none" /\ prHead' = 0 /\ ciHead' = 0 /\ ciGreen' = FALSE
    /\ UNCHANGED <<resFree, benchReserved, benchActive, benchResult, playState, auditLen,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

----------------------------------------------------------------------------
\* Headless bench worker: ReservePool + wall + PATHS confinement

BenchAcquire(slots) ==
    /\ slots \in 1..ReserveCap /\ resFree >= slots /\ auditLen < MaxAudits
    /\ resFree' = resFree - slots
    /\ benchReserved' = benchReserved + slots
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

BenchRelease ==
    /\ ~benchActive /\ benchReserved > 0 /\ auditLen < MaxAudits
    /\ resFree' = resFree + benchReserved
    /\ benchReserved' = 0
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

BenchStart(tlsPq) ==
    /\ ~benchActive /\ auditLen < MaxAudits
    /\ (benchReserved > 0 \/ Mode = "unreservedbench")
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ benchActive' = TRUE
    /\ benchResult' = "none"
    /\ faultUnreservedBench' = (faultUnreservedBench \/ benchReserved = 0)
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

BenchFinish(pathsOk) ==
    /\ benchActive /\ auditLen < MaxAudits
    /\ benchActive' = FALSE
    /\ LET verdict == IF pathsOk THEN "PASS" ELSE IF Mode = "pathsescape" THEN "PASS" ELSE "FAIL"
       IN /\ benchResult' = verdict
          /\ faultPathsEscape' = (faultPathsEscape \/ (~pathsOk /\ verdict = "PASS"))
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

----------------------------------------------------------------------------
\* Pinned plays runner (idempotent runId, --check, cancel, PQ SSH)

PlayRun(id, isCheck, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ (playState[id] = "none" \/ Mode = "doubleplayrun")
    /\ faultDoublePlayRun' = (faultDoublePlayRun \/ playState[id] # "none")
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ playState' = [playState EXCEPT ![id] = IF isCheck THEN "check" ELSE "applied"]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, playOwner, playPersisted, faultSaveAfterPlay>>

PlayCancel(id) ==
    /\ playState[id] \in {"check", "applied"} /\ auditLen < MaxAudits
    /\ playState' = [playState EXCEPT ![id] = "cancelled"]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, playPersisted, faultSaveAfterPlay>>

PlayStart(id, owner, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ (playState[id] = "none" \/ Mode = "doubleplayrun")
    /\ faultDoublePlayRun' = (faultDoublePlayRun \/ playState[id] # "none")
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ playState' = [playState EXCEPT ![id] = "running"]
    /\ playOwner' = [playOwner EXCEPT ![id] = owner]
    /\ playPersisted' = [playPersisted EXCEPT ![id] = (Mode # "saveafterplay")]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench,
                   faultBypassPushGuard, faultSaveAfterPlay>>

PlayFinish(id, isCheck) ==
    /\ playState[id] = "running" /\ auditLen < MaxAudits
    /\ playState' = [playState EXCEPT ![id] = IF isCheck THEN "check" ELSE "applied"]
    /\ playPersisted' = [playPersisted EXCEPT ![id] = TRUE]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playOwner, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
                   faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard,
                   faultDoublePlayRun, faultSaveAfterPlay>>

PlayCrashRestart ==
    /\ (\E p \in PlayIds : playState[p] = "running")
    /\ auditLen < MaxAudits
    /\ playState' = [p \in PlayIds |->
            IF playState[p] = "running"
            THEN IF playPersisted[p] THEN "interrupted" ELSE "none"
            ELSE playState[p]]
    /\ playOwner' = [p \in PlayIds |->
            IF playState[p] = "running" /\ ~playPersisted[p] THEN "none" ELSE playOwner[p]]
    /\ faultSaveAfterPlay' = (faultSaveAfterPlay \/ (\E p \in PlayIds : playState[p] = "running" /\ ~playPersisted[p]))
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playPersisted, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
                   faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

PlayCancelBy(id, caller) ==
    /\ playState[id] \in {"running", "check", "applied"} /\ auditLen < MaxAudits
    /\ (caller = "glenn" \/ playOwner[id] = caller)
    /\ playState' = [playState EXCEPT ![id] = "cancelled"]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playOwner, playPersisted, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
                   faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard,
                   faultDoublePlayRun, faultSaveAfterPlay>>

Next ==
    \/ \E c \in Callers, r \in Domains, m \in Domains, pq \in BOOLEAN : GitClone(c, r, m, pq)
    \/ \E c \in Callers, r \in Domains, g \in BOOLEAN, pq \in BOOLEAN : GitPush(c, r, g, pq)
    \/ \E h \in Heads, pq \in BOOLEAN : ForgeCreatePr(h, pq)
    \/ \E h \in Heads, gr \in BOOLEAN, pq \in BOOLEAN : ForgeCheckCi(h, gr, pq)
    \/ \E h \in Heads : ForgeUpdateHead(h) \/ ForgeMergePr(h, TRUE) \/ ForgeMergePr(h, FALSE)
    \/ ForgeReset
    \/ \E s \in 1..ReserveCap : BenchAcquire(s)
    \/ BenchRelease
    \/ \E pq \in BOOLEAN : BenchStart(pq)
    \/ \E ok \in BOOLEAN : BenchFinish(ok)
    \/ \E id \in PlayIds, ck \in BOOLEAN, pq \in BOOLEAN : PlayRun(id, ck, pq)
    \/ \E id \in PlayIds : PlayCancel(id)
    \/ \E id \in PlayIds, o \in Callers, pq \in BOOLEAN : PlayStart(id, o, pq)
    \/ \E id \in PlayIds, ck \in BOOLEAN : PlayFinish(id, ck)
    \/ PlayCrashRestart
    \/ \E id \in PlayIds, c \in Callers : PlayCancelBy(id, c)

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Safety invariants

TypeOK ==
    /\ prState \in {"none", "open", "merged"}
    /\ prHead \in {0} \cup Heads /\ ciHead \in {0} \cup Heads /\ ciGreen \in BOOLEAN
    /\ resFree \in 0..ReserveCap /\ benchReserved \in 0..ReserveCap
    /\ resFree + benchReserved = ReserveCap
    /\ benchActive \in BOOLEAN /\ benchResult \in {"none", "PASS", "FAIL"}
    /\ playState \in [PlayIds -> RunStates]
    /\ playOwner \in [PlayIds -> {"none"} \cup Callers]
    /\ playPersisted \in [PlayIds -> BOOLEAN]
    /\ auditLen \in 0..MaxAudits

NoCrossOwnerCache == ~faultCrossOwnerCache
NoMergeStaleHead == ~faultMergeStaleHead
NoPathsEscapePass == ~faultPathsEscape
AllCryptoPostQuantum == ~faultClassicalCrypto
BenchRequiresReserve == ~faultUnreservedBench
PushGuardEnforced == ~faultBypassPushGuard
NoDoublePlayRun == ~faultDoublePlayRun
PlaySavedBeforeSpawn == ~faultSaveAfterPlay
=============================================================================
