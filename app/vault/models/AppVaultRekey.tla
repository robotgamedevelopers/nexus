---------------------------- MODULE AppVaultRekey ----------------------------
(***************************************************************************)
(* Crash and I/O-failure safety of VaultStore::rekey_seat and its          *)
(* recovery in load() (recover_intents), audit r2 vault (#1752).           *)
(*                                                                         *)
(* One seat is rekeyed from key "old" to key "new" with update_local_key.  *)
(* Disk: the key the live seat file is sealed to (seat), the local key     *)
(* file (key), the registry's recipient (reg), the staged seat file, the  *)
(* staged key and the commit intent. The rekey runs stage -> intent ->     *)
(* seat rename -> directory fsync -> registry -> key -> cleanup; any step  *)
(* can fail and the process can crash anywhere. A later load (a fresh      *)
(* process) rolls forward from an intent with both staged files, rolls     *)
(* back an intent missing one, then sweeps orphan staged files; the        *)
(* intents directory may be unlistable. A write in the failed process      *)
(* settles a pending intent first.                                          *)
(*                                                                         *)
(* A second store (another process on the same vault root) acts at any    *)
(* point, between any two steps of the rekey: it writes to another seat    *)
(* (settling that seat's intent) or loads, which settles intents of seats  *)
(* it can lock and sweeps orphan staged files under the vault-wide staging *)
(* lock, held by the rekey from staging until its intent is durable.       *)
(*                                                                         *)
(* This is an abstract, hand-written model of the protocol. It is not      *)
(* trace-bound: no walk of vault_seat.cpp is checked against it (unlike    *)
(* AppVaultTrace), so it shows the protocol is sound, not that the code    *)
(* implements it; the unit tests in tests/vault_test.cpp cover the code.   *)
(*                                                                         *)
(* KeyNeverLost: the live seat file always opens with the local key, or a  *)
(* pending intent with both staged files will install the staged key.     *)
(*                                                                         *)
(* BadMode reproduces the three key-loss paths fixed in #1752:             *)
(*   "abortafterrename"  a failed fsync after the seat rename aborts and   *)
(*                       deletes the intent and the staged key;            *)
(*   "unlistedsweep"     an unlistable intents/ reads as empty and the     *)
(*                       orphan sweep deletes the staged key;              *)
(*   "stalerecipient"    a write reads the recipient, then rolls a pending *)
(*                       rekey forward, then seals to the old recipient;   *)
(*   "globalsweep"       the second store's write or load sweeps every     *)
(*                       intent-less staged file with no staging lock,     *)
(*                       taking an in-flight rekey's staged key.           *)
(***************************************************************************)
EXTENDS TLC

CONSTANT BadMode
ASSUME BadMode \in {"none", "abortafterrename", "unlistedsweep", "stalerecipient", "globalsweep"}

VARIABLES seat, key, reg, sNv2, sKey, intent, pc, listOk, staging

vars == <<seat, key, reg, sNv2, sKey, intent, pc, listOk, staging>>
Keys == {"old", "new"}
Steps == {"idle", "staged", "intent", "renamed", "seatdone", "regdone", "keydone", "done"}

TypeOK ==
    /\ seat \in Keys /\ key \in Keys /\ reg \in Keys
    /\ sNv2 \in BOOLEAN /\ sKey \in BOOLEAN /\ intent \in BOOLEAN
    /\ pc \in Steps /\ listOk \in BOOLEAN /\ staging \in BOOLEAN

Init ==
    /\ seat = "old" /\ key = "old" /\ reg = "old"
    /\ sNv2 = FALSE /\ sKey = FALSE /\ intent = FALSE
    /\ pc = "idle" /\ listOk = TRUE /\ staging = FALSE

Running == pc \notin {"idle", "done"}

\* 1. Stage the new seat file and the new key beside the live ones, holding the vault-wide staging lock.
Stage ==
    /\ pc = "idle" /\ ~staging
    /\ sNv2' = TRUE /\ sKey' = TRUE /\ pc' = "staged" /\ staging' = TRUE
    /\ UNCHANGED <<seat, key, reg, intent, listOk>>

\* A failure while staging, before any intent: the staged files are removed.
StageFail ==
    /\ pc = "idle"
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, intent, listOk, staging>>

\* 2. The durable commit intent; the staging lock is released once it is durable.
WriteIntent ==
    /\ pc = "staged"
    /\ intent' = TRUE /\ pc' = "intent" /\ staging' = FALSE
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, listOk>>

\* The intent write fails: staged files removed, the intent may or may not have landed.
IntentFail ==
    /\ pc = "staged"
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ pc' = "done" /\ staging' = FALSE
    /\ intent' \in BOOLEAN
    /\ UNCHANGED <<seat, key, reg, listOk>>

\* 3a. The seat rename fails: the live seat file is untouched, so the rekey is rolled back.
SeatRenameFail ==
    /\ pc = "intent"
    /\ intent' = FALSE /\ sNv2' = FALSE /\ sKey' = FALSE /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, listOk, staging>>

\* 3b. The seat rename succeeds: the live file is sealed to the new key.
SeatRename ==
    /\ pc = "intent"
    /\ seat' = "new" /\ pc' = "renamed"
    /\ UNCHANGED <<key, reg, sNv2, sKey, intent, listOk, staging>>

\* 3c. The directory fsync after the rename fails. Committed: keep everything (fixed), or abort (the bug).
SeatSyncFail ==
    /\ pc = "renamed"
    /\ pc' = "done"
    /\ IF BadMode = "abortafterrename"
         THEN intent' = FALSE /\ sNv2' = FALSE /\ sKey' = FALSE
         ELSE UNCHANGED <<intent, sNv2, sKey>>
    /\ UNCHANGED <<seat, key, reg, listOk, staging>>

SeatSync ==
    /\ pc = "renamed"
    /\ pc' = "seatdone"
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, listOk, staging>>

\* 4. Registry, then 5. key; either may fail, keeping the intent and staged files.
Registry ==
    /\ pc = "seatdone"
    /\ reg' = "new" /\ pc' = "regdone"
    /\ UNCHANGED <<seat, key, sNv2, sKey, intent, listOk, staging>>

ReplaceKey ==
    /\ pc = "regdone"
    /\ key' = "new" /\ pc' = "keydone"
    /\ UNCHANGED <<seat, reg, sNv2, sKey, intent, listOk, staging>>

LateFail ==
    /\ pc \in {"seatdone", "regdone"}
    /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, listOk, staging>>

\* 6. Cleanup once the key is replaced.
Cleanup ==
    /\ pc = "keydone"
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ intent' = FALSE /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, listOk, staging>>

\* The process dies anywhere; the files stay as they are and its locks are released.
Crash ==
    /\ Running
    /\ pc' = "done" /\ staging' = FALSE
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, listOk>>

\* The intents directory becomes unlistable (EACCES, EMFILE, EIO) or listable again.
ToggleList ==
    /\ listOk' = ~listOk
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, pc, staging>>

\* Settling the seat's intent, as recover_seat_intent does: forward with both staged files, else back.
Fwd == intent /\ sNv2 /\ sKey
Settled ==
    /\ seat' = IF Fwd THEN "new" ELSE seat
    /\ reg' = IF Fwd THEN "new" ELSE reg
    /\ key' = IF Fwd THEN "new" ELSE key
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ intent' = FALSE

\* The orphan sweep: staged files with no intent. Fixed: only under the staging lock. The bug: unconditionally.
Sweep ==
    IF ~intent /\ (BadMode = "globalsweep" \/ ~staging)
      THEN sNv2' = FALSE /\ sKey' = FALSE
      ELSE UNCHANGED <<sNv2, sKey>>

\* load() in this seat's store after it stopped (a fresh process): settles the intent, then sweeps.
Load ==
    /\ ~Running
    /\ IF listOk
         THEN Settled
         ELSE IF BadMode = "unlistedsweep"
           THEN /\ sNv2' = FALSE /\ sKey' = FALSE   \* the listing error swallowed, the sweep runs
                /\ UNCHANGED <<seat, key, reg, intent>>
           ELSE UNCHANGED <<seat, key, reg, sNv2, sKey, intent>>  \* the load fails, nothing deleted
    /\ UNCHANGED <<pc, listOk, staging>>

\* The second store, at any moment: it writes to another seat (settling that seat's intent only) or loads. A load
\* settles this seat's intent only when the rekeying store does not hold the seat lock (it is not running), then
\* sweeps. The bug ran the whole recovery, sweep included, on such a write as well.
OtherStore ==
    /\ listOk
    /\ \/ /\ ~Running                \* the seat lock is free: settle this seat's intent, then sweep
          /\ Settled
       \/ /\ Running                 \* the seat lock is held: leave the intent, sweep orphans
          /\ Sweep
          /\ UNCHANGED <<seat, key, reg, intent>>
    /\ UNCHANGED <<pc, listOk, staging>>

\* A write (accept_secret) in the failed process: it settles a pending intent, then seals the payload to the
\* registry's recipient. The bug read the recipient before settling.
Write ==
    /\ pc = "done"
    /\ listOk
    /\ reg' = IF Fwd THEN "new" ELSE reg
    /\ key' = IF Fwd THEN "new" ELSE key
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ intent' = FALSE
    /\ seat' = IF BadMode = "stalerecipient"
                 THEN reg                           \* sealed to the recipient read before settling
                 ELSE IF Fwd THEN "new" ELSE seat   \* settled; then sealed to the settled recipient
    /\ UNCHANGED <<pc, listOk, staging>>

Next ==
    \/ Stage \/ StageFail \/ WriteIntent \/ IntentFail
    \/ SeatRenameFail \/ SeatRename \/ SeatSyncFail \/ SeatSync
    \/ Registry \/ ReplaceKey \/ LateFail \/ Cleanup
    \/ Crash \/ ToggleList \/ Load \/ OtherStore \/ Write

Spec == Init /\ [][Next]_vars

\* The live seat file opens with the local key, or a pending intent will install the staged key that opens it.
KeyNeverLost ==
    \/ seat = key
    \/ (intent /\ sNv2 /\ sKey /\ seat = "new")
=============================================================================
