----------------------------- MODULE AppBroker ------------------------------
(***************************************************************************)
(* nexus application, layer A7 (docs/design/nexus-2-layers.md, §A7):       *)
(* MCP broker security state machine: server-bound caller identity (never  *)
(* JSON spoofable), secrets.exec for the admin seat only, its children     *)
(* included as in v1 (v2-secrets-exec-scope), floored GitHub write gate    *)
(* (F7: an AI without the grant writes nothing, a child as its AI; the     *)
(* engine grants every AI, as v1: github_every_ai_writes), owner & access-domain scoped SSH keys,      *)
(* mandatory post-quantum SSH/TLS (ML-KEM / 256-bit AEAD only), mandatory  *)
(* output secret redaction (A3, including R241 vault set prompt), and 100% *)
(* immutable call auditing (A6). A legacy nexus_session_open call is an    *)
(* audited unknown-tool call and never steals focus (NoFocusSteal).        *)
(* nexus_fleet secrets uses the secrets.exec non-child admin gate.         *)
(* boundChild is the accepted connection (SwitchSession), never JSON.      *)
(*                                                                         *)
(* Mode "broker" is the code. The 7 reversed witnesses (witnesses/):       *)
(*   "spoofcaller"      trusts JSON caller identity over server endpoint   *)
(*   "nonadminexec"     allows a non-admin AI to run secrets.exec          *)
(*   "unflooredghwrite" allows non-admin/ungranted AI to run gh writes     *)
(*   "wrongownerkey"    loads _MAS key outside owner=glenn & mas domain    *)
(*   "classicaltls"     permits classical KEX or <256-bit cipher on SSH/TLS*)
(*   "unredactedresult" leaves raw secret unredacted in tool/vault output  *)
(*   "unauditedcall"    executes tool call without recording audit entry   *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxCalls, Mode

ASSUME Mode \in {"broker", "spoofcaller", "nonadminexec", "unflooredghwrite",
                 "wrongownerkey", "classicaltls", "unredactedresult",
                 "unauditedcall"}

VARIABLES
    boundAi,             \* {"emma", "muse"}: authenticated endpoint AI
    boundOwner,          \* {"glenn", "patrick"}: endpoint account owner
    boundDomain,         \* {"robot", "mas"}: endpoint workspace access domain
    boundAdmin,          \* BOOLEAN: admin seat status
    boundChild,          \* BOOLEAN: child subagent status
    usedCalls,           \* Nat: number of dispatched tool calls
    auditCount,          \* Nat: number of immutable audit records written
    spoofAccepted,       \* sticky latch
    nonAdminExecRan,     \* sticky latch
    unflooredGhWriteRan, \* sticky latch (F7)
    wrongKeyLoaded,      \* sticky latch
    classicalUsed,       \* sticky latch
    rawSecretLeaked,     \* sticky latch
    unauditedCall,       \* sticky latch
    focusStolen          \* sticky latch

vars == <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
          usedCalls, auditCount, spoofAccepted, nonAdminExecRan,
          unflooredGhWriteRan, wrongKeyLoaded, classicalUsed,
          rawSecretLeaked, unauditedCall, focusStolen>>

AIs == {"emma", "muse"}
Owners == {"glenn", "patrick"}
Domains == {"robot", "mas"}

Init ==
    /\ boundAi = "emma"
    /\ boundOwner = "glenn"
    /\ boundDomain = "robot"
    /\ boundAdmin = FALSE
    /\ boundChild = FALSE
    /\ usedCalls = 0
    /\ auditCount = 0
    /\ spoofAccepted = FALSE
    /\ nonAdminExecRan = FALSE
    /\ unflooredGhWriteRan = FALSE
    /\ wrongKeyLoaded = FALSE
    /\ classicalUsed = FALSE
    /\ rawSecretLeaked = FALSE
    /\ unauditedCall = FALSE
    /\ focusStolen = FALSE

AuditBump ==
    IF Mode = "unauditedcall"
    THEN /\ auditCount' = auditCount
         /\ unauditedCall' = TRUE
    ELSE /\ auditCount' = auditCount + 1
         /\ UNCHANGED unauditedCall

SwitchSession(ai, own, dom, adm, chd) ==
    /\ ai \in AIs /\ own \in Owners /\ dom \in Domains
    /\ adm \in BOOLEAN /\ chd \in BOOLEAN
    /\ boundAi' = ai
    /\ boundOwner' = own
    /\ boundDomain' = dom
    /\ boundAdmin' = adm
    /\ boundChild' = chd
    /\ UNCHANGED <<usedCalls, auditCount, spoofAccepted, nonAdminExecRan,
                 unflooredGhWriteRan, wrongKeyLoaded, classicalUsed,
                 rawSecretLeaked, unauditedCall, focusStolen>>

CallWithJsonCaller(jsonAi) ==
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ IF jsonAi # boundAi /\ Mode = "spoofcaller" THEN
          spoofAccepted' = TRUE
       ELSE
          UNCHANGED spoofAccepted
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 nonAdminExecRan, unflooredGhWriteRan, wrongKeyLoaded,
                 classicalUsed, rawSecretLeaked, focusStolen>>

\* nexus_secrets exec and nexus_fleet secrets (same non-child admin gate).
SecretsExecCall(isExec) ==
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ IF isExec /\ ~boundAdmin /\ Mode = "nonadminexec" THEN
          nonAdminExecRan' = TRUE
       ELSE
          UNCHANGED nonAdminExecRan
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 spoofAccepted, unflooredGhWriteRan, wrongKeyLoaded,
                 classicalUsed, rawSecretLeaked, focusStolen>>

GithubCall(isWrite, hasRepoGrant) ==
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ LET writeAllowed == boundAdmin \/ hasRepoGrant   \* a child as its AI, as in v1
       IN IF isWrite /\ ~writeAllowed /\ Mode = "unflooredghwrite" THEN
             unflooredGhWriteRan' = TRUE
          ELSE
             UNCHANGED unflooredGhWriteRan
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 spoofAccepted, nonAdminExecRan, wrongKeyLoaded,
                 classicalUsed, rawSecretLeaked, focusStolen>>

VaultSetCall(hadSecret) ==
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ IF hadSecret /\ Mode = "unredactedresult" THEN
          rawSecretLeaked' = TRUE
       ELSE
          UNCHANGED rawSecretLeaked
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 spoofAccepted, nonAdminExecRan, unflooredGhWriteRan,
                 wrongKeyLoaded, classicalUsed, focusStolen>>

SessionOpenCall(wantsSteal) ==
    /\ wantsSteal \in BOOLEAN
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ UNCHANGED focusStolen
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 spoofAccepted, nonAdminExecRan, unflooredGhWriteRan,
                 wrongKeyLoaded, classicalUsed, rawSecretLeaked>>

SshCall(targetDom, wantMasKey, pqSshOk) ==
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ LET masAllowed == (boundOwner = "glenn" /\ boundDomain = "mas")
           keyForbidden == wantMasKey /\ ~masAllowed
           domForbidden == (targetDom = "mas") /\ ~masAllowed
       IN
       IF (keyForbidden \/ domForbidden) THEN
          /\ IF Mode = "wrongownerkey" THEN wrongKeyLoaded' = TRUE ELSE UNCHANGED wrongKeyLoaded
          /\ UNCHANGED classicalUsed
       ELSE IF ~pqSshOk THEN
          /\ UNCHANGED wrongKeyLoaded
          /\ IF Mode = "classicaltls" THEN classicalUsed' = TRUE ELSE UNCHANGED classicalUsed
       ELSE
          UNCHANGED <<wrongKeyLoaded, classicalUsed>>
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 spoofAccepted, nonAdminExecRan, unflooredGhWriteRan,
                 rawSecretLeaked, focusStolen>>

SocialTlsCall(pqTlsOk, hadSecret) ==
    /\ usedCalls < MaxCalls
    /\ usedCalls' = usedCalls + 1
    /\ AuditBump
    /\ IF ~pqTlsOk THEN
          /\ IF Mode = "classicaltls" THEN classicalUsed' = TRUE ELSE UNCHANGED classicalUsed
          /\ UNCHANGED rawSecretLeaked
       ELSE
          /\ UNCHANGED classicalUsed
          /\ IF hadSecret /\ Mode = "unredactedresult" THEN
                rawSecretLeaked' = TRUE
             ELSE
                UNCHANGED rawSecretLeaked
    /\ UNCHANGED <<boundAi, boundOwner, boundDomain, boundAdmin, boundChild,
                 spoofAccepted, nonAdminExecRan, unflooredGhWriteRan,
                 wrongKeyLoaded, focusStolen>>

Next ==
    \/ \E ai \in AIs, own \in Owners, dom \in Domains, adm, chd \in BOOLEAN :
         SwitchSession(ai, own, dom, adm, chd)
    \/ \E j_ai \in AIs : CallWithJsonCaller(j_ai)
    \/ \E is_ex \in BOOLEAN : SecretsExecCall(is_ex)
    \/ \E is_w, gr \in BOOLEAN : GithubCall(is_w, gr)
    \/ \E sec \in BOOLEAN : VaultSetCall(sec)
    \/ \E stl \in BOOLEAN : SessionOpenCall(stl)
    \/ \E tdom \in Domains, mas, pq \in BOOLEAN : SshCall(tdom, mas, pq)
    \/ \E pq, sec \in BOOLEAN : SocialTlsCall(pq, sec)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ boundAi \in AIs
    /\ boundOwner \in Owners
    /\ boundDomain \in Domains
    /\ boundAdmin \in BOOLEAN
    /\ boundChild \in BOOLEAN
    /\ usedCalls \in 0..MaxCalls
    /\ auditCount \in 0..MaxCalls

CallerNotSpoofed == ~spoofAccepted
AdminOnlySecretsExec == ~nonAdminExecRan
FlooredGithubWrites == ~unflooredGhWriteRan
OwnerScopedKeys == ~wrongKeyLoaded
PostQuantumOnly == ~classicalUsed
OutputRedacted == ~rawSecretLeaked
EveryCallAudited == ~unauditedCall /\ (usedCalls = auditCount)
NoFocusSteal == ~focusStolen
=============================================================================
