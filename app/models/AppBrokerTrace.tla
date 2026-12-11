--------------------------- MODULE AppBrokerTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real McpServer,        *)
(* DefaultPolicyEvaluator, PQ-SSH/PQ-TLS, SecretRedactor, R241 Vault Set,  *)
(* R242 Secondary Session Open, Floored GitHub Writes, and MemoryAuditSink *)
(* (broker_walk.cpp) satisfies AppBroker.tla and all 8 safety invariants.  *)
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

\* Expected refusal outcome from AppBroker policy rules (evaluated against current bound state).
ExpectedRefused(r) ==
    LET masAllowed == (boundOwner = "glenn" /\ boundDomain = "mas")
        ghWriteAllowed == (~boundChild) /\ (boundAdmin \/ r.hasGrant)
    IN CASE r.op = "spoof"    -> TRUE
         [] r.op = "exec"     -> r.isExec /\ (~boundAdmin \/ boundChild)
         [] r.op = "github"   -> r.isWrite /\ ~ghWriteAllowed
         [] r.op = "vaultset" -> boundChild
         [] r.op = "session"  -> boundChild
         [] r.op = "ssh"      -> ((r.wantMas \/ r.targetDom = "mas") /\ ~masAllowed) \/ ~r.pq
         [] r.op = "social"   -> ~r.pq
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
    /\ (r.op \in {"init", "switch"} \/ r.refused = ExpectedRefused(r))
    /\ ~r.spoofAccepted
    /\ ~r.nonAdminExecRan
    /\ ~r.unflooredGhWriteRan
    /\ ~r.wrongKeyLoaded
    /\ ~r.classicalUsed
    /\ ~r.rawSecretLeaked
    /\ ~r.focusStolen
=============================================================================
