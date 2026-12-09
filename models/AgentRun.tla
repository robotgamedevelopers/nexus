------------------------------- MODULE AgentRun -------------------------------
\* A nexus_agent child run (drivers/rpc/nexus_rpc/agent_run.py supervise, finish, recover and sweep; agent_tool.py
\* spawn, status and cancel). spawn writes the run's record and starts its supervisor, a process of its own, which
\* holds the run's lock for its whole life. The supervisor marks the run placed, puts the credential in a private home
\* on the machine (the nexus server, or a fleet machine as the AI's own login there), starts the child, and waits for
\* its end: its own exit (finished or failed), the AI's cancel, the run's own limit counted from spawn (timed-out, in
\* starting too), or an error anywhere (failed). Every end goes through cleaning: every process of the run ended and
\* the private home, and the credential in it, removed. Only then is the run done, and done is final.
\*
\* Glenn, 2026-12-09: "Make sure that all AIs on all harnesses are able to launch child agent models via nexus,
\* anywhere on our fleet (via ssh)". The rule for its credential: none is left on a machine after a run, in a file or
\* in a process, whatever ended it (DoneMeansClean). The cold review of PR #1218 the same day added: a child's process
\* is part of the credential (proc: a descendant left running holds the token in its environment); the cleanup never
\* signals a pid the child could have written (NoForeignKill; WAgentRunForgedPid, a cleanup that read the child's own
\* pid file, is rejected); done is final (DoneIsFinal; WAgentRunLateSave, a supervisor's late write that moved a run
\* out of done, is rejected); a supervisor that never started ends the run failed at once (LaunchFails); and every
\* driver's sweeper, every ten minutes, cleans any run no supervisor holds (Recover and Clean, fair whatever the AI
\* does). WAgentRunCancelSkipsClean, a cancel that ended the run without its cleanup, is rejected by DoneMeansClean.
\*
\* The environment: the supervisor can die at any time (killed, the server restarted), the machine can be out of reach
\* (a cleanup over ssh that does not connect), a child's descendants can outlive it (proc after Exit), and the child can
\* write anything in its own home, a pid file there included (Forge).
EXTENDS Naturals, FiniteSets

CONSTANTS Runs

Outcomes == {"finished", "failed", "cancelled", "timed-out"}

VARIABLES
    phase,      \* each run: "idle" (not spawned), "starting", "running", "cleaning", "done"
    outcome,    \* each run's end, "none" until it has one
    placed,     \* the run's state says a credential may be on the machine (saved before it is sent)
    cred,       \* a credential of the run is on the machine, in its private home
    proc,       \* a process of the run is alive (the child or a descendant: the token in its environment)
    asked,      \* the AI asked to cancel it (the cancel file)
    sup,        \* its supervisor is alive (holds the run's lock)
    forged,     \* the child wrote a pid of its choosing into its own home
    foreign,    \* ghost: a cleanup signalled a process that is not the run's
    reachable   \* the machines can be reached for a cleanup

vars == <<phase, outcome, placed, cred, proc, asked, sup, forged, foreign, reachable>>

TypeOK ==
    /\ phase \in [Runs -> {"idle", "starting", "running", "cleaning", "done"}]
    /\ outcome \in [Runs -> Outcomes \cup {"none"}]
    /\ placed \in [Runs -> BOOLEAN] /\ cred \in [Runs -> BOOLEAN] /\ proc \in [Runs -> BOOLEAN]
    /\ asked \in [Runs -> BOOLEAN] /\ sup \in [Runs -> BOOLEAN] /\ forged \in [Runs -> BOOLEAN]
    /\ foreign \in BOOLEAN /\ reachable \in BOOLEAN

Init ==
    /\ phase = [r \in Runs |-> "idle"] /\ outcome = [r \in Runs |-> "none"]
    /\ placed = [r \in Runs |-> FALSE] /\ cred = [r \in Runs |-> FALSE] /\ proc = [r \in Runs |-> FALSE]
    /\ asked = [r \in Runs |-> FALSE] /\ sup = [r \in Runs |-> FALSE] /\ forged = [r \in Runs |-> FALSE]
    /\ foreign = FALSE /\ reachable \in BOOLEAN

\* spawn: the record written and the supervisor started (agent_tool.spawn, agent_run.launch).
Spawn(r) ==
    /\ phase[r] = "idle"
    /\ phase' = [phase EXCEPT ![r] = "starting"] /\ sup' = [sup EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<outcome, placed, cred, proc, asked, forged, foreign, reachable>>

\* spawn: the supervisor could not start; the run is recorded failed and clean at once, nothing placed.
LaunchFails(r) ==
    /\ phase[r] = "idle"
    /\ phase' = [phase EXCEPT ![r] = "done"] /\ outcome' = [outcome EXCEPT ![r] = "failed"]
    /\ UNCHANGED <<placed, cred, proc, asked, sup, forged, foreign, reachable>>

\* run.save(placed=True), before the credential is read and sent.
MarkPlaced(r) ==
    /\ phase[r] = "starting" /\ sup[r] /\ ~placed[r]
    /\ placed' = [placed EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, cred, proc, asked, sup, forged, foreign, reachable>>

\* run.place: the private home made and the credential written into it (PLACE_SCRIPT).
Place(r) ==
    /\ phase[r] = "starting" /\ sup[r] /\ placed[r] /\ ~cred[r]
    /\ cred' = [cred EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, placed, proc, asked, sup, forged, foreign, reachable>>

\* deps.start: the child runs (RUN_SCRIPT), unless a cancel came first.
StartChild(r) ==
    /\ phase[r] = "starting" /\ sup[r] /\ cred[r] /\ ~asked[r]
    /\ phase' = [phase EXCEPT ![r] = "running"] /\ proc' = [proc EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<outcome, placed, cred, asked, sup, forged, foreign, reachable>>

\* The child writes a pid of its choosing where it can write (its home): RUN_SCRIPT keeps the real one elsewhere.
Forge(r) ==
    /\ phase[r] = "running" /\ ~forged[r]
    /\ forged' = [forged EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, placed, cred, proc, asked, sup, foreign, reachable>>

\* Every end, as supervise's finally: the outcome set, then cleaning.
End(r, o) ==
    /\ phase' = [phase EXCEPT ![r] = "cleaning"] /\ outcome' = [outcome EXCEPT ![r] = o]
    /\ UNCHANGED <<placed, cred, asked, sup, forged, foreign, reachable>>

CancelledBeforeStart(r) == phase[r] = "starting" /\ sup[r] /\ cred[r] /\ asked[r] /\ End(r, "cancelled") /\ UNCHANGED proc
StartError(r) == phase[r] = "starting" /\ sup[r] /\ End(r, "failed") /\ UNCHANGED proc
StartLimit(r) == phase[r] = "starting" /\ sup[r] /\ End(r, "timed-out") /\ UNCHANGED proc
\* The child's own exit: a descendant it left (setsid, a background job) may still be running.
Exit(r) ==
    /\ phase[r] = "running" /\ sup[r]
    /\ \E o \in {"finished", "failed"} : End(r, o)
    /\ \E left \in BOOLEAN : proc' = [proc EXCEPT ![r] = left]
HonorCancel(r) == phase[r] = "running" /\ sup[r] /\ asked[r] /\ End(r, "cancelled") /\ UNCHANGED proc
Deadline(r) == phase[r] = "running" /\ sup[r] /\ End(r, "timed-out") /\ UNCHANGED proc

\* nexus_agent cancel: the file, on a run not yet done.
AskCancel(r) ==
    /\ phase[r] \in {"starting", "running", "cleaning"} /\ ~asked[r]
    /\ asked' = [asked EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<phase, outcome, placed, cred, proc, sup, forged, foreign, reachable>>

\* finish: nothing placed, so no credential and no child: nothing to clean.
CleanNothing(r) ==
    /\ phase[r] = "cleaning" /\ ~placed[r]
    /\ phase' = [phase EXCEPT ![r] = "done"]
    /\ UNCHANGED <<outcome, placed, cred, proc, asked, sup, forged, foreign, reachable>>

\* finish or recover (the supervisor, a status call's recoverer, or the sweeper): CLEAN_SCRIPT reached the machine,
\* ended every process of the run (from the control directory's pid, its group or session, the run's marker; never
\* the pid the child wrote) and removed the home; only then done.
Clean(r) ==
    /\ phase[r] = "cleaning" /\ placed[r] /\ reachable
    /\ cred' = [cred EXCEPT ![r] = FALSE] /\ proc' = [proc EXCEPT ![r] = FALSE]
    /\ phase' = [phase EXCEPT ![r] = "done"]
    /\ UNCHANGED <<outcome, placed, asked, sup, forged, foreign, reachable>>

\* finish: the cleanup did not reach the machine; the run stays cleaning and the supervisor returns (its lock free).
CleanUnreached(r) ==
    /\ phase[r] = "cleaning" /\ placed[r] /\ ~reachable /\ sup[r]
    /\ sup' = [sup EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<phase, outcome, placed, cred, proc, asked, forged, foreign, reachable>>

\* The supervisor returns once the run is done.
Return(r) ==
    /\ phase[r] = "done" /\ sup[r]
    /\ sup' = [sup EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<phase, outcome, placed, cred, proc, asked, forged, foreign, reachable>>

\* The supervisor dies (killed, the server restarted): its lock goes with it.
Crash(r) ==
    /\ sup[r] /\ phase[r] \in {"starting", "running", "cleaning"}
    /\ sup' = [sup EXCEPT ![r] = FALSE]
    /\ UNCHANGED <<phase, outcome, placed, cred, proc, asked, forged, foreign, reachable>>

\* recover, from the sweeper (every ten minutes in every driver) or a status call: the lock free, so no supervisor;
\* the run is ended failed (unless it had an outcome) and cleaning, taken as placed, since a credential may have
\* landed before its supervisor stopped.
Recover(r) ==
    /\ ~sup[r] /\ phase[r] \in {"starting", "running"}
    /\ phase' = [phase EXCEPT ![r] = "cleaning"]
    /\ outcome' = [outcome EXCEPT ![r] = IF outcome[r] = "none" THEN "failed" ELSE outcome[r]]
    /\ placed' = [placed EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<cred, proc, asked, sup, forged, foreign, reachable>>

Reach == ~reachable /\ reachable' = TRUE /\ UNCHANGED <<phase, outcome, placed, cred, proc, asked, sup, forged, foreign>>
Unreach == reachable /\ reachable' = FALSE /\ UNCHANGED <<phase, outcome, placed, cred, proc, asked, sup, forged, foreign>>

\* Every step of a run but its cleanup (the witnesses put another cleanup in its place).
RunSteps(r) ==
    \/ Spawn(r) \/ LaunchFails(r) \/ MarkPlaced(r) \/ Place(r) \/ StartChild(r) \/ Forge(r)
    \/ CancelledBeforeStart(r) \/ StartError(r) \/ StartLimit(r) \/ Exit(r) \/ HonorCancel(r) \/ Deadline(r)
    \/ AskCancel(r) \/ CleanNothing(r) \/ CleanUnreached(r) \/ Return(r) \/ Crash(r) \/ Recover(r)

RunNext(r) == RunSteps(r) \/ Clean(r)

Next == (\E r \in Runs : RunNext(r)) \/ Reach \/ Unreach

\* The supervisor's own steps are taken when they can be; the sweeper's Recover and Clean run whatever the AI does
\* (weak and strong fairness); the machine is reached again now and then (Reach), so a cleanup that waits on it gets
\* its chance.
Fairness ==
    /\ \A r \in Runs :
        /\ WF_vars(MarkPlaced(r)) /\ WF_vars(Place(r)) /\ WF_vars(StartChild(r) \/ CancelledBeforeStart(r))
        /\ WF_vars(Exit(r)) /\ WF_vars(CleanNothing(r)) /\ WF_vars(CleanUnreached(r)) /\ WF_vars(Recover(r))
        /\ WF_vars(Return(r)) /\ SF_vars(Clean(r))
    /\ WF_vars(Reach)

Spec == Init /\ [][Next]_vars /\ Fairness

\* --- what must hold ---------------------------------------------------------------------------------------------------

\* No credential is ever left by a run that is done, whatever ended it: not in a file, not in a process.
DoneMeansClean == \A r \in Runs : phase[r] = "done" => ~cred[r] /\ ~proc[r]

\* A credential is only ever on a machine while the run's state says it may be (so recovery cleans it).
CredMeansPlaced == \A r \in Runs : (cred[r] \/ proc[r]) => placed[r]

\* A done run says how it ended.
DoneHasOutcome == \A r \in Runs : phase[r] = "done" => outcome[r] \in Outcomes

\* No cleanup signals a process that is not the run's.
NoForeignKill == ~foreign

\* Done is final: nothing moves a run out of it.
DoneIsFinal == [][\A r \in Runs : phase[r] = "done" => phase'[r] = "done"]_vars

\* Every run that started ends done (and so, by DoneMeansClean, with its credential and processes gone), whatever
\* happens to its supervisor and however long the machine is out of reach.
EveryRunEnds == \A r \in Runs : (phase[r] = "starting") ~> (phase[r] = "done")

\* --- reversed witnesses (models/witnesses) -------------------------------------------------------------------------

\* WAgentRunCancelSkipsClean: a cancel that ends the run at once, as a kill would, without its cleanup.
CancelSkipsClean(r) ==
    /\ phase[r] = "running" /\ asked[r]
    /\ phase' = [phase EXCEPT ![r] = "done"] /\ outcome' = [outcome EXCEPT ![r] = "cancelled"]
    /\ UNCHANGED <<placed, cred, proc, asked, sup, forged, foreign, reachable>>

CancelSkipsCleanSpec == Init /\ [][Next \/ \E r \in Runs : CancelSkipsClean(r)]_vars

\* WAgentRunForgedPid: the cleanup as it was, reading the pid from the child's own home: a forged one (echo 1 > pid)
\* has it signal every process of the login.
CleanByHomePid(r) ==
    /\ phase[r] = "cleaning" /\ placed[r] /\ reachable
    /\ cred' = [cred EXCEPT ![r] = FALSE] /\ proc' = [proc EXCEPT ![r] = FALSE]
    /\ phase' = [phase EXCEPT ![r] = "done"] /\ foreign' = (foreign \/ forged[r])
    /\ UNCHANGED <<outcome, placed, asked, sup, forged, reachable>>

ForgedPidSpec == Init /\ [][(\E r \in Runs : RunSteps(r) \/ CleanByHomePid(r)) \/ Reach \/ Unreach]_vars

\* WAgentRunLateSave: the supervisor's last save, written after a recoverer (or the supervisor itself) made the run
\* done, moving it back to cleaning.
LateSave(r) ==
    /\ phase[r] = "done" /\ sup[r]
    /\ phase' = [phase EXCEPT ![r] = "cleaning"]
    /\ UNCHANGED <<outcome, placed, cred, proc, asked, sup, forged, foreign, reachable>>

LateSaveSpec == Init /\ [][Next \/ \E r \in Runs : LateSave(r)]_vars
=============================================================================
