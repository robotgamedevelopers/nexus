------------------------------ MODULE WindowClaim ------------------------------
(***************************************************************************)
(* One window's commands, and the links it may say them on: app/sync/      *)
(* window_claims.h with ServerSync's claim (server_sync.cpp                *)
(* check_and_bind_connection_unlocked). The window has one client_id and   *)
(* epoch whatever link it is on; each link has a ServerSync of its own on  *)
(* the one store, which keeps the last command it ran for the id (mem) and *)
(* writes it with the command's effect (rec).                              *)
(*                                                                         *)
(* A window that comes back says its commands again from the first on a new *)
(* link while the old one may still be there. The claim ends the old link  *)
(* and reads rec again.                                                    *)
(*                                                                         *)
(*   live    the links there are      holder  the one that speaks, 0 none  *)
(*   said    commands said on a link  mem     its ServerSync's last run    *)
(*   rec     the store's last run     ran     how often each command ran   *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Links, Cmds, Fault     \* Fault: "none", "no_reload", "no_end"

VARIABLES live, holder, said, mem, rec, ran

vars == <<live, holder, said, mem, rec, ran>>

Init ==
    /\ live = {} /\ holder = 0 /\ rec = 0
    /\ said = [l \in Links |-> 0] /\ mem = [l \in Links |-> 0]
    /\ ran = [c \in 1 .. Cmds |-> 0]

\* A ServerSync reads the record when it starts.
Attach(l) ==
    /\ l \notin live
    /\ live' = live \cup {l}
    /\ said' = [said EXCEPT ![l] = 0] /\ mem' = [mem EXCEPT ![l] = rec]
    /\ UNCHANGED <<holder, rec, ran>>

Leave(l) ==
    /\ l \in live
    /\ live' = live \ {l}
    /\ holder' = IF holder = l THEN 0 ELSE holder
    /\ UNCHANGED <<said, mem, rec, ran>>

\* The next command on link l: the claim, when l does not hold the id, and then the command, run or answered from mem.
Say(l) ==
    /\ l \in live /\ said[l] < Cmds
    /\ LET c == said[l] + 1
           known == IF holder = l \/ Fault = "no_reload" THEN mem[l] ELSE rec
           runs == c > known
       IN /\ said' = [said EXCEPT ![l] = c]
          /\ ran' = IF runs THEN [ran EXCEPT ![c] = @ + 1] ELSE ran
          /\ rec' = IF runs THEN c ELSE rec
          /\ mem' = [mem EXCEPT ![l] = IF runs THEN c ELSE known]
    /\ holder' = IF Fault = "no_end" /\ holder # 0 THEN holder ELSE l
    /\ live' = IF holder \in {0, l} \/ Fault = "no_end" THEN live ELSE live \ {holder}

Next == \E l \in Links : Attach(l) \/ Leave(l) \/ Say(l)
Spec == Init /\ [][Next]_vars

AtMostOnce == \A c \in 1 .. Cmds : ran[c] <= 1
HolderLives == holder # 0 => holder \in live
=============================================================================
