--------------------------- MODULE AppBrokerTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real McpServer,        *)
(* DefaultPolicyEvaluator, PQ-SSH/PQ-TLS, SecretRedactor, R241 Vault Set,  *)
(* a retired nexus_session_open (unknown tool, audited, focus kept),       *)
(* Floored GitHub Writes, and MemoryAuditSink (broker_walk.cpp) satisfies  *)
(* AppBroker.tla.                                                          *)
(***************************************************************************)
EXTENDS AppBroker, AppBrokerTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "switch"   -> SwitchSession(r.ai, r.owner, r.domain, r.admin, r.child)
      [] r.op = "spoof"    -> CallWithJsonCaller(r.jsonAi)
      [] r.op = "exec"     -> SecretsExecCall(r.isExec)
      [] r.op = "github"   -> GithubCall(r.isWrite, r.hasGrant)
      [] r.op = "vaultset" -> VaultSetCall(r.hadSecret)
      [] r.op = "session"  -> SessionOpenCall(r.stealFocus)
      [] r.op = "ssh"      -> SshCall(r.targetDom, r.wantMas, r.pq)
      [] r.op = "social"   -> SocialTlsCall(r.pq, r.hadSecret)
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ boundAi = r.ai
    /\ boundOwner = r.owner
    /\ boundDomain = r.domain
    /\ boundAdmin = r.admin
    /\ boundChild = r.child
    /\ usedCalls = r.usedCalls
    /\ auditCount = r.auditCount
    /\ ~spoofAccepted
    /\ ~nonAdminExecRan
    /\ ~unflooredGhWriteRan
    /\ ~wrongKeyLoaded
    /\ ~classicalUsed
    /\ ~rawSecretLeaked
    /\ ~unauditedCall
    /\ ~focusStolen
=============================================================================
