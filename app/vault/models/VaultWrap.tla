------------------------------ MODULE VaultWrap ------------------------------
(***************************************************************************)
(* Seat keys wrapped under a key held outside the state directory          *)
(* (roadmap t-sp-later-vault; app/vault/src/vault_wrap.cpp and the wrap    *)
(* pass in VaultStore::load, app/vault/src/vault_seat.cpp).                *)
(*                                                                         *)
(* The vault's marker file (<vault>/wrap.nvmeta) is absent, pending (an    *)
(* id chosen, no file wrapped yet) or active (id and the key's check       *)
(* value recorded). The wrapping key lives in a store outside the state    *)
(* directory (the macOS keychain, or a file in its own directory), by id.  *)
(* One open pass, each step durable on its own so a crash can fall between *)
(* any two:                                                                *)
(*   absent  -> write pending(id)                                          *)
(*   pending -> the store's key for id, or a new one added (never written  *)
(*              over) -> write active(id, check)                           *)
(*   active  -> the store's key must match check, else REFUSE (never make *)
(*              a new one) -> each seat with a plaintext key file gets a   *)
(*              new identity: its key staged, wrapped, with a commit       *)
(*              intent (StageRekey); its vault file sealed to it           *)
(*              (SealSeat); the registry naming it (NameSeat); the key     *)
(*              file replaced by it (WrapOne) -> open. A write that failed *)
(*              before SealSeat takes the staged key back (Unstage); after *)
(*              it nothing may, as only that key opens the vault file. An  *)
(*              open finishes a staged seat before anything else, whatever *)
(*              became of the marker or the wrapping key.                  *)
(* A plaintext key may be in an older backup for ever: exposed is the      *)
(* seats whose identity now was ever on disk in plaintext. (Outside the    *)
(* model: a seat whose key or vault file does not open is unusable while   *)
(* the vault is open and is left as it is for the next open.)              *)
(* Once open, a new seat's key file is written wrapped. The environment    *)
(* can lose the stored key, put a wrong one in its place, or restore it;   *)
(* and lose the marker file itself (a partial restore), or put it back.    *)
(* With no active marker and a wrapped seat key on disk the open is        *)
(* REFUSED: a new id and key would orphan the wrapped keys.                *)
(* A lease (VaultStore::load with recover false, on a job's worker beside  *)
(* the server's own store) opens the vault at any moment and writes        *)
(* nothing: with an active marker it takes the stored key, refused if that *)
(* is missing or wrong; with none it opens as with no wrapping store.      *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS
    Seats,       \* seat key files
    Ids,         \* wrapping-key ids (one is used per vault; the rest give TLC room)
    Keys,        \* wrapping keys
    InitPlain,   \* seats whose plaintext key exists before the first wrapped open
    BadMode

ASSUME InitPlain \subseteq Seats
ASSUME BadMode \in {"none", "regenerate", "wrapearly", "openplain", "remint", "leaseregenerates",
                   "keepidentity", "dropstaged"}

NoId == "none"
NoKey == "none"
WrongKey == "wrong"
FileStates == {"absent", "plain"} \cup Keys
StoreValues == Keys \cup {NoKey, WrongKey}

VARIABLES
    phase,        \* "closed" | "opening" | "open" | "refused"
    marker,       \* "absent" | "pending" | "active"
    markerId,     \* Ids \cup {NoId}
    markerCheck,  \* Keys \cup {NoKey}: the key the active marker's check value names
    store,        \* [Ids -> StoreValues]: what the store outside the state dir holds
    files,        \* [Seats -> FileStates]: each seat's key file, plaintext or wrapped under a key
    staged,       \* [Seats -> Keys \cup {NoKey}]: a new seat key staged with its intent, by the key it is wrapped under
    resealed,     \* [Seats -> {"no", "sealed", "named"}]: how far a seat is given to the identity staged for it
    exposed,      \* history: seats whose identity now was once on disk in plaintext
    usedIds,      \* history: ids ever chosen (an id is never reused)
    firstCheck,   \* history: [Ids -> Keys \cup {NoKey}], the check each id's marker first became active with
    refusedWith,  \* history: what the store held under the id when the last open was refused
    savedId,      \* the environment: the id of a marker it took away (NoId when none was)
    savedCheck    \* the environment: that marker's check

vars == <<phase, marker, markerId, markerCheck, store, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith,
          savedId, savedCheck>>

TypeOK ==
    /\ phase \in {"closed", "opening", "open", "refused"}
    /\ marker \in {"absent", "pending", "active"}
    /\ markerId \in Ids \cup {NoId}
    /\ markerCheck \in Keys \cup {NoKey}
    /\ store \in [Ids -> StoreValues]
    /\ files \in [Seats -> FileStates]
    /\ staged \in [Seats -> Keys \cup {NoKey}]
    /\ resealed \in [Seats -> {"no", "sealed", "named"}]
    /\ exposed \subseteq Seats
    /\ usedIds \subseteq Ids
    /\ firstCheck \in [Ids -> Keys \cup {NoKey}]
    /\ refusedWith \in StoreValues
    /\ savedId \in Ids \cup {NoId}
    /\ savedCheck \in Keys \cup {NoKey}

StoreAt == IF markerId = NoId THEN NoKey ELSE store[markerId]

UsedKeys == {store[i] : i \in Ids} \cup {files[s] : s \in Seats} \cup {staged[s] : s \in Seats} \cup {markerCheck}

Init ==
    /\ phase = "closed"
    /\ marker = "absent"
    /\ markerId = NoId
    /\ markerCheck = NoKey
    /\ store = [i \in Ids |-> NoKey]
    /\ files = [s \in Seats |-> IF s \in InitPlain THEN "plain" ELSE "absent"]
    /\ staged = [s \in Seats |-> NoKey]
    /\ resealed = [s \in Seats |-> "no"]
    /\ exposed = InitPlain
    /\ usedIds = {}
    /\ firstCheck = [i \in Ids |-> NoKey]
    /\ refusedWith = NoKey
    /\ savedId = NoId
    /\ savedCheck = NoKey

AnyWrapped == \E s \in Seats : files[s] \in Keys
AnyStaged == \E s \in Seats : staged[s] # NoKey

Begin ==
    /\ phase \in {"closed", "refused"}
    /\ phase' = "opening"
    /\ UNCHANGED <<marker, markerId, markerCheck, store, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

WritePending(id) ==
    /\ phase = "opening"
    /\ marker = "absent"
    /\ ~AnyWrapped \/ BadMode = "remint"
    /\ ~AnyStaged
    /\ id \notin usedIds
    /\ marker' = "pending"
    /\ markerId' = id
    /\ usedIds' = usedIds \cup {id}
    /\ UNCHANGED <<phase, markerCheck, store, files, staged, resealed, exposed, firstCheck, refusedWith, savedId, savedCheck>>

\* Pending and the store has nothing under the id: a new key, added (the store never writes over an item).
AddKey(k) ==
    /\ phase = "opening"
    /\ marker = "pending"
    /\ store[markerId] = NoKey
    /\ k \notin UsedKeys
    /\ store' = [store EXCEPT ![markerId] = k]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

Activate ==
    /\ phase = "opening"
    /\ marker = "pending"
    /\ store[markerId] \in Keys
    /\ marker' = "active"
    /\ markerCheck' = store[markerId]
    /\ firstCheck' = IF firstCheck[markerId] = NoKey THEN [firstCheck EXCEPT ![markerId] = store[markerId]]
                                                ELSE firstCheck
    /\ UNCHANGED <<phase, markerId, store, files, staged, resealed, exposed, usedIds, refusedWith, savedId, savedCheck>>

\* The seat's new identity is durable: its key staged, wrapped, and the commit intent that names it.
StageRekey(s) ==
    /\ phase = "opening"
    /\ \/ /\ marker = "active"
          /\ StoreAt = markerCheck
       \/ /\ BadMode = "wrapearly"
          /\ marker = "pending"
          /\ StoreAt \in Keys
    /\ files[s] = "plain"
    /\ staged[s] = NoKey
    /\ staged' = [staged EXCEPT ![s] = StoreAt]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, store, files, resealed, exposed, usedIds, firstCheck, refusedWith,
                   savedId, savedCheck>>

SealSeat(s) ==
    /\ phase = "opening"
    /\ staged[s] # NoKey
    /\ resealed[s] = "no"
    /\ resealed' = [resealed EXCEPT ![s] = "sealed"]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, store, files, staged, exposed, usedIds, firstCheck, refusedWith,
                   savedId, savedCheck>>

NameSeat(s) ==
    /\ phase = "opening"
    /\ staged[s] # NoKey
    /\ resealed[s] = "sealed"
    /\ resealed' = [resealed EXCEPT ![s] = "named"]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, store, files, staged, exposed, usedIds, firstCheck, refusedWith,
                   savedId, savedCheck>>

\* A failed write takes the staged key back. Reversed witness (dropstaged): also once the vault file is sealed to it.
Unstage(s) ==
    /\ phase = "opening"
    /\ staged[s] # NoKey
    /\ resealed[s] = "no" \/ BadMode = "dropstaged"
    /\ staged' = [staged EXCEPT ![s] = NoKey]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, store, files, resealed, exposed, usedIds, firstCheck, refusedWith,
                   savedId, savedCheck>>

\* The staged key takes the plaintext key file's place, in the pass that staged it or first thing in a later open.
\* Reversed witness (keepidentity): the same identity is only wrapped.
WrapOne(s) ==
    /\ phase = "opening"
    /\ files[s] = "plain"
    /\ staged[s] # NoKey
    /\ resealed[s] = "named"
    /\ files' = [files EXCEPT ![s] = staged[s]]
    /\ staged' = [staged EXCEPT ![s] = NoKey]
    /\ exposed' = IF BadMode = "keepidentity" THEN exposed ELSE exposed \ {s}
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, store, resealed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

Opened ==
    /\ phase = "opening"
    /\ marker = "active"
    /\ StoreAt = markerCheck
    /\ BadMode = "openplain" \/ \A s \in Seats : files[s] # "plain"
    /\ phase' = "open"
    /\ UNCHANGED <<marker, markerId, markerCheck, store, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

\* The stored key is missing or is not the one the marker names: refuse, write nothing.
Refuse ==
    /\ phase = "opening"
    /\ \/ /\ marker = "active"
          /\ StoreAt # markerCheck
          /\ ~(BadMode = "regenerate" /\ StoreAt = NoKey)
       \/ /\ marker # "active"
          /\ AnyWrapped
          /\ BadMode # "remint"
    /\ phase' = "refused"
    /\ refusedWith' = StoreAt
    /\ UNCHANGED <<marker, markerId, markerCheck, store, files, staged, resealed, exposed, usedIds, firstCheck, savedId, savedCheck>>

\* Reversed witness: a missing key is silently replaced and the marker rewritten (the seat keys are lost).
Regenerate(k) ==
    /\ BadMode = "regenerate"
    /\ phase = "opening"
    /\ marker = "active"
    /\ StoreAt = NoKey
    /\ k \notin UsedKeys
    /\ store' = [store EXCEPT ![markerId] = k]
    /\ markerCheck' = k
    /\ UNCHANGED <<phase, marker, markerId, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

\* A crash, or a failed write that ends the pass (the code returns at once), or an orderly close.
Close ==
    /\ phase \in {"opening", "open"}
    /\ phase' = "closed"
    /\ UNCHANGED <<marker, markerId, markerCheck, store, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

CreateSeat(s) ==
    /\ phase = "open"
    /\ files[s] = "absent"
    /\ files' = [files EXCEPT ![s] = markerCheck]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, store, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

\* The environment: the stored key is lost, a wrong one put in its place, or the right one restored.
Lose ==
    /\ marker = "active"
    /\ store[markerId] # NoKey
    /\ store' = [store EXCEPT ![markerId] = NoKey]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

PutWrong ==
    /\ marker = "active"
    /\ store[markerId] # WrongKey
    /\ store' = [store EXCEPT ![markerId] = WrongKey]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

Restore ==
    /\ marker = "active"
    /\ store[markerId] # markerCheck
    /\ store' = [store EXCEPT ![markerId] = markerCheck]
    /\ UNCHANGED <<phase, marker, markerId, markerCheck, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

\* The environment: the marker file is lost while the server is down (a partial restore), or put back.
LoseMarker ==
    /\ phase = "closed"
    /\ marker = "active"
    /\ savedId' = markerId
    /\ savedCheck' = markerCheck
    /\ marker' = "absent"
    /\ markerId' = NoId
    /\ markerCheck' = NoKey
    /\ UNCHANGED <<phase, store, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith>>

RestoreMarker ==
    /\ phase \in {"closed", "refused"}
    /\ marker = "absent"
    /\ savedId # NoId
    /\ marker' = "active"
    /\ markerId' = savedId
    /\ markerCheck' = savedCheck
    /\ savedId' = NoId
    /\ savedCheck' = NoKey
    /\ UNCHANGED <<phase, store, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith>>

LeaseOutcome == IF marker # "active" THEN "plain" ELSE IF StoreAt = markerCheck THEN "wrapped" ELSE "refused"

Lease ==
    /\ LeaseOutcome \in {"plain", "wrapped", "refused"}
    /\ UNCHANGED vars

\* Reversed witness: a lease that finds the key missing makes a new one, beside a server that has the vault open.
LeaseRegenerates(k) ==
    /\ BadMode = "leaseregenerates"
    /\ marker = "active"
    /\ StoreAt = NoKey
    /\ k \notin UsedKeys
    /\ store' = [store EXCEPT ![markerId] = k]
    /\ markerCheck' = k
    /\ UNCHANGED <<phase, marker, markerId, files, staged, resealed, exposed, usedIds, firstCheck, refusedWith, savedId, savedCheck>>

Next ==
    \/ Begin
    \/ Lease
    \/ \E k \in Keys : LeaseRegenerates(k)
    \/ \E id \in Ids : WritePending(id)
    \/ \E k \in Keys : AddKey(k)
    \/ Activate
    \/ \E s \in Seats : StageRekey(s)
    \/ \E s \in Seats : SealSeat(s) \/ NameSeat(s) \/ Unstage(s)
    \/ \E s \in Seats : WrapOne(s)
    \/ Opened
    \/ Refuse
    \/ \E k \in Keys : Regenerate(k)
    \/ Close
    \/ \E s \in Seats : CreateSeat(s)
    \/ Lose
    \/ PutWrong
    \/ Restore
    \/ LoseMarker
    \/ RestoreMarker

Spec == Init /\ [][Next]_vars

(***************************************************************************)
(* Invariants                                                              *)
(***************************************************************************)

\* A wrapped seat key exists only under an active marker, and only under the key that marker names (or, while the
\* environment has taken the marker away, under the key the lost marker named).
WrappedOnlyUnderActive ==
    \A s \in Seats : files[s] \in Keys =>
        \/ marker = "active" /\ files[s] = markerCheck
        \/ marker = "absent" /\ files[s] = savedCheck

\* And so for a staged seat key: finished later, it is under the vault's own key.
StagedOnlyUnderActive ==
    \A s \in Seats : staged[s] # NoKey =>
        /\ files[s] = "plain"
        /\ \/ marker = "active" /\ staged[s] = markerCheck
           \/ marker = "absent" /\ staged[s] = savedCheck

\* An active marker never changes its key: a missing key is refused, never made again. Per id: a marker lost before
\* any seat key was wrapped under it (a crash between Activate and the first WrapOne, then a partial restore) is
\* rightly followed by a new id and key, as nothing is sealed under the old one (WritePending's guard; the remint
\* witness breaks that guard and WrappedOnlyUnderActive refuses it).
CheckNeverChanges ==
    marker = "active" => markerCheck = firstCheck[markerId]

\* An open vault has no plaintext seat key left.
OpenMeansWrapped ==
    phase = "open" => \A s \in Seats : files[s] # "plain"

\* Once a seat's vault file is sealed to its new identity, that identity's key is staged or in the key file: at no
\* moment does the seat have secrets no key on disk opens.
SeatAlwaysOpens ==
    \A s \in Seats : resealed[s] # "no" => staged[s] # NoKey \/ s \notin exposed

\* An open vault has no identity that was ever on disk in plaintext: the key in an old backup opens nothing written
\* from here on.
OpenMeansRekeyed ==
    phase = "open" => exposed = {}

\* A refusal has a cause: when the open was refused, the stored key was missing or wrong (the environment may
\* restore it afterwards; the vault stays refused until it is opened again).
RefusedHasCause ==
    phase = "refused" =>
        \/ marker = "active" /\ refusedWith # markerCheck
        \/ marker = "absent" /\ AnyWrapped

\* Every wrapped seat key opens with the stored key, unless the environment took it away.
WrappedKeyRecoverable ==
    (marker = "active" /\ StoreAt = markerCheck) => \A s \in Seats : files[s] \in Keys => files[s] = StoreAt
=============================================================================
