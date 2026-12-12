---------------------------- MODULE BrokerCopy ----------------------------
EXTENDS Naturals
(* 0 = prior destination or absent, 1 = full replacement, 2 = partial file.
   Steps are create, first chunk, sync data, rename, sync publication and acknowledge.
   Publishing before the data sync can expose a partial file after a crash.
   Until publication sync a restart may select either side of the rename.
   On Windows the observed final barrier is a flush of the renamed handle,
   not a guarantee of POSIX directory durability. *)
CONSTANTS InPlace, DataFirst, SyncPublication
VARIABLES phase, visible, dataSynced, publicationSynced, acked
vars == <<phase, visible, dataSynced, publicationSynced, acked>>

Init == /\ phase = 0 /\ visible = 0 /\ acked = FALSE
        /\ dataSynced = FALSE /\ publicationSynced = FALSE
Advance ==
    /\ phase < 5
    /\ phase' = phase + 1
    /\ visible' = IF phase' >= 4 THEN 1 ELSE IF InPlace THEN 2 ELSE 0
    /\ dataSynced' = (phase' >= 3 /\ DataFirst)
    /\ publicationSynced' = (phase' = 5 /\ SyncPublication)
    /\ acked' = (phase' = 5)
Crash ==
    /\ phase <= 5
    /\ phase' = 6
    /\ visible' \in (IF visible = 1 /\ ~dataSynced THEN {0, 1, 2}
                     ELSE IF publicationSynced THEN {visible} ELSE {0, visible})
    /\ UNCHANGED <<dataSynced, publicationSynced, acked>>
Next == Advance \/ Crash \/ (phase = 6 /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
Recovered == phase = 6 => (visible \in {0, 1} /\ (acked => visible = 1))
=============================================================================
