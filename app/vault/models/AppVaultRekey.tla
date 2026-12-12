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
(* KeyNeverLost: the live seat file always opens with the local key, or a  *)
(* pending intent with both staged files will install the staged key.     *)
(*                                                                         *)
(* BadMode reproduces the three key-loss paths fixed in #1752:             *)
(*   "abortafterrename"  a failed fsync after the seat rename aborts and   *)
(*                       deletes the intent and the staged key;            *)
(*   "unlistedsweep"     an unlistable intents/ reads as empty and the     *)
(*                       orphan sweep deletes the staged key;              *)
(*   "stalerecipient"    a write reads the recipient, then rolls a pending *)
(*                       rekey forward, then seals to the old recipient.   *)
(***************************************************************************)
EXTENDS TLC

CONSTANT BadMode
ASSUME BadMode \in {"none", "abortafterrename", "unlistedsweep", "stalerecipient"}

VARIABLES seat, key, reg, sNv2, sKey, intent, pc, listOk

vars == <<seat, key, reg, sNv2, sKey, intent, pc, listOk>>
Keys == {"old", "new"}
Steps == {"idle", "staged", "intent", "renamed", "seatdone", "regdone", "keydone", "done"}

TypeOK ==
    /\ seat \in Keys /\ key \in Keys /\ reg \in Keys
    /\ sNv2 \in BOOLEAN /\ sKey \in BOOLEAN /\ intent \in BOOLEAN
    /\ pc \in Steps /\ listOk \in BOOLEAN

Init ==
    /\ seat = "old" /\ key = "old" /\ reg = "old"
    /\ sNv2 = FALSE /\ sKey = FALSE /\ intent = FALSE
    /\ pc = "idle" /\ listOk = TRUE

Running == pc \notin {"idle", "done"}

\* 1. Stage the new seat file and the new key beside the live ones.
Stage ==
    /\ pc = "idle"
    /\ sNv2' = TRUE /\ sKey' = TRUE /\ pc' = "staged"
    /\ UNCHANGED <<seat, key, reg, intent, listOk>>

\* A failure while staging, before any intent: the staged files are removed.
StageFail ==
    /\ pc = "idle"
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, intent, listOk>>

\* 2. The durable commit intent.
WriteIntent ==
    /\ pc = "staged"
    /\ intent' = TRUE /\ pc' = "intent"
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, listOk>>

\* The intent write fails: staged files removed, the intent may or may not have landed.
IntentFail ==
    /\ pc = "staged"
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ pc' = "done"
    /\ intent' \in BOOLEAN
    /\ UNCHANGED <<seat, key, reg, listOk>>

\* 3a. The seat rename fails: the live seat file is untouched, so the rekey is rolled back.
SeatRenameFail ==
    /\ pc = "intent"
    /\ intent' = FALSE /\ sNv2' = FALSE /\ sKey' = FALSE /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, listOk>>

\* 3b. The seat rename succeeds: the live file is sealed to the new key.
SeatRename ==
    /\ pc = "intent"
    /\ seat' = "new" /\ pc' = "renamed"
    /\ UNCHANGED <<key, reg, sNv2, sKey, intent, listOk>>

\* 3c. The directory fsync after the rename fails. Committed: keep everything (fixed), or abort (the bug).
SeatSyncFail ==
    /\ pc = "renamed"
    /\ pc' = "done"
    /\ IF BadMode = "abortafterrename"
         THEN intent' = FALSE /\ sNv2' = FALSE /\ sKey' = FALSE
         ELSE UNCHANGED <<intent, sNv2, sKey>>
    /\ UNCHANGED <<seat, key, reg, listOk>>

SeatSync ==
    /\ pc = "renamed"
    /\ pc' = "seatdone"
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, listOk>>

\* 4. Registry, then 5. key; either may fail, keeping the intent and staged files.
Registry ==
    /\ pc = "seatdone"
    /\ reg' = "new" /\ pc' = "regdone"
    /\ UNCHANGED <<seat, key, sNv2, sKey, intent, listOk>>

ReplaceKey ==
    /\ pc = "regdone"
    /\ key' = "new" /\ pc' = "keydone"
    /\ UNCHANGED <<seat, reg, sNv2, sKey, intent, listOk>>

LateFail ==
    /\ pc \in {"seatdone", "regdone"}
    /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, listOk>>

\* 6. Cleanup once the key is replaced.
Cleanup ==
    /\ pc = "keydone"
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ intent' = FALSE /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, listOk>>

\* The process dies anywhere; the files stay as they are.
Crash ==
    /\ Running
    /\ pc' = "done"
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, listOk>>

\* The intents directory becomes unlistable (EACCES, EMFILE, EIO) or listable again.
ToggleList ==
    /\ listOk' = ~listOk
    /\ UNCHANGED <<seat, key, reg, sNv2, sKey, intent, pc>>

\* Recovery as recover_intents performs it, given a complete listing.
RecoverSeat(s) == IF intent /\ sNv2 /\ sKey THEN "new" ELSE s
Recovered ==
    /\ seat' = RecoverSeat(seat)
    /\ reg' = IF intent /\ sNv2 /\ sKey THEN "new" ELSE reg
    /\ key' = IF intent /\ sNv2 /\ sKey THEN "new" ELSE key
    /\ sNv2' = FALSE /\ sKey' = FALSE /\ intent' = FALSE

\* load() in a fresh process.
Load ==
    /\ ~Running
    /\ IF listOk
         THEN Recovered
         ELSE IF BadMode = "unlistedsweep"
           THEN /\ sNv2' = FALSE /\ sKey' = FALSE   \* the listing error swallowed, the sweep runs
                /\ UNCHANGED <<seat, key, reg, intent>>
           ELSE UNCHANGED <<seat, key, reg, sNv2, sKey, intent>>  \* the load fails, nothing deleted
    /\ UNCHANGED <<pc, listOk>>

\* A write (accept_secret) in the failed process: it settles a pending intent, then seals the payload to the
\* registry's recipient. The bug read the recipient before settling.
Write ==
    /\ pc = "done"
    /\ listOk
    /\ LET fwd == intent /\ sNv2 /\ sKey IN
         /\ reg' = IF fwd THEN "new" ELSE reg
         /\ key' = IF fwd THEN "new" ELSE key
         /\ sNv2' = FALSE /\ sKey' = FALSE /\ intent' = FALSE
         /\ seat' = IF BadMode = "stalerecipient"
                      THEN reg                          \* sealed to the recipient read before settling
                      ELSE IF fwd THEN "new" ELSE seat  \* settled; then sealed to the settled recipient
    /\ UNCHANGED <<pc, listOk>>

Next ==
    \/ Stage \/ StageFail \/ WriteIntent \/ IntentFail
    \/ SeatRenameFail \/ SeatRename \/ SeatSyncFail \/ SeatSync
    \/ Registry \/ ReplaceKey \/ LateFail \/ Cleanup
    \/ Crash \/ ToggleList \/ Load \/ Write

Spec == Init /\ [][Next]_vars

\* The live seat file opens with the local key, or a pending intent will install the staged key that opens it.
KeyNeverLost ==
    \/ seat = key
    \/ (intent /\ sNv2 /\ sKey /\ seat = "new")
=============================================================================
