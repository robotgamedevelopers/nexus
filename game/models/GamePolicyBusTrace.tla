------------------------- MODULE GamePolicyBusTrace -------------------------
EXTENDS GamePolicyBus, GamePolicyBusTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "cred_ssh"       -> CredSsh(r.owner, r.domain, r.wantMas)
      [] r.op = "child_wall"     -> ChildWall(r.widen)
      [] r.op = "roadmap_render" -> RoadmapRender
      [] r.op = "peer_turn"      -> PeerTurn(r.isPeer, r.hasQuestion, r.steered)
      [] r.op = "cairn_append"   -> CairnAppend(r.entryDiff)
      [] r.op = "secrets_set"    -> SecretsSet(r.isChild, r.hasRaw)
      [] r.op = "session_open"   -> SessionOpen(r.isChild, r.wantSteal)
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ owner = r.owner
    /\ domain = r.domain
    /\ wantMas = r.wantMas
    /\ entryExists = r.entryExists
    /\ entryDiff = r.entryDiff
    /\ cairnConflict = r.cairnConflict
    /\ childWidened = r.childWidened
    /\ wrongOwnerKey = r.wrongOwnerKey
    /\ proseMutated = r.proseMutated
    /\ quietPeerLeaked = r.quietPeerLeaked
    /\ cairnOverwritten = r.cairnOverwritten
    /\ rawSecretLeaked = r.rawSecretLeaked
    /\ sessionFocusStolen = r.sessionFocusStolen
=============================================================================
