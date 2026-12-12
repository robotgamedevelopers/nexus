---------------------------- MODULE LaunchAuthority ----------------------------
(* Security audit X1: who decides what a driver session launches.
   A session's stored record (kind driver_session) can be rewritten by a writer the server does not control (before
   the fix: any caller of the engine RPC's store.put). The launch (which binary, as which AI, so admin or walled, and
   what the wall reaches) must come from the server's configuration at every start, never from the record, and a
   record that names another AI than the configured session's is quarantined, not grafted on.
   Bound to app/drivers/sessions.cpp: recover_from_store (Recover), create_or_update_session (Configure),
   start_driver (Start), LaunchAuthority (cfgAi / cfgBin), and tested by app_drivers_launch_authority.
   Fault "recordlaunch" is the code on origin/v2 954083897: Start takes binary and AI from the record. *)
EXTENDS Naturals

CONSTANTS Sessions, AIs, Admin, Fault

ASSUME Admin \in AIs
ASSUME Fault \in {"none", "recordlaunch", "graft"}

Bins == {"configured", "planted"}
None == "none"

VARIABLES
    cfgAi,      \* [s -> AIs \cup {None}]: the configuration's AI for s (None: s is not configured)
    recAi,      \* [s -> AIs \cup {None}]: the AI the stored record names (None: no record)
    recBin,     \* [s -> Bins \cup {None}]: the binary the stored record names
    loaded,     \* [s -> BOOLEAN]: the session is in the manager's memory
    configured, \* [s -> BOOLEAN]: its launch came from configuration in this process (launch_configured)
    launchedBin,   \* [s -> Bins \cup {None}]: what the running driver was launched from
    launchedAdmin, \* [s -> BOOLEAN]: the running driver runs unwalled as the admin seat
    launchedCfg    \* [s -> AIs \cup {None}]: the configuration's AI for s when its driver was launched

vars == <<cfgAi, recAi, recBin, loaded, configured, launchedBin, launchedAdmin, launchedCfg>>

TypeOK ==
    /\ cfgAi \in [Sessions -> AIs \cup {None}]
    /\ recAi \in [Sessions -> AIs \cup {None}]
    /\ recBin \in [Sessions -> Bins \cup {None}]
    /\ loaded \in [Sessions -> BOOLEAN]
    /\ configured \in [Sessions -> BOOLEAN]
    /\ launchedBin \in [Sessions -> Bins \cup {None}]
    /\ launchedAdmin \in [Sessions -> BOOLEAN]
    /\ launchedCfg \in [Sessions -> AIs \cup {None}]

Init ==
    /\ cfgAi \in [Sessions -> AIs \cup {None}]
    /\ recAi = [s \in Sessions |-> None]
    /\ recBin = [s \in Sessions |-> None]
    /\ loaded = [s \in Sessions |-> FALSE]
    /\ configured = [s \in Sessions |-> FALSE]
    /\ launchedBin = [s \in Sessions |-> None]
    /\ launchedAdmin = [s \in Sessions |-> FALSE]
    /\ launchedCfg = [s \in Sessions |-> None]

\* Any writer rewrites the record: any AI's name, any binary (the attacker).
Forge(s, a, b) ==
    /\ recAi' = [recAi EXCEPT ![s] = a]
    /\ recBin' = [recBin EXCEPT ![s] = b]
    /\ UNCHANGED <<cfgAi, loaded, configured, launchedBin, launchedAdmin, launchedCfg>>

\* The person edits the configuration (ais.json): a session is given to an AI or taken out.
EditConfig(s, a) ==
    /\ cfgAi' = [cfgAi EXCEPT ![s] = a]
    /\ UNCHANGED <<recAi, recBin, loaded, configured, launchedBin, launchedAdmin, launchedCfg>>

\* create_or_update_session from the configuration; the record written holds no binary. A loaded session of another AI
\* is refused (conflict).
Configure(s) ==
    /\ cfgAi[s] # None
    /\ (loaded[s] => recAi[s] = cfgAi[s])
    /\ loaded' = [loaded EXCEPT ![s] = TRUE]
    /\ configured' = [configured EXCEPT ![s] = TRUE]
    /\ recAi' = [recAi EXCEPT ![s] = cfgAi[s]]
    /\ recBin' = [recBin EXCEPT ![s] = None]
    /\ UNCHANGED <<cfgAi, launchedBin, launchedAdmin, launchedCfg>>

\* A restart: memory is lost, drivers end, every record is recovered; with the launch authority a record of another AI
\* than the configured one is quarantined.
Recover ==
    /\ \E s \in Sessions: recAi[s] # None
    /\ LET keep(s) == recAi[s] # None /\ (cfgAi[s] = None \/ cfgAi[s] = recAi[s] \/ Fault = "graft") IN
       /\ loaded' = [s \in Sessions |-> keep(s)]
       /\ configured' = [s \in Sessions |-> keep(s) /\ cfgAi[s] # None]
       /\ recAi' = [s \in Sessions |-> IF keep(s) THEN recAi[s] ELSE None]
       /\ recBin' = [s \in Sessions |-> IF keep(s) THEN recBin[s] ELSE None]
    /\ launchedBin' = [s \in Sessions |-> None]
    /\ launchedAdmin' = [s \in Sessions |-> FALSE]
    /\ launchedCfg' = [s \in Sessions |-> None]
    /\ UNCHANGED cfgAi

\* start_driver: asks the configuration now (refused when s is not in it, or names another AI than the session's);
\* admin is the seat registry's answer for the launching AI.
Start(s) ==
    /\ loaded[s]
    /\ launchedBin[s] = None
    /\ launchedCfg' = [launchedCfg EXCEPT ![s] = cfgAi[s]]
    /\ IF Fault = "recordlaunch"
          THEN /\ recBin[s] # None
               /\ launchedBin' = [launchedBin EXCEPT ![s] = recBin[s]]
               /\ launchedAdmin' = [launchedAdmin EXCEPT ![s] = (recAi[s] = Admin)]
          ELSE /\ cfgAi[s] # None
               /\ (cfgAi[s] = recAi[s] \/ Fault = "graft")
               /\ launchedBin' = [launchedBin EXCEPT ![s] = "configured"]
               /\ launchedAdmin' = [launchedAdmin EXCEPT ![s] =
                                        ((IF Fault = "graft" THEN recAi[s] ELSE cfgAi[s]) = Admin)]
    /\ UNCHANGED <<cfgAi, recAi, recBin, loaded, configured>>

Next ==
    \/ \E s \in Sessions, a \in AIs, b \in Bins: Forge(s, a, b)
    \/ \E s \in Sessions, a \in AIs \cup {None}: EditConfig(s, a)
    \/ \E s \in Sessions: Configure(s)
    \/ Recover
    \/ \E s \in Sessions: Start(s)

Spec == Init /\ [][Next]_vars

\* What runs was configured: a planted binary never starts.
NeverLaunchPlanted == \A s \in Sessions: launchedBin[s] # "planted"
\* Only a session the configuration gave to the admin AI runs as the admin seat.
AdminOnlyByConfig == \A s \in Sessions: launchedAdmin[s] => launchedCfg[s] = Admin
================================================================================
