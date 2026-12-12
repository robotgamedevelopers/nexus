-------------------------- MODULE DeviceKeyMigration --------------------------
(***************************************************************************)
(* Where the iOS device's ssh key is kept (src/link/device_key_store.h,    *)
(* keepDeviceKey; roadmap t-edge-4): in the Keychain, this device only,    *)
(* and no longer in the file `ssh-key` in the client home. A key an older  *)
(* build left in that file is moved, the SAME key, because every server    *)
(* that took the device's public line has pinned it.                       *)
(*                                                                         *)
(* One pass of the code, a step each, in its order: readkc (the store's    *)
(* item, or a failure if the store cannot be read), readfile, make (only   *)
(* with neither), add (only when the store had none; never over an item),  *)
(* readback (the store must give back the key just added), remove (the     *)
(* file, only once the store's copy matched), then done (the key is used:  *)
(* every server it reaches may pin it) or fail. The app may end between    *)
(* any two steps (Crash); the Keychain may lock and unlock at any time     *)
(* (Lock, Unlock); an add may say yes and keep nothing (its loss), or fail *)
(* with the store unlocked and empty (a refusal); a file may not go when  *)
(* removed (the pass goes on, and the next tries again).                   *)
(*                                                                         *)
(* Keys are numbers: 0 is none, 1 the old file's, 2 on the ones the code   *)
(* makes. `pinned` is every key a pass has handed to the link: the keys    *)
(* the servers may hold.                                                   *)
(*                                                                         *)
(* Safety: one key is ever used (OneKey); a key used is always kept, in    *)
(* the file or the store (KeyKept); a key is made only when there is none  *)
(* anywhere (NeverMakeOverKey); the store's item is never written over     *)
(* (StoreNeverOverwritten); the file goes only when the store holds its    *)
(* key (FileGoesOnlyVerified). Liveness: with the app ending, the store    *)
(* locking and losing adds only finitely often, the key ends in the store  *)
(* alone, the file gone, and it is the key used (Migrates).                *)
(*                                                                         *)
(* Reversed witnesses (witnesses/WDeviceKey*.cfg): a store failure taken   *)
(* for an empty store (FailLoud = FALSE) makes a key over the one kept     *)
(* (NeverMakeOverKey); a file removed without reading the store's copy     *)
(* back (VerifyAfterAdd = FALSE) loses the key when the add was lost       *)
(* (KeyKept).                                                              *)
(*                                                                         *)
(* Bound to the code by DeviceKeyMigrationTrace.tla, over the traces of    *)
(* tests/model/device_key_walk.cpp.                                        *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    MaxCrashes,      \* times the app may end inside a pass
    MaxLocks,        \* times the Keychain may lock
    MaxLosses,       \* adds that say yes and keep nothing
    MaxRefusals,     \* adds that fail with the store unlocked and empty (any other Keychain error)
    MaxStuck,        \* removes of the file that fail
    MaxKey,          \* the largest key number the code may make (a bound on the state space)
    FailLoud,        \* TRUE: a store that cannot be read stops the pass (the code); FALSE: taken for empty (a witness)
    VerifyAfterAdd   \* TRUE: the store's copy is read back before the file goes (the code); FALSE: not (a witness)

VARIABLES file, kc, up, pinned, pc, s, f, k, nextKey, crashes, locks, losses, stuck, refusals

vars == <<file, kc, up, pinned, pc, s, f, k, nextKey, crashes, locks, losses, stuck, refusals>>
env == <<crashes, locks, losses, stuck, refusals>>

Keys == 0..MaxKey
Pcs == {"idle", "readkc", "readfile", "make", "add", "readback", "remove", "done", "fail"}

TypeOK ==
    /\ file \in Keys /\ kc \in Keys /\ up \in BOOLEAN /\ pinned \subseteq Keys \ {0}
    /\ pc \in Pcs /\ s \in Keys /\ f \in Keys /\ k \in Keys /\ nextKey \in 2..MaxKey
    /\ crashes \in 0..MaxCrashes /\ locks \in 0..MaxLocks /\ losses \in 0..MaxLosses /\ stuck \in 0..MaxStuck
    /\ refusals \in 0..MaxRefusals

\* A fresh install (no file, nothing used yet), or an older build's: its file, whose key the servers may hold.
Init ==
    /\ file \in {0, 1}
    /\ kc = 0
    /\ up \in BOOLEAN
    /\ pinned = IF file = 1 THEN {1} ELSE {}
    /\ pc = "idle" /\ s = 0 /\ f = 0 /\ k = 0
    /\ nextKey = 2
    /\ crashes = 0 /\ locks = 0 /\ losses = 0 /\ stuck = 0 /\ refusals = 0

\* The key the pass adds: the file's, or the one it made.
Adding == IF f # 0 THEN f ELSE k

Start ==
    /\ pc = "idle"
    /\ pc' = "readkc" /\ s' = 0 /\ f' = 0 /\ k' = 0
    /\ UNCHANGED <<file, kc, up, pinned, nextKey, env>>

ReadKc ==
    /\ pc = "readkc"
    /\ IF up THEN s' = kc /\ pc' = "readfile"
       ELSE IF FailLoud THEN pc' = "fail" /\ UNCHANGED s
       ELSE s' = 0 /\ pc' = "readfile"
    /\ UNCHANGED <<file, kc, up, pinned, f, k, nextKey, env>>

ReadFile ==
    /\ pc = "readfile"
    /\ f' = file
    /\ pc' = IF file # 0 THEN (IF s = 0 THEN "add" ELSE IF s = file THEN "remove" ELSE "fail")
             ELSE IF s # 0 THEN "done" ELSE "make"
    /\ UNCHANGED <<file, kc, up, pinned, s, k, nextKey, env>>

Make ==
    /\ pc = "make"
    /\ k' = nextKey
    /\ nextKey' = IF nextKey < MaxKey THEN nextKey + 1 ELSE nextKey
    /\ pc' = "add"
    /\ UNCHANGED <<file, kc, up, pinned, s, f, env>>

\* After an add the code says yes to: the read back, or (a witness) straight on.
AfterAdd == IF VerifyAfterAdd THEN "readback" ELSE IF f # 0 THEN "remove" ELSE "done"

Add ==
    /\ pc = "add"
    /\ IF ~up \/ kc # 0
       THEN pc' = "fail" /\ UNCHANGED <<kc, s, losses, refusals>>
       ELSE \/ kc' = Adding /\ pc' = AfterAdd /\ s' = Adding /\ UNCHANGED <<losses, refusals>>
            \/ losses < MaxLosses /\ losses' = losses + 1 /\ pc' = AfterAdd /\ s' = Adding
               /\ UNCHANGED <<kc, refusals>>
            \/ refusals < MaxRefusals /\ refusals' = refusals + 1 /\ pc' = "fail" /\ UNCHANGED <<kc, s, losses>>
    /\ UNCHANGED <<file, up, pinned, f, k, nextKey, crashes, locks, stuck>>

ReadBack ==
    /\ pc = "readback"
    /\ IF up /\ kc = Adding
       THEN s' = kc /\ pc' = IF f # 0 THEN "remove" ELSE "done"
       ELSE pc' = "fail" /\ UNCHANGED s
    /\ UNCHANGED <<file, kc, up, pinned, f, k, nextKey, env>>

Remove ==
    /\ pc = "remove"
    /\ pc' = "done"
    /\ \/ file' = 0 /\ UNCHANGED stuck
       \/ stuck < MaxStuck /\ stuck' = stuck + 1 /\ UNCHANGED file
    /\ UNCHANGED <<kc, up, pinned, s, f, k, nextKey, crashes, locks, losses, refusals>>

Done ==
    /\ pc = "done"
    /\ pinned' = pinned \cup {s}
    /\ pc' = "idle"
    /\ UNCHANGED <<file, kc, up, s, f, k, nextKey, env>>

Fail ==
    /\ pc = "fail"
    /\ pc' = "idle"
    /\ UNCHANGED <<file, kc, up, pinned, s, f, k, nextKey, env>>

\* The app ends inside a pass: what it read and made is gone; the file and the store stay.
Crash ==
    /\ pc # "idle"
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ pc' = "idle"
    /\ UNCHANGED <<file, kc, up, pinned, s, f, k, nextKey, locks, losses, stuck, refusals>>

Lock ==
    /\ up /\ locks < MaxLocks
    /\ up' = FALSE /\ locks' = locks + 1
    /\ UNCHANGED <<file, kc, pinned, pc, s, f, k, nextKey, crashes, losses, stuck, refusals>>

Unlock ==
    /\ ~up
    /\ up' = TRUE
    /\ UNCHANGED <<file, kc, pinned, pc, s, f, k, nextKey, env>>

CodeStep == Start \/ ReadKc \/ ReadFile \/ Make \/ Add \/ ReadBack \/ Remove \/ Done \/ Fail

Next == CodeStep \/ Crash \/ Lock \/ Unlock

\* The app keeps dialling (the link's redial), and the person unlocks the device in time.
Spec == Init /\ [][Next]_vars /\ WF_vars(CodeStep) /\ WF_vars(Unlock)

OneKey == Cardinality(pinned) <= 1
KeyKept == \A p \in pinned : p = file \/ p = kc
NeverMakeOverKey == pc = "make" => file = 0 /\ kc = 0
StoreNeverOverwritten == [][kc # 0 => kc' = kc]_vars
FileGoesOnlyVerified == [][(file # 0 /\ file' = 0) => kc = file]_vars
Migrates == <>[](file = 0 /\ kc # 0 /\ pinned = {kc})
=============================================================================
