--------------------------- MODULE AppVaultTrace ---------------------------
EXTENDS AppVault, AppVaultTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "disk"     -> FlipDisk
      [] r.op = "register" -> RegisterSeat(r.seat, r.rec, r.owner)
      [] r.op = "create_seat" -> CreateSeatIdentity(r.seat, r.rec, r.owner)
      [] r.op = "remove_vault" -> RemoveVaultFile(r.seat)
      [] r.op = "accept"   -> AcceptSecret(r.seat, r.secret, r.val, r.bits)
      [] r.op = "import"   -> ImportLegacy(r.seat, r.secret, r.val)
      [] r.op = "flush"    -> FlushPending(r.seat, r.secret)
      [] r.op = "unwrap"   -> UnwrapSecret(r.caller, r.seat, r.secret)
      [] r.op = "mint"     -> MintAIKeys(r.seat, r.alg)
      [] r.op = "exec"     -> AuthorizeExec(r.caller)
      [] r.op = "redact"   -> EmitToolOrBus(r.hasSecret, r.isPem)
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
    /\ r.mintedKeys = mintedKeys
    /\ r.vaultDurable = vaultDurable
    /\ \A s \in Seats, sec \in Secrets :
         accepted[s][sec] # "none" =>
             (r.stored[s] = vaultFile[s].entries[sec] /\ r.pending[s] = pending[s][sec])
=============================================================================
