---------------------------- MODULE BrokerCopy ----------------------------
EXTENDS Naturals
(* 0 = prior destination or absent, 1 = full replacement, 2 = partial file.
   Steps are create, first chunk, sync data, rename, sync directory. Until
   directory sync a restart may select either side of an atomic rename. *)
CONSTANT InPlace
VARIABLES phase, visible, durable, acked
vars == <<phase, visible, durable, acked>>

Init == /\ phase = 0 /\ visible = 0 /\ durable = 0 /\ acked = FALSE
Advance ==
    /\ phase < 5
    /\ phase' = phase + 1
    /\ visible' = IF phase' >= 4 THEN 1 ELSE IF InPlace THEN 2 ELSE 0
    /\ durable' = IF phase' = 5 THEN 1 ELSE durable
    /\ acked' = (phase' = 5)
Crash ==
    /\ phase <= 5
    /\ phase' = 6
    /\ visible' \in {visible, durable}
    /\ durable' = visible'
    /\ UNCHANGED acked
Next == Advance \/ Crash \/ (phase = 6 /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
Recovered == phase = 6 => (visible \in {0, 1} /\ (acked => visible = 1))
=============================================================================
