------------------------------ MODULE AppEdges ------------------------------
(***************************************************************************)
(* nexus engine, layer A12: Work Edges (app/edges/edges.h,                 *)
(* docs/design/nexus-2-layers.md A12, v2-git-domains, v2-git-caches,       *)
(* v2-sec-pq-tls, practice/push-guard).                                    *)
(*                                                                         *)
(* Mode "ok" is the implementation. Eight reversed witnesses:              *)
(*   "crossownercache"  Robot/Patrick AI reads Mas repo or Mas cache       *)
(*   "mergestalehead"   Forge merges PR after head SHA changed or CI red   *)
(*   "pathsescape"      Bench worker marks card PASS with PATHS escape     *)
(*   "classicalforge"   Forge TLS, Git SSH, Bench, or Play allows non-PQ   *)
(*   "unreservedbench"  Bench runs dealt job without ReservePool lease     *)
(*   "bypasspushguard"  Git push lands on protected branch / spoofed email *)
(*   "doubleplayrun"    Plays runner executes the same runId twice         *)
(*   "foreignplay"      A caller cancels or replays another caller's play  *)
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
    "foreignplay"
}
ASSUME ReserveCap = 2

Callers == {"patrick", "glenn"}
Domains == {"robot", "mas"}
RunStates == {"none", "check", "applied", "cancelled"}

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
    playOwner,             \* [PlayIds -> {"none"} \cup Callers]: the caller whose run it is
    auditLen,              \* 0..MaxAudits
    faultCrossOwnerCache,
    faultMergeStaleHead,
    faultPathsEscape,
    faultClassicalCrypto,
    faultUnreservedBench,
    faultBypassPushGuard,
    faultDoublePlayRun,
    faultForeignPlay

vars == <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
          playState, auditLen, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
          faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, playOwner, faultForeignPlay>>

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
    /\ auditLen = 0
    /\ faultCrossOwnerCache = FALSE
    /\ faultMergeStaleHead = FALSE
    /\ faultPathsEscape = FALSE
    /\ faultClassicalCrypto = FALSE
    /\ faultUnreservedBench = FALSE
    /\ faultBypassPushGuard = FALSE
    /\ faultDoublePlayRun = FALSE
    /\ playOwner = [p \in PlayIds |-> "none"]
    /\ faultForeignPlay = FALSE

----------------------------------------------------------------------------
\* Domain-scoped git clone & push guard

GitClone(caller, repoDom, cacheDom, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (CanUseCache(caller, repoDom, cacheDom) \/ Mode = "crossownercache")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultCrossOwnerCache' = (faultCrossOwnerCache \/ ~CanUseCache(caller, repoDom, cacheDom))
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

GitPush(caller, repoDom, guardedIssue, sshPq) ==
    /\ auditLen < MaxAudits
    /\ CanReadRepo(caller, repoDom)
    /\ (~guardedIssue \/ Mode = "bypasspushguard")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultBypassPushGuard' = (faultBypassPushGuard \/ guardedIssue)
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultDoublePlayRun>>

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
    /\ UNCHANGED <<playOwner, faultForeignPlay, resFree, benchReserved, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

ForgeCheckCi(head, green, tlsPq) ==
    /\ prState = "open" /\ head = prHead /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ ciHead' = head
    /\ ciGreen' = green
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, resFree, benchReserved, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

ForgeUpdateHead(newHead) ==
    /\ prState = "open" /\ newHead # prHead
    /\ prHead' = newHead
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult, playState, auditLen,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

ForgeMergePr(expectedHead, tlsPq) ==
    /\ prState = "open" /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ LET fresh == (prHead = expectedHead /\ ciHead = expectedHead /\ ciGreen)
       IN /\ (fresh \/ Mode = "mergestalehead")
          /\ prState' = "merged"
          /\ faultMergeStaleHead' = (faultMergeStaleHead \/ ~fresh)
          /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
          /\ auditLen' = auditLen + 1
          /\ UNCHANGED <<playOwner, faultForeignPlay, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult, playState,
                         faultCrossOwnerCache, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

ForgeReset ==
    /\ prState = "merged"
    /\ prState' = "none" /\ prHead' = 0 /\ ciHead' = 0 /\ ciGreen' = FALSE
    /\ UNCHANGED <<playOwner, faultForeignPlay, resFree, benchReserved, benchActive, benchResult, playState, auditLen,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

----------------------------------------------------------------------------
\* Headless bench worker: ReservePool + wall + PATHS confinement

BenchAcquire(slots) ==
    /\ slots \in 1..ReserveCap /\ resFree >= slots /\ auditLen < MaxAudits
    /\ resFree' = resFree - slots
    /\ benchReserved' = benchReserved + slots
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, ciHead, ciGreen, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

BenchRelease ==
    /\ ~benchActive /\ benchReserved > 0 /\ auditLen < MaxAudits
    /\ resFree' = resFree + benchReserved
    /\ benchReserved' = 0
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, ciHead, ciGreen, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

BenchStart(tlsPq) ==
    /\ ~benchActive /\ auditLen < MaxAudits
    /\ (benchReserved > 0 \/ Mode = "unreservedbench")
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ benchActive' = TRUE
    /\ benchResult' = "none"
    /\ faultUnreservedBench' = (faultUnreservedBench \/ benchReserved = 0)
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, ciHead, ciGreen, resFree, benchReserved, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultBypassPushGuard, faultDoublePlayRun>>

BenchFinish(pathsOk) ==
    /\ benchActive /\ auditLen < MaxAudits
    /\ benchActive' = FALSE
    /\ LET verdict == IF pathsOk THEN "PASS" ELSE IF Mode = "pathsescape" THEN "PASS" ELSE "FAIL"
       IN /\ benchResult' = verdict
          /\ faultPathsEscape' = (faultPathsEscape \/ (~pathsOk /\ verdict = "PASS"))
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, faultForeignPlay, prState, prHead, ciHead, ciGreen, resFree, benchReserved, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

----------------------------------------------------------------------------
\* Pinned plays runner (idempotent runId, --check, cancel, PQ SSH)

PlayRun(c, id, isCheck, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    \* A run_id already used is replayed only to the caller who ran it: to anyone else it is refused.
    /\ (playState[id] = "none" \/ Mode = "doubleplayrun" \/ Mode = "foreignplay")
    /\ faultDoublePlayRun' = (faultDoublePlayRun \/ (playState[id] # "none" /\ Mode # "foreignplay"))
    /\ faultForeignPlay' = (faultForeignPlay \/ (playState[id] # "none" /\ playOwner[id] # c))
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ playState' = [playState EXCEPT ![id] = IF isCheck THEN "check" ELSE "applied"]
    /\ playOwner' = IF playState[id] = "none" THEN [playOwner EXCEPT ![id] = c] ELSE playOwner
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard>>

PlayCancel(c, id) ==
    /\ playState[id] \in {"check", "applied"} /\ auditLen < MaxAudits
    \* Only the caller whose run it is cancels it.
    /\ (playOwner[id] = c \/ Mode = "foreignplay")
    /\ faultForeignPlay' = (faultForeignPlay \/ playOwner[id] # c)
    /\ playState' = [playState EXCEPT ![id] = "cancelled"]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<playOwner, prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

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
    \/ \E c \in Callers, id \in PlayIds, ck \in BOOLEAN, pq \in BOOLEAN : PlayRun(c, id, ck, pq)
    \/ \E c \in Callers, id \in PlayIds : PlayCancel(c, id)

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
    /\ auditLen \in 0..MaxAudits

NoCrossOwnerCache == ~faultCrossOwnerCache
NoMergeStaleHead == ~faultMergeStaleHead
NoPathsEscapePass == ~faultPathsEscape
AllCryptoPostQuantum == ~faultClassicalCrypto
BenchRequiresReserve == ~faultUnreservedBench
PushGuardEnforced == ~faultBypassPushGuard
NoDoublePlayRun == ~faultDoublePlayRun
NoForeignPlay == ~faultForeignPlay
=============================================================================
