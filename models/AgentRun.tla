------------------------------- MODULE AgentRun -------------------------------
\* A nexus_agent child run (drivers/rpc/nexus_rpc/agent_run.py supervise, finish and recover; agent_tool.py spawn,
\* status and cancel). spawn writes the run's record and starts its supervisor, a process of its own. The supervisor
\* marks the run placed, then puts the credential in a private home on the machine (the nexus server or a fleet
\* machine over ssh), starts the child, and waits for its end: its own exit (finished or failed), the AI's cancel (a
\* file the supervisor reads), the run's own limit (timed-out), or an error anywhere (failed). Every end goes through
\* cleaning: the private home, and the credential in it, removed. Only then is the run done.
\*
\* Glenn, 2026-12-09: "Make sure that all AIs on all harnesses are able to launch child agent models via nexus,
\* anywhere on our fleet (via ssh)". The rule for its credential: no credential is left on a machine after a run,
\* whatever ended it. DoneMeansClean holds that; WAgentRunCancelSkipsClean, a cancel that ended the run without its
\* cleanup, is rejected by it.
\*
\* The environment: the supervisor can die at any time (killed, the server restarted), and the machine can be out of
\* reach (a cleanup over ssh that does not connect). A cleanup that cannot reach the machine leaves the run cleaning,
\* never done; the supervisor then stops, and a later status call (Recover) finds the run without a live supervisor
\* and cleans it. A run marked placed before its credential is sent means a recovery never skips a credential that
\* may have landed (CredMeansPlaced).
EXTENDS Naturals, FiniteSets

CONSTANTS Runs

Outcomes == {"finished", "failed", "cancelled", "timed-out"}

VARIABLES
    phase,      \* each run: "idle" (not spawned), "starting", "running", "cleaning", "done"
    outcome,    \* each run's end, "none" until it has one
    placed,     \* the run's state says a credential may be on the machine (saved before it is sent)
    cred,       \* a credential of the run is on the machine
    asked,      \* the AI asked to cancel it (the cancel file)
    sup,        \* its supervisor is alive
    reachable   \* the machines can be reached for a cleanup

vars == <<phase, outcome, placed, cred, asked, sup, reachable>>

TypeOK ==
    /\ phase \in [Runs -> {"idle", "starting", "running", "cleaning", "done"}]
    /\ outcome \in [Runs -> Outcomes \cup {"none"}]
    /\ placed \in [Runs -> BOOLEAN] /\ cred \in [Runs -> BOOLEAN] /\ asked \in [Runs -> BOOLEAN]
    /\ sup \in [Runs -> BOOLEAN] /\ reachable \in BOOLEAN

Init ==
    /\ phase = [r \in Runs |-> "idle"] /\ outcome = [r \in Runs |-> "none"]
    /\ placed = [r \in Runs |-> FALSE] /\ cred = [r \in Runs |-> FALSE] /\ asked = [r \in Runs |-> FALSE]
    /\ sup = [r \in Runs |-> FALSE] /\ reachable \in BOOLEAN

\* spawn: the record written and the supervisor started (agent_tool.spawn, agent_run.launch).
Spawn(r) ==
    /\ phase[r] = "idle"
    /\ phase' = [phase EXCEPT ![r] = "starting"] /\ sup' = [sup EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<outcome, placed, cred, asked, reachable>>

\* run.save(placed=True), before the credential is read and sent.
MarkPlaced(r) ==
    /\ phase[r] = "starting" /\ sup[r] /\ ~placed[r]
    /\ placed' = [placed EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, cred, asked, sup, reachable>>

\* run.place: the private home made and the credential written into it (PLACE_SCRIPT).
Place(r) ==
    /\ phase[r] = "starting" /\ sup[r] /\ placed[r] /\ ~cred[r]
    /\ cred' = [cred EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, placed, asked, sup, reachable>>

\* deps.start: the child runs (RUN_SCRIPT), unless a cancel came first.
StartChild(r) ==
    /\ phase[r] = "starting" /\ sup[r] /\ cred[r] /\ ~asked[r]
    /\ phase' = [phase EXCEPT ![r] = "running"]
    /\ UNCHANGED <<outcome, placed, cred, asked, sup, reachable>>

\* Every end, as supervise's finally: the outcome set, then cleaning.
End(r, o) ==
    /\ phase' = [phase EXCEPT ![r] = "cleaning"] /\ outcome' = [outcome EXCEPT ![r] = o]
    /\ UNCHANGED <<placed, cred, asked, sup, reachable>>

CancelledBeforeStart(r) == phase[r] = "starting" /\ sup[r] /\ cred[r] /\ asked[r] /\ End(r, "cancelled")
StartError(r) == phase[r] = "starting" /\ sup[r] /\ End(r, "failed")
Exit(r) == phase[r] = "running" /\ sup[r] /\ \E o \in {"finished", "failed"} : End(r, o)
HonorCancel(r) == phase[r] = "running" /\ sup[r] /\ asked[r] /\ End(r, "cancelled")
Deadline(r) == phase[r] = "running" /\ sup[r] /\ End(r, "timed-out")

\* nexus_agent cancel: the file, on a run not yet done.
AskCancel(r) ==
    /\ phase[r] \in {"starting", "running", "cleaning"} /\ ~asked[r]
    /\ asked' = [asked EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, placed, cred, sup, reachable>>

\* finish: nothing placed, nothing to clean.
CleanNothing(r) ==
    /\ phase[r] = "cleaning" /\ ~placed[r]
    /\ phase' = [phase EXCEPT ![r] = "done"]
    /\ UNCHANGED <<outcome, placed, cred, asked, sup, reachable>>

\* finish or recover: CLEAN_SCRIPT reached the machine and the home is gone; only then done.
Clean(r) ==
    /\ phase[r] = "cleaning" /\ placed[r] /\ reachable
    /\ cred' = [cred EXCEPT ![r] = FALSE] /\ phase' = [phase EXCEPT ![r] = "done"]
    /\ UNCHANGED <<outcome, placed, asked, sup, reachable>>

\* finish: the cleanup did not reach the machine; the run stays cleaning and the supervisor returns.
CleanUnreached(r) ==
    /\ phase[r] = "cleaning" /\ placed[r] /\ ~reachable /\ sup[r]
    /\ sup' = [sup EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<phase, outcome, placed, cred, asked, reachable>>

\* The supervisor dies (killed, the server restarted).
Crash(r) ==
    /\ sup[r] /\ phase[r] \in {"starting", "running", "cleaning"}
    /\ sup' = [sup EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<phase, outcome, placed, cred, asked, reachable>>

\* recover, from a status call: no live supervisor, so the run is ended failed (unless it had an outcome) and cleaning;
\* a run that died starting is taken as placed, since its credential may have landed.
Recover(r) ==
    /\ ~sup[r] /\ phase[r] \in {"starting", "running"}
    /\ phase' = [phase EXCEPT ![r] = "cleaning"]
    /\ outcome' = [outcome EXCEPT ![r] = IF outcome[r] = "none" THEN "failed" ELSE outcome[r]]
    /\ placed' = [placed EXCEPT ![r] = placed[r] \/ phase[r] = "starting"]
    /\ UNCHANGED <<cred, asked, sup, reachable>>

Reach == ~reachable /\ reachable' = TRUE /\ UNCHANGED <<phase, outcome, placed, cred, asked, sup>>
Unreach == reachable /\ reachable' = FALSE /\ UNCHANGED <<phase, outcome, placed, cred, asked, sup>>

RunNext(r) ==
    \/ Spawn(r) \/ MarkPlaced(r) \/ Place(r) \/ StartChild(r) \/ CancelledBeforeStart(r) \/ StartError(r)
    \/ Exit(r) \/ HonorCancel(r) \/ Deadline(r) \/ AskCancel(r) \/ CleanNothing(r) \/ Clean(r)
    \/ CleanUnreached(r) \/ Crash(r) \/ Recover(r)

Next == (\E r \in Runs : RunNext(r)) \/ Reach \/ Unreach

\* The supervisor's own steps, and a status call's Recover, are taken when they can be; the machine is reached again
\* now and then (Reach), so a cleanup that waits on it gets its chance (Clean, strong fairness).
Fairness ==
    /\ \A r \in Runs :
        /\ WF_vars(MarkPlaced(r)) /\ WF_vars(Place(r)) /\ WF_vars(StartChild(r) \/ CancelledBeforeStart(r))
        /\ WF_vars(Exit(r)) /\ WF_vars(CleanNothing(r)) /\ WF_vars(CleanUnreached(r)) /\ WF_vars(Recover(r))
        /\ SF_vars(Clean(r))
    /\ WF_vars(Reach)

Spec == Init /\ [][Next]_vars /\ Fairness

\* --- what must hold ---------------------------------------------------------------------------------------------------

\* No credential is ever left on a machine by a run that is done, whatever ended it.
DoneMeansClean == \A r \in Runs : phase[r] = "done" => ~cred[r]

\* A credential is only ever on a machine while the run's state says it may be (so recovery cleans it).
CredMeansPlaced == \A r \in Runs : cred[r] => placed[r]

\* A done run says how it ended.
DoneHasOutcome == \A r \in Runs : phase[r] = "done" => outcome[r] \in Outcomes

\* Every run that started ends done (and so, by DoneMeansClean, with its credential gone), whatever happens to its
\* supervisor and however long the machine is out of reach.
EveryRunEnds == \A r \in Runs : (phase[r] = "starting") ~> (phase[r] = "done")

\* --- the reversed witness (models/witnesses/WAgentRunCancelSkipsClean) ---------------------------------------------

\* A cancel that ends the run at once, as a kill would, without its cleanup.
CancelSkipsClean(r) ==
    /\ phase[r] = "running" /\ asked[r]
    /\ phase' = [phase EXCEPT ![r] = "done"] /\ outcome' = [outcome EXCEPT ![r] = "cancelled"]
    /\ UNCHANGED <<placed, cred, asked, sup, reachable>>

CancelSkipsCleanSpec == Init /\ [][Next \/ \E r \in Runs : CancelSkipsClean(r)]_vars
=============================================================================
