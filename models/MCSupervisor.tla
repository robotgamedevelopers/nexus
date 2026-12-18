----------------------------- MODULE MCSupervisor -----------------------------
\* Supervisor.tla on small instances (MCSupervisor*.cfg), and the base of the reversed witnesses in
\* witnesses/WSup*.tla.
EXTENDS Supervisor

\* For an instance whose one change is not a sign-in (`SignIns <- NoSignIns` in its config).
NoSignIns == FALSE

\* For an instance whose changes are not changes of the limit (`LimitChanges <- NoLimitChanges` in its config).
NoLimitChanges == FALSE

\* For the witness of a session that breaks and stays broken (`Recovering <- NoRecovering`: WSupBrokenStays.cfg).
NoRecovering == FALSE
\* For the witness of a recovery owed shown busy (`OwedShowsBusy <- OwedBusy`: WSupOwedBusy.cfg).
OwedBusy == TRUE

\* For the witness of a recovery owed for work that a stop forgets (`KeepsOwedWork <- NoKeepsOwedWork`:
\* WSupOwedWorkLost.cfg).
NoKeepsOwedWork == FALSE

\* For the witness of the server's stop of a turn that leaves the AI untold (`LimitStopTells <- NoLimitStopTells`:
\* WSupLimitStopUntold.cfg).
NoLimitStopTells == FALSE

\* For the witnesses of the person's switch of account that tells the AI nothing (`SwitchTold <- NoSwitchTold`:
\* WSupSwitchUntold.cfg) and that tells it into an open turn or past what waits (`SwitchWhen <- AnySwitch`:
\* WSupSwitchIntoTurn.cfg).
NoSwitchTold == FALSE
AnySwitch(x, a) == a # x.account

\* For the witness of the server's prompt shown as the person's entry (`ShowsSystemPrompt <- YesShowsSystemPrompt`:
\* WSupResumeAsPerson.cfg).
YesShowsSystemPrompt == TRUE

\* For an instance that takes no reports of child agents, the harness's own work, limits or compactions
\* (`AgentReports <- NoReports`, `LimitReports <- NoReports`, `CompactionReports <- NoReports`): every instance but MCSupervisorReports.cfg, whose state spaces stay as they were.
NoReports == FALSE

\* For an instance that takes one limit report in a behaviour (`MaxLimitReports <- OneLimit`).
OneLimit == 1

\* The liveness of the instances that take no reports (MCSupervisorAI.cfg, MCSupervisorAIUnknown.cfg), checked nightly:
\* TLC's liveness check evaluates the fair actions on every edge, and since #427 widened what they do it costs those
\* instances most of their time (tests/server/CMakeLists.txt says how much); their invariants and action properties
\* stay per commit. AILive is one property so that a SPLIT can set it apart; SettlesEvenAbsentEnds is its second half
\* beside SettlesOdd.
AILive == Settles /\ AbsentEnds
SettlesEvenAbsentEnds == SettlesEven /\ AbsentEnds
\* For the witness of a rate limit owed a recovery (`OwesThrottle <- YesOwesThrottle`: WSupThrottleRecovers.cfg).
YesOwesThrottle == TRUE

\* For the witness of a stale driver never retired (`RetiresStale <- NoRetiresStale`: WSupStaleNeverRetired.cfg).
NoRetiresStale == FALSE
\* For the instances that adopt drivers of both kinds of harness, and with the hold both ways (MCSupervisorStale.cfg,
\* WSupStaleHiddenCut.cfg: `HarnessKinds <- BothKinds`, `HoldChoices <- BothKinds`).
BothKinds == BOOLEAN

\* For the instances that take an admin's start (`AdminStarts <- YesAdminStarts`: MCSupervisorAdminStart.cfg,
\* WSupAdminPastSignIn.cfg), and for its witness, an admin's start that passes any hold (`AdminMends <- AnyHold`).
YesAdminStarts == TRUE
AnyHold(x) == TRUE

\* For the instance that takes the stall watch (`StallWatch <- YesStallWatch`: MCSupervisorStall.cfg,
\* WSupStallWithoutMessages.cfg), and for its witness, a detector that marks a quiet turn stalled on its silence alone,
\* with no message delivered into it (`StallOf <- QuietOnly`).
YesStallWatch == TRUE
QuietOnly(x) == x.open # 0 /\ x.quiet
\* Must fail on MCSupervisorStall's instance (WSupStallReached.cfg): a turn is shown stalled in some behaviour, so
\* StallTruthful there is no vacuous truth.
NeverStalled == ~s.stalled
\* For the witness of the detector before rough edge re-ad3be78a (`StallOf <- SilenceOnly`: WSupStallIgnoresHeld.cfg):
\* silence alone, so a turn whose driver talks on while its harness takes in nothing delivered into it is never shown.
SilenceOnly(x) == x.open # 0 /\ x.quiet /\ x.unans >= StallMessages
\* Must fail on MCSupervisorStall's instance (WSupStallHeldReached.cfg): a turn is shown stalled for what its harness has
\* not taken in, its driver having spoken since, in some behaviour, so the held half is no vacuous truth.
NeverStalledHeld == ~(s.stalled /\ ~s.quiet)

\* SettlesFor reads prompt fate and operational state. Safety and trace runs retain RecordOutput.
OmitOutput(history, event) == history
=============================================================================
