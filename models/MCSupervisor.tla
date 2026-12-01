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

\* For the witness of a recovery owed for work that a stop forgets (`KeepsOwedWork <- NoKeepsOwedWork`:
\* WSupOwedWorkLost.cfg).
NoKeepsOwedWork == FALSE

\* For the witness of the server's prompt shown as the person's entry (`ShowsSystemPrompt <- YesShowsSystemPrompt`:
\* WSupResumeAsPerson.cfg).
YesShowsSystemPrompt == TRUE

\* For an instance that takes no reports of child agents, the harness's own work or limits (`AgentReports <- NoReports`,
\* `LimitReports <- NoReports`): every instance but MCSupervisorReports.cfg, whose state spaces stay as they were.
NoReports == FALSE

\* For an instance that takes one limit report in a behaviour (`MaxLimitReports <- OneLimit`).
OneLimit == 1

\* SettlesFor reads prompt fate and operational state. Safety and trace runs retain RecordOutput.
OmitOutput(history, event) == history
=============================================================================
