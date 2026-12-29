--------------------------- MODULE CodexBootTrace ---------------------------
(* Trace validation: binds CodexBoot.tla (Fault = "none") to a seeded walk of the real DriverSessionManager in
   app/drivers/tests/codex_boot_walk.cpp: one Codex session on a mock process whose answers the walk chooses (each
   kind of v1's account answer among them). Each record is one step the walk took on the code, and what the code
   holds after it: the boot's phase (codex_boot_state), sign_in_held, driver_down, whether a turn is open, and the
   queue's prompts by number, with zero for the recovery wake. At a standalone poll,
   the pre-poll hold, owed work and clock constrain real process spawn attempts. *)
EXTENDS Naturals, Sequences, TLC, CodexBootTraceData

VARIABLES phase, held, down, open, queue, given, taken, inOrder, checked, cut, rec, cursor

M == INSTANCE CodexBoot WITH MaxPrompts <- 1000, Fault <- "none"

allVars == <<phase, held, down, open, queue, given, taken, inOrder, checked, cut, rec, cursor>>

\* Reconstruct debt from input events. The observed scheduler fields are
\* compared before the poll, never used to choose its recovery action.
Waits == <<5000, 30000, 120000>>
Initial == [runs |-> 0, untilMs |-> 0, atMs |-> 0, work |-> FALSE, errored |-> FALSE]

Due(r) == rec.atMs # 0 /\ r.now >= rec.atMs /\ ~r.accountSignedOut /\ ~r.creditsHeld

ExpectedPoll(r) ==
    IF phase # "none" \/ r.blocked \/ open THEN "idle"
    ELSE LET wake == IF queue = <<>> THEN TRUE ELSE Head(queue) # 0
             persons == SelectSeq(queue, LAMBDA id : id # 0) # <<>>
             start == queue # <<>> /\ (~r.accountSignedOut \/ persons)
                      /\ IF r.workOwed THEN r.polled /\ ~r.creditsHeld
                          ELSE ~down /\ (~r.creditsHeld \/ persons)
         IN IF Due(r) /\ rec.work /\ wake THEN "continue"
            ELSE IF (Due(r) /\ queue # <<>>) \/ start THEN "start"
            ELSE IF Due(r) /\ down THEN "clear" ELSE "idle"

\* Every input includes a poll before its reply or exit is applied. Only
\* standalone polls can run a recovery (the others have a boot or turn).
\* A status-1 idle exit owes a clear, like a failed boot. A later failure
\* cannot move an existing deadline. A new turn settles either kind of debt.
Advance(r) ==
    LET forget == rec.runs # 0 /\ rec.atMs = 0 /\ r.now >= rec.untilMs /\ ~down /\ ~rec.errored
        base == IF forget THEN Initial ELSE rec
        failed == r.op \in {"init_failed", "account_failed", "thread_failed", "timeout", "exit"}
        ran == r.op = "poll" /\ phase = "none" /\ ~r.blocked /\ ~open /\ Due(r)
    IN CASE ran ->
              [Initial EXCEPT !.runs = rec.runs + 1,
                              !.untilMs = IF rec.runs = 0 THEN r.now + 600000 ELSE rec.untilMs]
         [] failed ->
              IF base.runs = Len(Waits) THEN [base EXCEPT !.errored = TRUE]
              ELSE [base EXCEPT !.errored = TRUE,
                                !.atMs = IF @ = 0 THEN r.now + Waits[base.runs + 1] ELSE @,
                                !.work = @ \/ (r.op = "exit" /\ open)]
         [] r.op = "account_out" -> [base EXCEPT !.errored = TRUE]
         [] r.op = "thread_ok" \/ (r.op = "submit" /\ phase = "ready" /\ ~open) ->
              [base EXCEPT !.atMs = 0, !.work = FALSE, !.errored = FALSE]
         [] OTHER -> base

Poll(r) ==
    LET expected == ExpectedPoll(r)
    IN CASE expected = "start" -> M!PollStart
         [] expected = "continue" -> M!PollContinue
         [] expected = "clear" -> M!PollClear
         [] OTHER -> M!PollIdle

TraceStep(r) ==
    CASE r.op = "submit"         -> M!Submit
      [] r.op = "exit"           -> M!Exit
      [] r.op = "poll"           -> Poll(r)
      [] r.op = "init_ok"        -> M!InitOk
      [] r.op = "init_failed"    -> M!InitFailed
      [] r.op = "account_in"     -> M!AccountIn
      [] r.op = "account_out"    -> M!AccountOut
      [] r.op = "account_failed" -> M!AccountFailed
      [] r.op = "thread_ok"      -> M!ThreadOk
      [] r.op = "thread_failed"  -> M!ThreadFailed
      [] r.op = "timeout"        -> M!Timeout
      [] r.op = "done"           -> M!Done
      [] r.op = "signin"         -> M!SignIn
      [] OTHER -> FALSE

TraceInit == M!Init /\ cursor = 1 /\ rec = Initial
TraceNext == IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ rec' = Advance(r)
         /\ TraceStep(r)
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

PollMatches(r) ==
    IF r.op # "poll" THEN TRUE
    ELSE /\ r.recoveryRun = rec.runs
         /\ r.recoveryOwed = (rec.atMs # 0)
         /\ r.recoveryWork = rec.work
         /\ rec.atMs # 0 => r.recoveryAt = rec.atMs
         /\ (cut /\ rec.runs < Len(Waits)) => (r.recoveryOwed /\ r.recoveryWork)
         /\ r.pollSpawns = (IF ExpectedPoll(r) \in {"start", "continue"} THEN 1 ELSE 0)

Matches == LET r == Trace[cursor] IN
    /\ r.phase = phase
    /\ r.held = held
    /\ r.down = down
    /\ r.open = open
    /\ r.queue = queue
    /\ IF cursor < Len(Trace) THEN PollMatches(Trace[cursor + 1]) ELSE TRUE

TraceTypeOK == M!TypeOK
TraceThreadOnlyAfterAccount == M!ThreadOnlyAfterAccount
TracePromptOnlyWhenReady == M!PromptOnlyWhenReady
TraceHeldHasNoDriver == M!HeldHasNoDriver
TraceNoPromptLost == M!NoPromptLost
TraceOldestFirst == M!OldestFirst
=============================================================================
