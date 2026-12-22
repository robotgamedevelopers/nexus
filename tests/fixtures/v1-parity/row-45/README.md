# v1 parity fixture: PORTS row 45

Row 45 of PORTS.md: v1.0.21, PR #987, "A broken session's cursor goes red at once, with the recovery owed
underneath". v2 home: `app/sync/session_cursor.cpp`. Done check: a broken session never reads working while its
recovery is pending.

PR #987 is merge `3bcfbc709` on main: `579c16659` (the rule), `b69e01c6d` (models/Supervisor.tla BrokenNeverBusy,
witness WSupOwedBusy), `abb043efa` (supervisor_walk follow-up). Before it a recovery owed showed busy (blue) through
its backoffs (5 s, 30 s, 120 s); after it, a driver that fails or a turn that ends in an error shows Down in the same
step and through the backoff, the automatic recovery runs underneath, and what the recovery starts shows busy. A
recovery still owed once the break is mended (a sign-in, a hello, an admin start) shows busy.

The answers are release v1.0.80 (`6f6b54693`)'s. All line numbers are at main `01058c7a` (v1.0.73), read with
`git show 01058c7a:<path>`, where the cited code gives the same answers:

- `src/server/supervisor.cpp:693-728` `Supervisor::activity()`: held is Down (694-695); child agents Working (697);
  the broken-session rule (700-703); Busy for a turn open or harness work (710), a deliverable prompt (711), a driver
  starting or a recovery owed with no crash and no turn error (712-713); Down for a crash or a turn error (724-725).
  `recover()` 2668-2690 clears crashed and turnErrored; hello clears crashed (1275); a turn opening settles what is
  owed (2441-2443); `adminStart` (1008-1020) clears the failure and keeps the recovery owed.
- `src/server/supervisor.h:118-135` (the recovery comment) and `:542` (activity's contract).
- `tests/server/supervisor_test.cpp:2732-2850` `testRecover`, the cases cited per line in the fixture files.
- `tests/server/drivers_functional.cpp:871-890` `turnErrorRecovers`: owed a recovery, the activity is Down (886).
- `models/Supervisor.tla:1437-1446` BrokenNeverBusy and its WorkRuns: a broken session with no work running (no turn
  open, no harness work, no driver starting, nothing waiting a driver will take) is never busy.

Files (tab-separated, `#` lines are comments):

- `states.tsv`: one session state per line: v2 `SessionActivityInputs` flags set, v1's activity, and the cursor state
  and look the window shows (link connected, heard 0 ms ago). `core` rows are #987 itself; `boundary` rows are the
  WorkRuns edge of BrokenNeverBusy (work that runs or is about to run on a broken session shows at work in v1).
- `walks.tsv`: step sequences through one session, from testRecover: the activity and look after each step.

Mapping v1 to v2 inputs: v1 `turnErrored_` is `turn_errored`, `crashed_` is `crashed`, `owed_` is `recovery_owed`,
`held_` is `held`, `harnessBusy_` is `harness_busy`, `childAgents_` is `child_agents`, `state_.openTurn != 0` is
`open_turn`, `phase_ == Starting` is `driver_starting`, a waiting prompt is `queued_prompts`, a continuation is
`queued_continuations`. Everything else at its default (credits in, not stopped, driver configured, instance here, AI
in ais.json). Synthetic data only: no AI names, accounts or times from any live system.
