------------------------- MODULE GamePolicyBusTrace -------------------------
EXTENDS GamePolicyBus, GamePolicyBusTraceData, TLC

VARIABLES cursor, cairnIds
allVars == <<cursor, cairnIds, vars>>

Step(r) ==
    CASE r.op = "cred_ssh"       -> CredSshObs(r.owner, r.domain, r.wantMas, r.refused, r.loadedMas) /\ UNCHANGED cairnIds
      [] r.op = "child_wall"     -> ChildWallObs(r.widen, r.wallOk) /\ UNCHANGED cairnIds
      [] r.op = "roadmap_render" -> RoadmapRenderObs(r.proseIntact) /\ UNCHANGED cairnIds
      [] r.op = "peer_turn"      -> PeerTurnObs(r.isPeer, r.hasQuestion, r.steered, r.pingHuman) /\ UNCHANGED cairnIds
      [] r.op = "cairn_append"   ->
            /\ CairnAppendObs(r.cairnId \in cairnIds, r.entryDiff, r.cairnConflict)
            /\ cairnIds' = IF ~r.cairnConflict THEN cairnIds \cup {r.cairnId} ELSE cairnIds
      [] r.op = "secrets_set"    -> SecretsSetObs(r.isChild, r.hasRaw, r.secretsOk) /\ UNCHANGED cairnIds
      [] r.op = "session_open"   -> SessionOpenObs(r.isChild, r.wantSteal, r.sessionOk, r.focusStolen) /\ UNCHANGED cairnIds
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1 /\ cairnIds = {}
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
