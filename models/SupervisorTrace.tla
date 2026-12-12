--------------------------- MODULE SupervisorTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real driver           *)
(* supervisor (src/server/supervisor.h) is a behaviour of Supervisor.tla.  *)
(*                                                                         *)
(* tests/server/supervisor_walk.cpp drives the code with a seeded random   *)
(* walk, playing the driver, the person and the clock, and writes          *)
(* SupervisorTraceData.tla beside this module. It defines the instance     *)
(* (TracePrompts, TraceMaxWaiting, TraceMaxFailedStarts, TraceMaxRestarts, *)
(* TraceModels, TraceEfforts, TraceAccounts, TraceDirs, TraceMaxSwitches, *)
(* TraceMaxRemovals, TraceSessions, TraceMaxRecoveries, TraceMaxRecovered *)
(* (one past the walk's recoveries, so never the bound), TraceMaxAdopts) and *)
(* Trace: one                                                              *)
(* record per step.                                                        *)
(* Trace[1] is the start                                                   *)
(* (op "init"); each later record is the event the code was given (op,    *)
(* and for a message its kind, turn and value), and after it the code's    *)
(* whole state, every send and stop it has written, the entries the step  *)
(* appended to the tab, the --resume of its last start, and the model and  *)
(* effort the driver alive was told, read from the settings lines written  *)
(* to it (each send records them as they are when it is written), and the  *)
(* code's activity (Supervisor::activity, the window's state cursor).      *)
(* With --reports the walk also sends the driver's reports of child agents, *)
(* busy and limits, and records whether agents run (agents) and the harness *)
(* works (busy), the stop the step wrote with no turn open (astop), the    *)
(* continuation (cont), a model limit's wait (pend), the accounts at their  *)
(* limit (exh), and the working mark the store holds (mark, compared with   *)
(* Supervisor.tla MarkOf).                                                 *)
(*                                                                         *)
(* Each step of this spec takes the Supervisor action the record names.    *)
(* TraceMatches requires the spec's state to equal the code's, field by   *)
(* field (all but the ghost fate). A step the spec cannot take is a        *)
(* deadlock. The model's safety properties are checked on the trace.       *)
(***************************************************************************)
\* Seams: what the walk plays, and the code does not decide here (tests/server/supervisor_walk.cpp).
\*   - The driver: every message, line, exit and closed output is the walk's, including the ones the protocol forbids;
\*     the real drivers (src/driver/, tests/driver/) are bound by their own traces (ClaudeDriverTrace and others).
\*   - The clock: the walk keeps the time and reaches each deadline itself.
\*   - The store: the walk commits each step's durable state as the server's store does, and a restart starts from it;
\*     DurableStore is bound by LoopPassTrace.
\*   - The person and the config (prompts, stops, settings, accounts, instances, limits, the drivers file).
EXTENDS Integers, Sequences, TLC, SupervisorTraceData

VARIABLES s, sent, restarts, switches, l

\* The walk adopts drivers of both kinds of harness and flips the hold (SupervisorTrace.cfg puts these in for
\* Supervisor's HarnessKinds and HoldChoices, so that its Next takes the steps the trace records).
TraceKinds == BOOLEAN
\* The walk's admin starts and the person's restarts (SupervisorTrace.cfg puts this in for Supervisor's AdminStarts and
\* PersonRestarts).
TraceAdmin == TRUE

L == INSTANCE Supervisor WITH Prompts <- TracePrompts, MaxWaiting <- TraceMaxWaiting,
                              MaxFailedStarts <- TraceMaxFailedStarts, MaxRestarts <- TraceMaxRestarts,
                              Sessions <- TraceSessions, Models <- TraceModels, Efforts <- TraceEfforts,
                              Accounts <- TraceAccounts, Dirs <- TraceDirs,
                              MaxSwitches <- TraceMaxSwitches, MaxRemovals <- TraceMaxRemovals,
                              MaxRecoveries <- TraceMaxRecoveries, MaxRecovered <- TraceMaxRecovered,
                              MaxAdopts <- TraceMaxAdopts

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Fields == {"phase", "stage", "open", "prompt", "next", "waiting", "queue", "session", "gathered", "finished",
           "failed", "blocked", "nocred", "down", "procs", "written", "stops", "fx", "resumed", "setting", "told",
           "account", "drv", "retiring", "crashed", "unconf", "dir", "here", "ddir", "sdir", "owner", "summary", "lim", "dlim",
           "absent", "refusing", "errored", "owe", "owework", "rec", "agents", "busy", "astop", "cont", "pend", "exh", "stale", "reports", "hold",
           "sh", "rl", "re", "ch"}

Matches(k) ==
    LET r == Trace[k] IN
    /\ sent = r.sent
    /\ restarts = r.restarts
    /\ switches = r.switches
    /\ \A f \in Fields : s[f] = r[f]
    /\ L!ActivityOf(s) = r.activity
    /\ L!MarkOf(s) = r.mark

TraceMatches == Matches(l)

Msg(r) == [kind |-> r.kind, t |-> r.t, v |-> r.v]

Step(r) ==
    CASE r.op = "prompt"   -> L!Prompt
      [] r.op = "queue"    -> L!QueuePrompt
      [] r.op = "stop"     -> L!Stop
      [] r.op = "message"  -> L!Message(Msg(r))
      [] r.op = "broken"   -> L!Broken
      [] r.op = "exit"     -> L!Exit
      [] r.op = "timeout"  -> L!Timeout
      [] r.op = "shutdown" -> L!Shutdown
      [] r.op = "restart"  -> L!Restart
      [] r.op = "setting"  -> L!SetSetting(r.v)
      [] r.op = "account"  -> L!SetAccount(r.v)
      [] r.op = "place"    -> L!SetPlace(r.v, r.here)
      [] r.op = "configure" -> L!Reconfigure(r.v = "none")
      [] r.op = "signin"   -> L!SignIn
      [] r.op = "limit"    -> L!SetLimit(r.v = "on")
      [] r.op = "remove"   -> L!RemoveAI
      [] r.op = "back"     -> L!AddBack
      [] r.op = "restart-unknown" -> L!RestartUnknown
      [] r.op = "learn"    -> L!Learn(r.v = "in")
      [] r.op = "recover"  -> L!Recover
      [] r.op = "later"    -> L!ForgetRecoveries
      [] r.op = "adopt"    -> L!AdoptWith({r.reports}, {r.hold})
      [] r.op = "hold"     -> L!SetHoldWith(TRUE)
      [] r.op = "retire-stale" -> L!RetireStale
      [] r.op = "admin"    -> L!AdminStart
      [] r.op = "restart-ai" -> L!PersonRestartBy(r.v = "person")
      [] OTHER             -> FALSE

traceVars == <<s, sent, restarts, switches, l>>

TraceInit == l = 1 /\ L!Init

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* Supervisor's spec and properties, checked on the trace.
SupervisorSpec == L!SafetySpec
TypeOK == L!TypeOK
OneDriver == L!OneDriver
OneTurn == L!OneTurn
TurnsIncrease == L!TurnsIncrease
AtMostOnce == L!AtMostOnce
WaitingSound == L!WaitingSound
QueueSound == L!QueueSound
StopOnce == L!StopOnce
LimitHolds == L!LimitHolds
EffectsForOpen == L!EffectsForOpen
EndsAnsweredOrCut == L!EndsAnsweredOrCut
TextKept == L!TextKept
StartsSound == L!StartsSound
StartsOnSetting == L!StartsOnSetting
NoSendWithoutCredential == L!NoSendWithoutCredential
StopForOpen == L!StopForOpen
StopEndsWhatRuns == L!StopEndsWhatRuns
ServerStopTold == L!ServerStopTold
PersonStopNotResumed == L!PersonStopNotResumed
NoLatchedStop == L!NoLatchedStop
TakesAtTurnEnd == L!TakesAtTurnEnd
WrittenWithSetting == L!WrittenWithSetting
SettingLeavesTurn == L!SettingLeavesTurn
NoSendOnOldAccount == L!NoSendOnOldAccount
AccountKeepsTurn == L!AccountKeepsTurn
NoSendInOldPlace == L!NoSendInOldPlace
PlaceKeepsTurn == L!PlaceKeepsTurn
ResumesItsDir == L!ResumesItsDir
ResumesItsAccount == L!ResumesItsAccount
SummaryOwed == L!SummaryOwed
SummaryCarried == L!SummaryCarried
IdleWaitsForPerson == L!IdleWaitsForPerson
NoDriverShowsDown == L!NoDriverShowsDown
CrashShowsDown == L!CrashShowsDown
DownLeavesByWork == L!DownLeavesByWork
NeverWeaker == L!NeverWeaker
NoSendWeaker == L!NoSendWeaker
LooseningKeepsTurn == L!LooseningKeepsTurn
AbsentRunsNothing == L!AbsentRunsNothing
AbsentStartsNothing == L!AbsentStartsNothing
AbsentKeepsPrompts == L!AbsentKeepsPrompts
ResumedOnRestart == L!ResumedOnRestart
AgentStopForLast == L!AgentStopForLast
AgentsSurviveStop == L!AgentsSurviveStop
OneResumeAtATime == L!OneResumeAtATime
MarkOnlyWhenStopped == L!MarkOnlyWhenStopped
RedOnlyAfterRepeats == L!RedOnlyAfterRepeats
BrokenNeverBusy == L!BrokenNeverBusy
RecoveryOnlyForWork == L!RecoveryOnlyForWork
NoRecoveryForThrottle == L!NoRecoveryForThrottle
NoSystemPromptAsPerson == L!NoSystemPromptAsPerson
SwitchContinues == L!SwitchContinues
StaleRetireNeverCutsWork == L!StaleRetireNeverCutsWork
SignInHeldIsHeld == L!SignInHeldIsHeld
AdminNeverPastSignIn == L!AdminNeverPastSignIn
AdminStartMends == L!AdminStartMends
RestartLeavesBlankSlate == L!RestartLeavesBlankSlate
RestartStartsUnlessItCannot == L!RestartStartsUnlessItCannot
RestartExitNoCrash == L!RestartExitNoCrash
RestartOwedOnlyByStart == L!RestartOwedOnlyByStart

=============================================================================
