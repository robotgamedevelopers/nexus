------------------------------- MODULE SshCall -------------------------------
\* One nexus_ssh call run inside nexus-server as the calling AI (src/server/ssh_run.h runSshCall; docs/ai-users.md
\* "ssh"): the life of the call's own folder and of its per-call ssh-agent, which holds the AI's one key.
\*
\* A call is begun for an action (run, copy_to or copy_from) and goes through its steps in the code's order: the
\* folder made, the known_hosts placed, the agent started, the key loaded, its public half read, (copy_to) the file
\* staged, the transfer run, (copy_from, after an exit of 0) the file delivered; then the agent stopped and the folder
\* removed. Any step may fail. A failed step goes to the stop, never past it, so that:
\*
\*   - the key is loaded only into an agent that runs, in a folder that is there (KeyInAgent, AgentInFolder);
\*   - the transfer runs only with the key loaded (TransferWithKey);
\*   - a call that is over has no agent running, no folder left and no key loaded (CleanEnd), on every path;
\*   - a file is delivered only after a copy_from's transfer (DeliverAfterTransfer);
\*   - every call ends (Ends).
\*
\* Fault "early_end" is the reversed witness (witnesses/WSshCallEarlyEnd.cfg): a failed step ends the call at once,
\* with nothing undone; TLC finds a call over with its agent running. SshCallTrace.tla binds the code to this module.
EXTENDS Naturals, TLC

CONSTANT Fault

Actions == {"run", "copy_to", "copy_from"}
Phases == {"idle", "folder", "known", "agent", "key", "pub", "stage", "transfer", "deliver", "stop", "remove"}

VARIABLES action, pc, folder, agent, key, transferred, delivered

vars == <<action, pc, folder, agent, key, transferred, delivered>>

TypeOK ==
    /\ action \in Actions
    /\ pc \in Phases
    /\ folder \in {"none", "made", "removed"}
    /\ agent \in {"none", "running", "stopped"}
    /\ key \in {"none", "loaded"}
    /\ transferred \in BOOLEAN
    /\ delivered \in BOOLEAN

Init ==
    /\ action = "run" /\ pc = "idle" /\ folder = "none" /\ agent = "none" /\ key = "none"
    /\ transferred = FALSE /\ delivered = FALSE

\* Where a failed step goes: the stop. The fault: the call is over at once.
Failed == IF Fault = "early_end" THEN "idle" ELSE "stop"

Begin(a) ==
    /\ pc = "idle"
    /\ action' = a /\ pc' = "folder"
    /\ folder' = "none" /\ agent' = "none" /\ key' = "none" /\ transferred' = FALSE /\ delivered' = FALSE

\* The folder is made new, or not at all: a call that cannot make it has nothing to undo.
MakeFolder(ok) ==
    /\ pc = "folder"
    /\ folder' = IF ok THEN "made" ELSE folder
    /\ pc' = IF ok THEN "known" ELSE "idle"
    /\ UNCHANGED <<action, agent, key, transferred, delivered>>

PlaceKnown(ok) ==
    /\ pc = "known"
    /\ pc' = IF ok THEN "agent" ELSE Failed
    /\ UNCHANGED <<action, folder, agent, key, transferred, delivered>>

\* A start that fails may have started the process (its socket never came): it is stopped like any other.
StartAgent(ok, started) ==
    /\ pc = "agent"
    /\ ok => started
    /\ agent' = IF started THEN "running" ELSE agent
    /\ pc' = IF ok THEN "key" ELSE Failed
    /\ UNCHANGED <<action, folder, key, transferred, delivered>>

LoadKey(ok) ==
    /\ pc = "key"
    /\ key' = IF ok THEN "loaded" ELSE key
    /\ pc' = IF ok THEN "pub" ELSE Failed
    /\ UNCHANGED <<action, folder, agent, transferred, delivered>>

ReadPublicKey(ok) ==
    /\ pc = "pub"
    /\ pc' = IF ~ok THEN Failed ELSE IF action = "copy_to" THEN "stage" ELSE "transfer"
    /\ UNCHANGED <<action, folder, agent, key, transferred, delivered>>

Stage(ok) ==
    /\ pc = "stage"
    /\ pc' = IF ok THEN "transfer" ELSE Failed
    /\ UNCHANGED <<action, folder, agent, key, transferred, delivered>>

\* The transfer ran and exited (0 when `zero`): a copy_from that exited 0 goes on to deliver.
TransferRan(zero) ==
    /\ pc = "transfer"
    /\ transferred' = TRUE
    /\ pc' = IF zero /\ action = "copy_from" THEN "deliver" ELSE "stop"
    /\ UNCHANGED <<action, folder, agent, key, delivered>>

\* ssh could not be started at all.
TransferUnstarted ==
    /\ pc = "transfer"
    /\ pc' = Failed
    /\ UNCHANGED <<action, folder, agent, key, transferred, delivered>>

Deliver(ok) ==
    /\ pc = "deliver"
    /\ delivered' = ok
    /\ pc' = "stop"
    /\ UNCHANGED <<action, folder, agent, key, transferred>>

\* The agent stopped (if one runs), and the key with it.
Stop ==
    /\ pc = "stop"
    /\ agent' = IF agent = "running" THEN "stopped" ELSE agent
    /\ key' = "none"
    /\ pc' = "remove"
    /\ UNCHANGED <<action, folder, transferred, delivered>>

\* The folder removed, only once no agent runs on its socket.
Remove ==
    /\ pc = "remove"
    /\ agent # "running"
    /\ folder' = "removed"
    /\ pc' = "idle"
    /\ UNCHANGED <<action, agent, key, transferred, delivered>>

Next ==
    \/ \E a \in Actions : Begin(a)
    \/ \E ok \in BOOLEAN : MakeFolder(ok) \/ PlaceKnown(ok) \/ LoadKey(ok) \/ ReadPublicKey(ok) \/ Stage(ok)
                           \/ TransferRan(ok) \/ Deliver(ok)
    \/ \E ok, started \in BOOLEAN : StartAgent(ok, started)
    \/ TransferUnstarted \/ Stop \/ Remove

Spec == Init /\ [][Next]_vars /\ WF_vars(Next /\ pc # "idle")

KeyInAgent == key = "loaded" => agent = "running" /\ folder = "made"
AgentInFolder == agent = "running" => folder = "made"
TransferWithKey == pc = "transfer" => key = "loaded" /\ agent = "running" /\ folder = "made"
CleanEnd == pc = "idle" => agent # "running" /\ folder # "made" /\ key = "none"
DeliverAfterTransfer == delivered => transferred /\ action = "copy_from"

Ends == pc # "idle" ~> pc = "idle"
==============================================================================
