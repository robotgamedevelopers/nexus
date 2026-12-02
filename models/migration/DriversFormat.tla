--------------------------- MODULE DriversFormat ---------------------------
(***************************************************************************)
(* The drivers file against a switch of builds (src/server/build_manifest.h *)
(* driversRefusal, src/server/builds.cpp Run::driversCheck, docs/builds.md  *)
(* "The drivers file").                                                     *)
(*                                                                         *)
(* A build starts the lines of a drivers file up to its `drivers` format:   *)
(* 1 (every build before the one program's launcher, which states none):    *)
(* the Python launcher's lines; 2: also `nexus-server launch`. A build that *)
(* cannot start a line answers it with its usage and no hello, and every AI *)
(* on that line stops. So `builds current`, `builds back` and install's     *)
(* check (checkSwitch, then current) refuse a build that cannot start every *)
(* line of the file as it is; setup writes the file for the build current;  *)
(* the person may move a line back to the Python launcher at any time.      *)
(*                                                                         *)
(* Not modelled: the handover's own rollback (Builds::rollbackTo), which    *)
(* returns to the build that was serving when the handover began and is     *)
(* not checked; a person writing a `launch` line by hand under a build      *)
(* that cannot start it (their own edit, refused by nothing).               *)
(***************************************************************************)
EXTENDS Naturals, TLC

CONSTANTS
    Starts,     \* build -> the newest drivers format it starts (e.g. [b \in {1, 2} |-> b])
    MaxOps,     \* switches and writes
    Bug         \* "none", or "blind": a switch that does not read the file (the reversed witness)

\* The instances' builds: the one before the launcher, and this one.
TwoBuilds == (1 :> 1 @@ 2 :> 2)

Builds == DOMAIN Starts
Needs == {1, 2}

VARIABLES cur, prev, drivers, ops
vars == <<cur, prev, drivers, ops>>

Init ==
    /\ cur \in Builds
    /\ prev = 0
    /\ drivers = 1
    /\ ops = 0

\* The rule a switch keeps: the target starts every line of the file.
Startable(b) == Bug = "blind" \/ Starts[b] >= drivers

\* builds current <b>, and install (checkSwitch, then current).
Current(b) ==
    /\ ops < MaxOps
    /\ b # cur
    /\ Startable(b)
    /\ prev' = cur
    /\ cur' = b
    /\ ops' = ops + 1
    /\ UNCHANGED drivers

\* builds back.
Back ==
    /\ ops < MaxOps
    /\ prev # 0
    /\ Startable(prev)
    /\ cur' = prev
    /\ prev' = cur
    /\ ops' = ops + 1
    /\ UNCHANGED drivers

\* setup writes the file for the build current; the person moves lines back to the Python launcher.
Write(n) ==
    /\ ops < MaxOps
    /\ n # drivers
    /\ n = 1 \/ Starts[cur] >= n
    /\ drivers' = n
    /\ ops' = ops + 1
    /\ UNCHANGED <<cur, prev>>

Next ==
    \/ \E b \in Builds : Current(b)
    \/ Back
    \/ \E n \in Needs : Write(n)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ cur \in Builds
    /\ prev \in Builds \cup {0}
    /\ drivers \in Needs
    /\ ops \in 0..MaxOps

\* The build current starts every line of the drivers file: no switch stops an AI.
CurStartsDrivers == Starts[cur] >= drivers

=============================================================================
