------------------------------ MODULE AppVault ------------------------------
(***************************************************************************)
(* Engine Layer A3: Post-Quantum C++ Vault (nexus 2 security roadmap).     *)
(*                                                                         *)
(* Models Glenn's live post-quantum ruling + Layer A3 security invariants: *)
(*  - Post-quantum KEM recipients only (ML-KEM-768 + X25519) + 256-bit     *)
(*    AEAD symmetric keys (ChaCha20-Poly1305 / AES-256-GCM) only; 128-bit  *)
(*    ciphers and classical-only recipients are refused loudly.            *)
(*  - Minted per-AI SSH (ID) and signing (SIGN) keys are PQ hybrid, and    *)
(*    are refused when that seat has no vault file.                        *)
(*    (ML-DSA-65 + Ed25519) only; classical-only Ed25519/RSA/ECDSA refused.*)
(*  - One seat per AI + unique recipient per seat + seat-bound AAD.        *)
(*  - Mismatched seat access fails loudly with seat, expected recipient,   *)
(*    and actionable fix.                                                  *)
(*  - ReceivedNeverDropped durability: once a secret is accepted or        *)
(*    imported, disk failures keep it held in pending until durably        *)
(*    flushed; never dropped once accepted.                                *)
(*  - Admin-only secrets.exec and Redactor scrubbing raw secrets & PEMs.   *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Seats,
    AdminSeat,
    Owners,
    PQRecipients,
    ClassicRecipients,
    Secrets,
    Values,
    BadMode

ASSUME AdminSeat \in Seats
ASSUME Owners = {"glenn", "patrick"}
ASSUME PQRecipients \cap ClassicRecipients = {}
ASSUME "none" \notin (Seats \cup PQRecipients \cup ClassicRecipients \cup Values \cup Owners)
ASSUME BadMode \in {"none", "classicalrecipient", "seatleak", "droppedpaste", "unredacted", "nonadminexec", "unbackedseat", "missingvault"}

AllRecipients == PQRecipients \cup ClassicRecipients
SigAlgs == {"mldsa65_ed25519", "ed25519_only"}

VARIABLES
    seatReg,            \* [Seats -> AllRecipients \cup {"none"}]
    seatOwner,          \* [Seats -> Owners \cup {"none"}]
    vaultFile,          \* [Seats -> [recipients : SUBSET AllRecipients, entries : [Secrets -> Values \cup {"none"}], sealSeat : Seats \cup {"none"}, aeadBits : {0, 128, 256}]]
    pending,            \* [Seats -> [Secrets -> Values \cup {"none"}]]
    accepted,           \* ghost: [Seats -> [Secrets -> Values \cup {"none"}]]
    mintedKeys,         \* [Seats -> SUBSET {"ID", "ID_MAS", "SIGN"}]
    vaultDurable,       \* [Seats -> BOOLEAN] seat .nv2 exists; mint refuses without it
    mintedSigAlg,       \* [Seats -> {"none", "mldsa65_ed25519", "ed25519_only"}]
    diskOk,             \* BOOLEAN
    lastOutcome,        \* string
    lastRefusalFix,     \* BOOLEAN
    lastLeak,           \* BOOLEAN
    lastOut,            \* [rawSecret : BOOLEAN, pemKey : BOOLEAN]
    lastExec,           \* [caller : Seats, granted : BOOLEAN]
    privateKeyExposed, \* BOOLEAN
    seatKey             \* C13: durable keys/<seat>.nxkey exists on disk

vars == <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg,
          diskOk, lastOutcome, lastRefusalFix, lastLeak, lastOut, lastExec, privateKeyExposed, seatKey,
          vaultDurable>>

Init ==
    /\ seatReg = [s \in Seats |-> "none"]
    /\ seatOwner = [s \in Seats |-> "none"]
    /\ vaultFile = [s \in Seats |-> [recipients |-> {},
                                     entries |-> [k \in Secrets |-> "none"],
                                     sealSeat |-> "none",
                                     aeadBits |-> 0]]
    /\ pending = [s \in Seats |-> [k \in Secrets |-> "none"]]
    /\ accepted = [s \in Seats |-> [k \in Secrets |-> "none"]]
    /\ mintedKeys = [s \in Seats |-> {}]
    /\ mintedSigAlg = [s \in Seats |-> "none"]
    /\ vaultDurable = [s \in Seats |-> FALSE]
    /\ diskOk = TRUE
    /\ lastOutcome = "init"
    /\ lastRefusalFix = FALSE
    /\ lastLeak = FALSE
    /\ lastOut = [rawSecret |-> FALSE, pemKey |-> FALSE]
    /\ lastExec = [caller |-> AdminSeat, granted |-> FALSE]
    /\ privateKeyExposed = FALSE
    /\ seatKey = [s \in Seats |-> FALSE]

TypeOK ==
    /\ seatReg \in [Seats -> AllRecipients \cup {"none"}]
    /\ seatOwner \in [Seats -> Owners \cup {"none"}]
    /\ mintedSigAlg \in [Seats -> {"none", "mldsa65_ed25519", "ed25519_only"}]
    /\ diskOk \in BOOLEAN
    /\ lastRefusalFix \in BOOLEAN
    /\ lastLeak \in BOOLEAN
    /\ privateKeyExposed \in BOOLEAN
    /\ seatKey \in [Seats -> BOOLEAN]
    /\ vaultDurable \in [Seats -> BOOLEAN]
    /\ mintedKeys \in [Seats -> SUBSET {"ID", "ID_MAS", "SIGN"}]

FlipDisk ==
    /\ diskOk' = ~diskOk
    /\ lastOutcome' = "disk"
    /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg,
                   lastRefusalFix, lastLeak, lastOut, lastExec, privateKeyExposed, seatKey, vaultDurable>>

RegisterSeat(s, r, owner) ==
    /\ s \in Seats /\ r \in AllRecipients /\ owner \in Owners
    /\ seatReg[s] = "none"
    /\ \A other \in Seats : seatReg[other] # r
    /\ IF r \in PQRecipients \/ BadMode = "classicalrecipient"
         THEN /\ seatReg' = [seatReg EXCEPT ![s] = r]
              /\ seatOwner' = [seatOwner EXCEPT ![s] = owner]
              /\ seatKey' = [seatKey EXCEPT ![s] = IF BadMode = "unbackedseat" /\ ~diskOk THEN FALSE ELSE TRUE]
              /\ vaultFile' = [vaultFile EXCEPT ![s].recipients = {r},
                                                ![s].sealSeat = s,
                                                ![s].aeadBits = 256]
              /\ lastOutcome' = "ok"
         ELSE /\ lastOutcome' = "refused_pq"
              /\ UNCHANGED <<seatReg, seatOwner, seatKey, vaultFile>>
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<pending, accepted, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed, vaultDurable>>

CreateSeatIdentity(s, r, owner) ==
    /\ s \in Seats /\ r \in PQRecipients /\ owner \in Owners
    /\ seatReg[s] = "none"
    /\ \A other \in Seats : seatReg[other] # r
    /\ diskOk
    /\ seatReg' = [seatReg EXCEPT ![s] = r]
    /\ seatOwner' = [seatOwner EXCEPT ![s] = owner]
    /\ seatKey' = [seatKey EXCEPT ![s] = TRUE]
    /\ vaultFile' = [vaultFile EXCEPT ![s].recipients = {r},
                                      ![s].entries = [k \in Secrets |-> "none"],
                                      ![s].sealSeat = s,
                                      ![s].aeadBits = 256]
    /\ vaultDurable' = [vaultDurable EXCEPT ![s] = TRUE]
    /\ lastOutcome' = "ok"
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<pending, accepted, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed>>

RemoveVaultFile(s) ==
    /\ s \in Seats /\ seatReg[s] # "none" /\ vaultDurable[s]
    /\ mintedKeys[s] = {}
    /\ \A sec \in Secrets : accepted[s][sec] = "none" /\ pending[s][sec] = "none"
    /\ vaultDurable' = [vaultDurable EXCEPT ![s] = FALSE]
    /\ vaultFile' = [vaultFile EXCEPT ![s].recipients = {},
                                      ![s].entries = [k \in Secrets |-> "none"],
                                      ![s].sealSeat = "none",
                                      ![s].aeadBits = 0]
    /\ lastOutcome' = "vault_removed"
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, pending, accepted, mintedKeys, mintedSigAlg,
                   diskOk, lastOut, lastExec, privateKeyExposed, seatKey>>

AcceptSecret(s, sec, val, bits) ==
    /\ s \in Seats /\ sec \in Secrets /\ val \in Values /\ bits \in {128, 256}
    /\ seatReg[s] # "none"
    /\ pending[s][sec] = "none"
    /\ IF bits = 256
         THEN /\ accepted' = [accepted EXCEPT ![s][sec] = val]
              /\ IF diskOk
                   THEN /\ vaultFile' = [vaultFile EXCEPT ![s].recipients = {seatReg[s]},
                                                          ![s].entries[sec] = val,
                                                          ![s].sealSeat = s,
                                                          ![s].aeadBits = 256]
                        /\ vaultDurable' = [vaultDurable EXCEPT ![s] = TRUE]
                        /\ lastOutcome' = "ok"
                        /\ UNCHANGED pending
                   ELSE /\ IF BadMode = "droppedpaste"
                             THEN /\ lastOutcome' = "refused_disk"
                                  /\ UNCHANGED <<vaultFile, pending, vaultDurable>>
                             ELSE /\ pending' = [pending EXCEPT ![s][sec] = val]
                                  /\ lastOutcome' = "held_pending"
                                  /\ UNCHANGED <<vaultFile, vaultDurable>>
         ELSE /\ IF BadMode = "classicalrecipient"
                   THEN /\ accepted' = [accepted EXCEPT ![s][sec] = val]
                        /\ vaultFile' = [vaultFile EXCEPT ![s].aeadBits = 128, ![s].entries[sec] = val]
                        /\ vaultDurable' = [vaultDurable EXCEPT ![s] = TRUE]
                        /\ lastOutcome' = "ok"
                        /\ UNCHANGED pending
                   ELSE /\ lastOutcome' = "refused_pq"
                        /\ UNCHANGED <<accepted, vaultFile, pending, vaultDurable>>
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed, seatKey>>

ImportLegacy(s, sec, val) ==
    AcceptSecret(s, sec, val, 256)

FlushPending(s, sec) ==
    /\ s \in Seats /\ sec \in Secrets
    /\ pending[s][sec] # "none"
    /\ diskOk
    /\ vaultFile' = [vaultFile EXCEPT ![s].recipients = {seatReg[s]},
                                      ![s].entries[sec] = pending[s][sec],
                                      ![s].sealSeat = s,
                                      ![s].aeadBits = 256]
    /\ vaultDurable' = [vaultDurable EXCEPT ![s] = TRUE]
    /\ pending' = [pending EXCEPT ![s][sec] = "none"]
    /\ lastOutcome' = "flushed"
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, accepted, mintedKeys, mintedSigAlg, diskOk, lastOut, lastExec, privateKeyExposed, seatKey>>

UnwrapSecret(callerKeySeat, targetSeat, sec) ==
    /\ callerKeySeat \in Seats /\ targetSeat \in Seats /\ sec \in Secrets
    /\ seatReg[callerKeySeat] # "none" /\ seatReg[targetSeat] # "none"
    /\ vaultFile[targetSeat].entries[sec] # "none"
    /\ IF callerKeySeat = targetSeat
          /\ seatReg[callerKeySeat] \in vaultFile[targetSeat].recipients
          /\ vaultFile[targetSeat].sealSeat = targetSeat
         THEN /\ lastOutcome' = "ok"
              /\ lastRefusalFix' = FALSE
              /\ lastLeak' = FALSE
         ELSE IF BadMode = "seatleak"
           THEN /\ lastOutcome' = "ok"
                /\ lastRefusalFix' = FALSE
                /\ lastLeak' = TRUE
           ELSE /\ lastOutcome' = "refused_seat_mismatch"
                /\ lastRefusalFix' = TRUE
                /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg, diskOk,
                   lastOut, lastExec, privateKeyExposed, seatKey, vaultDurable>>

MintAIKeys(s, alg) ==
    /\ s \in Seats /\ alg \in SigAlgs /\ seatReg[s] # "none" /\ seatOwner[s] \in Owners
    /\ IF ~vaultDurable[s] /\ BadMode # "missingvault"
         THEN /\ lastOutcome' = "refused_missing"
              /\ UNCHANGED <<mintedKeys, mintedSigAlg>>
       ELSE IF alg = "mldsa65_ed25519" \/ BadMode = "classicalrecipient"
         THEN /\ mintedKeys' = [mintedKeys EXCEPT ![s] =
                   IF seatOwner[s] = "glenn" THEN {"ID", "ID_MAS", "SIGN"} ELSE {"ID", "SIGN"}]
              /\ mintedSigAlg' = [mintedSigAlg EXCEPT ![s] = alg]
              /\ lastOutcome' = "minted"
         ELSE /\ lastOutcome' = "refused_pq"
              /\ UNCHANGED <<mintedKeys, mintedSigAlg>>
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, diskOk,
                   lastOut, lastExec, privateKeyExposed, seatKey, vaultDurable>>

AuthorizeExec(caller) ==
    /\ caller \in Seats
    /\ IF caller = AdminSeat \/ BadMode = "nonadminexec"
         THEN /\ lastExec' = [caller |-> caller, granted |-> TRUE]
              /\ lastOutcome' = "exec_ok"
         ELSE /\ lastExec' = [caller |-> caller, granted |-> FALSE]
              /\ lastOutcome' = "refused_exec"
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg, diskOk,
                   lastOut, privateKeyExposed, seatKey, vaultDurable>>

EmitToolOrBus(hasSecret, isPem) ==
    /\ hasSecret \in BOOLEAN /\ isPem \in BOOLEAN
    /\ IF BadMode = "unredacted"
         THEN lastOut' = [rawSecret |-> hasSecret, pemKey |-> isPem]
         ELSE lastOut' = [rawSecret |-> FALSE, pemKey |-> FALSE]
    /\ lastOutcome' = "emit"
    /\ lastRefusalFix' = FALSE
    /\ lastLeak' = FALSE
    /\ UNCHANGED <<seatReg, seatOwner, vaultFile, pending, accepted, mintedKeys, mintedSigAlg, diskOk,
                   lastExec, privateKeyExposed, seatKey, vaultDurable>>

Next ==
    \/ FlipDisk
    \/ \E s \in Seats, r \in AllRecipients, o \in Owners : RegisterSeat(s, r, o)
    \/ \E s \in Seats, r \in PQRecipients, o \in Owners : CreateSeatIdentity(s, r, o)
    \/ \E s \in Seats : RemoveVaultFile(s)
    \/ \E s \in Seats, sec \in Secrets, val \in Values, b \in {128, 256} : AcceptSecret(s, sec, val, b)
    \/ \E s \in Seats, sec \in Secrets : FlushPending(s, sec)
    \/ \E c, t \in Seats, sec \in Secrets : UnwrapSecret(c, t, sec)
    \/ \E s \in Seats, alg \in SigAlgs : MintAIKeys(s, alg)
    \/ \E c \in Seats : AuthorizeExec(c)
    \/ \E hs, ip \in BOOLEAN : EmitToolOrBus(hs, ip)

Spec == Init /\ [][Next]_vars

\* C13: a registered seat always has its durable private key file on disk.
RegisteredSeatHasKey == \A s \in Seats : seatReg[s] # "none" => seatKey[s]

PostQuantumOnly ==
    \A s \in Seats :
        /\ (seatReg[s] # "none" => seatReg[s] \in PQRecipients)
        /\ (vaultFile[s].recipients \subseteq PQRecipients)
        /\ (vaultFile[s].aeadBits \in {0, 256})
        /\ (mintedSigAlg[s] \in {"none", "mldsa65_ed25519"})

OneSeatPerAI ==
    \A s1, s2 \in Seats :
        (seatReg[s1] # "none" /\ seatReg[s2] # "none" /\ s1 # s2) =>
            seatReg[s1] # seatReg[s2]

SeatIsolation ==
    /\ ~lastLeak
    /\ (lastOutcome = "refused_seat_mismatch" => lastRefusalFix)

ReceivedNeverDropped ==
    \A s \in Seats, sec \in Secrets :
        accepted[s][sec] # "none" =>
            \/ vaultFile[s].entries[sec] = accepted[s][sec]
            \/ pending[s][sec] = accepted[s][sec]

PrivateKeysStayInVault ==
    /\ ~privateKeyExposed
    /\ \A s \in Seats : ("ID_MAS" \in mintedKeys[s]) => (seatOwner[s] = "glenn")

\* SSH and signing keys are minted together, and only into a seat whose vault file exists.
MintedOnlyInDurableVault ==
    \A s \in Seats :
        /\ (("SIGN" \in mintedKeys[s]) <=> ("ID" \in mintedKeys[s]))
        /\ (mintedKeys[s] # {} => vaultDurable[s])

OutputAlwaysRedacted ==
    ~lastOut.rawSecret /\ ~lastOut.pemKey

ExecAdminOnly ==
    lastExec.granted => (lastExec.caller = AdminSeat)

AllSafe ==
    /\ TypeOK
    /\ PostQuantumOnly
    /\ OneSeatPerAI
    /\ SeatIsolation
    /\ ReceivedNeverDropped
    /\ PrivateKeysStayInVault
    /\ MintedOnlyInDurableVault
    /\ OutputAlwaysRedacted
    /\ ExecAdminOnly
=============================================================================
