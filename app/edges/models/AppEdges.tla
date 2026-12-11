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
(*   "unauditedaction"  A guarded action runs while its record is refused  *)
(*                                                                         *)
(* Audited edges fail closed (app/edges/audit_gate.h): the audit sink may  *)
(* fail (AuditFails) and come back (AuditRecovers). A guarded action (git  *)
(* clone and push, forge create and merge, a bench deal's command) writes  *)
(* its intent record first and happens only if that record was written,   *)
(* so GuardedActionsAudited: no more guarded actions than their records.   *)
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
    "unauditedaction"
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
    auditLen,              \* 0..MaxAudits
    faultCrossOwnerCache,
    faultMergeStaleHead,
    faultPathsEscape,
    faultClassicalCrypto,
    faultUnreservedBench,
    faultBypassPushGuard,
    faultDoublePlayRun,
    auditUp,               \* BOOLEAN: the audit sink takes records
    guardActs,             \* guarded actions that happened
    guardAudits            \* intent records written for them

auditVars == <<auditUp, guardActs, guardAudits>>

vars == <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
          playState, auditLen, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
          faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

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
    /\ auditUp = TRUE
    /\ guardActs = 0
    /\ guardAudits = 0

----------------------------------------------------------------------------
\* The audit sink and the guard on every guarded action

AuditFails ==
    /\ auditUp
    /\ auditUp' = FALSE
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, auditLen, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
                   faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun,
                   guardActs, guardAudits>>

AuditRecovers ==
    /\ ~auditUp
    /\ auditUp' = TRUE
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, auditLen, faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape,
                   faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun,
                   guardActs, guardAudits>>

\* A guarded action's intent record: the action is enabled only when the record can be written (or, in the witness,
\* happens anyway); auditLen counts only the records written.
Guarded ==
    /\ guardActs < MaxAudits
    /\ (auditUp \/ Mode = "unauditedaction")
    /\ auditLen' = auditLen + (IF auditUp THEN 1 ELSE 0)
    /\ guardActs' = guardActs + 1
    /\ guardAudits' = guardAudits + (IF auditUp THEN 1 ELSE 0)
    /\ UNCHANGED auditUp

----------------------------------------------------------------------------
\* Domain-scoped git clone & push guard

GitClone(caller, repoDom, cacheDom, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (CanUseCache(caller, repoDom, cacheDom) \/ Mode = "crossownercache")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultCrossOwnerCache' = (faultCrossOwnerCache \/ ~CanUseCache(caller, repoDom, cacheDom))
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ Guarded
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

\* A network fetch into a scratch git dir (GitEngine::fetch): guarded like a clone, with the same domain and PQ-SSH
\* checks; it changes nothing this model tracks besides the audit log.
GitFetch(caller, repoDom, sshPq) ==
    /\ auditLen < MaxAudits
    /\ (CanReadRepo(caller, repoDom) \/ Mode = "crossownercache")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultCrossOwnerCache' = (faultCrossOwnerCache \/ ~CanReadRepo(caller, repoDom))
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ Guarded
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   playState, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

GitPush(caller, repoDom, guardedIssue, sshPq) ==
    /\ auditLen < MaxAudits
    /\ CanReadRepo(caller, repoDom)
    /\ (~guardedIssue \/ Mode = "bypasspushguard")
    /\ (sshPq = TRUE \/ Mode = "classicalforge")
    /\ faultBypassPushGuard' = (faultBypassPushGuard \/ guardedIssue)
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~sshPq)
    /\ Guarded
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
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
    /\ Guarded
    /\ UNCHANGED <<resFree, benchReserved, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

ForgeCheckCi(head, green, tlsPq) ==
    /\ prState = "open" /\ head = prHead /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ ciHead' = head
    /\ ciGreen' = green
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, resFree, benchReserved, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

ForgeUpdateHead(newHead) ==
    /\ prState = "open" /\ newHead # prHead
    /\ prHead' = newHead
    /\ UNCHANGED <<prState, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult, playState, auditLen,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

ForgeMergePr(expectedHead, tlsPq) ==
    /\ prState = "open" /\ auditLen < MaxAudits
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ LET fresh == (prHead = expectedHead /\ ciHead = expectedHead /\ ciGreen)
       IN /\ (fresh \/ Mode = "mergestalehead")
          /\ prState' = "merged"
          /\ faultMergeStaleHead' = (faultMergeStaleHead \/ ~fresh)
          /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
          /\ Guarded
          /\ UNCHANGED <<prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult, playState,
                         faultCrossOwnerCache, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun>>

ForgeReset ==
    /\ prState = "merged"
    /\ prState' = "none" /\ prHead' = 0 /\ ciHead' = 0 /\ ciGreen' = FALSE
    /\ UNCHANGED <<resFree, benchReserved, benchActive, benchResult, playState, auditLen,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

----------------------------------------------------------------------------
\* Headless bench worker: ReservePool + wall + PATHS confinement

BenchAcquire(slots) ==
    /\ slots \in 1..ReserveCap /\ resFree >= slots /\ auditLen < MaxAudits
    /\ resFree' = resFree - slots
    /\ benchReserved' = benchReserved + slots
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

BenchRelease ==
    /\ ~benchActive /\ benchReserved > 0 /\ auditLen < MaxAudits
    /\ resFree' = resFree + benchReserved
    /\ benchReserved' = 0
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, benchActive, benchResult, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

BenchStart(tlsPq) ==
    /\ ~benchActive /\ auditLen < MaxAudits
    /\ (benchReserved > 0 \/ Mode = "unreservedbench")
    /\ (tlsPq = TRUE \/ Mode = "classicalforge")
    /\ benchActive' = TRUE
    /\ benchResult' = "none"
    /\ faultUnreservedBench' = (faultUnreservedBench \/ benchReserved = 0)
    /\ faultClassicalCrypto' = (faultClassicalCrypto \/ ~tlsPq)
    /\ Guarded
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultBypassPushGuard, faultDoublePlayRun>>

BenchFinish(pathsOk) ==
    /\ benchActive /\ auditLen < MaxAudits
    /\ benchActive' = FALSE
    /\ LET verdict == IF pathsOk THEN "PASS" ELSE IF Mode = "pathsescape" THEN "PASS" ELSE "FAIL"
       IN /\ benchResult' = verdict
          /\ faultPathsEscape' = (faultPathsEscape \/ (~pathsOk /\ verdict = "PASS"))
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, playState,
                   faultCrossOwnerCache, faultMergeStaleHead, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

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
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultUnreservedBench, faultBypassPushGuard, auditVars>>

PlayCancel(id) ==
    /\ playState[id] \in {"check", "applied"} /\ auditLen < MaxAudits
    /\ playState' = [playState EXCEPT ![id] = "cancelled"]
    /\ auditLen' = auditLen + 1
    /\ UNCHANGED <<prState, prHead, ciHead, ciGreen, resFree, benchReserved, benchActive, benchResult,
                   faultCrossOwnerCache, faultMergeStaleHead, faultPathsEscape, faultClassicalCrypto, faultUnreservedBench, faultBypassPushGuard, faultDoublePlayRun, auditVars>>

Next ==
    \/ \E c \in Callers, r \in Domains, m \in Domains, pq \in BOOLEAN : GitClone(c, r, m, pq)
    \/ \E c \in Callers, r \in Domains, pq \in BOOLEAN : GitFetch(c, r, pq)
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
    \/ AuditFails
    \/ AuditRecovers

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
    /\ auditLen \in 0..MaxAudits
    /\ auditUp \in BOOLEAN /\ guardActs \in 0..MaxAudits /\ guardAudits \in 0..MaxAudits

NoCrossOwnerCache == ~faultCrossOwnerCache
NoMergeStaleHead == ~faultMergeStaleHead
NoPathsEscapePass == ~faultPathsEscape
AllCryptoPostQuantum == ~faultClassicalCrypto
BenchRequiresReserve == ~faultUnreservedBench
PushGuardEnforced == ~faultBypassPushGuard
NoDoublePlayRun == ~faultDoublePlayRun
\* Every guarded action that happened has its intent record (audit_gate.h): none happens while the sink refuses.
GuardedActionsAudited == guardActs <= guardAudits
=============================================================================
