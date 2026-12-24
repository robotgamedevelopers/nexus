--------------------------- MODULE VaultWrapTrace ---------------------------
(* Binds VaultWrap to the code: tests/vault_wrap_walk.cpp drives the real VaultStore (a fake wrapping-key store,   *)
(* injected write failures for crashes) and records, after every durable step, the marker file, the stored key,     *)
(* each seat's key file read back from disk and the open phase. Each record must be one VaultWrap step and the     *)
(* state the model reaches must be the state the code recorded.                                                   *)
EXTENDS VaultWrap, VaultWrapTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "begin"   -> Begin
      [] r.op = "pending" -> WritePending(r.mid)
      [] r.op = "add"     -> AddKey(r.storeKey)
      [] r.op = "active"  -> Activate
      [] r.op = "stage"   -> StageRekey(r.seat)
      [] r.op = "seal"    -> SealSeat(r.seat)
      [] r.op = "name"    -> NameSeat(r.seat)
      [] r.op = "unstage" -> Unstage(r.seat)
      [] r.op = "wrap"    -> WrapOne(r.seat)
      [] r.op = "opened"  -> Opened
      [] r.op = "refused" -> Refuse
      [] r.op = "close"   -> Close
      [] r.op = "create"  -> CreateSeat(r.seat)
      [] r.op = "lose"    -> Lose
      [] r.op = "wrong"   -> PutWrong
      [] r.op = "restore" -> Restore
      [] r.op = "losemarker"    -> LoseMarker
      [] r.op = "restoremarker" -> RestoreMarker
      [] r.op = "lease"         -> Lease /\ r.lease = LeaseOutcome
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.phase = phase
    /\ r.marker = marker
    /\ r.mid = markerId
    /\ r.check = markerCheck
    /\ r.storeKey = StoreAt
    /\ r.files = files
    /\ r.staged = staged
    /\ r.resealed = resealed
    /\ \A s \in Seats : r.exposed[s] = (s \in exposed)
=============================================================================
