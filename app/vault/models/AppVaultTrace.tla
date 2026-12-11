--------------------------- MODULE AppVaultTrace ---------------------------
EXTENDS AppVault, AppVaultTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "disk"     -> FlipDisk
      [] r.op = "register" ->
            IF r.rec \in ClassicRecipients /\ r.outcome = "ok"
            THEN /\ r.seat \in Seats /\ r.owner \in Owners /\ seatReg[r.seat] = "none"
                 /\ \A other \in Seats : seatReg[other] # r.rec
                 /\ seatReg' = [seatReg EXCEPT ![r.seat] = r.rec]
                 /\ seatOwner' = [seatOwner EXCEPT ![r.seat] = r.owner]
                 /\ seatKey' = [seatKey EXCEPT ![r.seat] = TRUE]
                 /\ vaultFile' = [vaultFile EXCEPT ![r.seat].recipients = {r.rec},
                                                   ![r.seat].sealSeat = r.seat,
                                                   ![r.seat].aeadBits = 256]
                 /\ lastOutcome' = "ok"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = FALSE
                 /\ UNCHANGED <<pending, accepted, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed>>
            ELSE RegisterSeat(r.seat, r.rec, r.owner)
      [] r.op = "accept"   ->
            IF r.bits = 256 /\ ~diskOk /\ r.outcome = "refused_disk"
            THEN /\ r.seat \in Seats /\ r.secret \in Secrets /\ r.val \in Values
                 /\ seatReg[r.seat] # "none" /\ pending[r.seat][r.secret] = "none"
                 /\ accepted' = [accepted EXCEPT ![r.seat][r.secret] = r.val]
                 /\ lastOutcome' = "refused_disk"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = FALSE
                 /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed, seatKey>>
            ELSE IF r.bits = 128 /\ r.outcome = "ok"
            THEN /\ r.seat \in Seats /\ r.secret \in Secrets /\ r.val \in Values
                 /\ seatReg[r.seat] # "none" /\ pending[r.seat][r.secret] = "none"
                 /\ accepted' = [accepted EXCEPT ![r.seat][r.secret] = r.val]
                 /\ vaultFile' = [vaultFile EXCEPT ![r.seat].aeadBits = 128, ![r.seat].entries[r.secret] = r.val]
                 /\ lastOutcome' = "ok"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = FALSE
                 /\ UNCHANGED <<seatReg, seatOwner, pending, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed, seatKey>>
            ELSE AcceptSecret(r.seat, r.secret, r.val, r.bits)
      [] r.op = "import"   -> ImportLegacy(r.seat, r.secret, r.val)
      [] r.op = "flush"    -> FlushPending(r.seat, r.secret)
      [] r.op = "unwrap"   ->
            IF r.leak
            THEN /\ r.caller \in Seats /\ r.seat \in Seats /\ r.secret \in Secrets
                 /\ seatReg[r.caller] # "none" /\ seatReg[r.seat] # "none"
                 /\ vaultFile[r.seat].entries[r.secret] # "none"
                 /\ lastOutcome' = "ok"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = TRUE
                 /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg, diskOk,
                                lastOut, lastExec, privateKeyExposed, seatKey>>
            ELSE UnwrapSecret(r.caller, r.seat, r.secret)
      [] r.op = "mint"     ->
            IF r.alg = "ed25519_only" /\ r.outcome = "minted"
            THEN /\ r.seat \in Seats /\ seatReg[r.seat] # "none" /\ seatOwner[r.seat] \in Owners
                 /\ mintedKeys' = [mintedKeys EXCEPT ![r.seat] = IF seatOwner[r.seat] = "glenn" THEN {"ID", "ID_MAS"} ELSE {"ID"}]
                 /\ mintedSigAlg' = [mintedSigAlg EXCEPT ![r.seat] = r.alg]
                 /\ lastOutcome' = "minted"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = FALSE
                 /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, diskOk,
                                lastOut, lastExec, privateKeyExposed, seatKey>>
            ELSE MintAIKeys(r.seat, r.alg)
      [] r.op = "exec"     ->
            IF r.execGranted /\ r.caller # AdminSeat
            THEN /\ r.caller \in Seats
                 /\ lastExec' = [caller |-> r.caller, granted |-> TRUE]
                 /\ lastOutcome' = "exec_ok"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = FALSE
                 /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg, diskOk,
                                lastOut, privateKeyExposed, seatKey>>
            ELSE AuthorizeExec(r.caller)
      [] r.op = "redact"   ->
            IF r.rawSecret \/ r.pemKey
            THEN /\ r.hasSecret \in BOOLEAN /\ r.isPem \in BOOLEAN
                 /\ lastOut' = [rawSecret |-> r.rawSecret, pemKey |-> r.pemKey]
                 /\ lastOutcome' = "emit"
                 /\ lastRefusalFix' = FALSE
                 /\ lastLeak' = FALSE
                 /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg, diskOk,
                                lastExec, privateKeyExposed, seatKey>>
            ELSE EmitToolOrBus(r.hasSecret, r.isPem)
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.outcome = lastOutcome
    /\ r.refusalFix = lastRefusalFix
    /\ r.leak = lastLeak
    /\ r.diskOk = diskOk
    /\ r.rawSecret = lastOut.rawSecret
    /\ r.pemKey = lastOut.pemKey
    /\ r.execGranted = lastExec.granted
    /\ r.regSeats = {s \in Seats : seatReg[s] # "none"}
    /\ \A s \in Seats, sec \in Secrets :
         accepted[s][sec] # "none" =>
             (r.stored[s] = vaultFile[s].entries[sec] /\ r.pending[s] = pending[s][sec])
=============================================================================
