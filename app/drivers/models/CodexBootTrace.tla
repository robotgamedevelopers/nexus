--------------------------- MODULE CodexBootTrace ---------------------------
(* Trace validation: binds CodexBoot.tla (Fault = "none") to a seeded walk of the real DriverSessionManager in
   app/drivers/tests/codex_boot_walk.cpp: one Codex session on a mock process whose answers the walk chooses (each
   kind of v1's account answer among them). Each record is one step the walk took on the code, and what the code
   holds after it: the boot's phase (codex_boot_state), sign_in_held, driver_down, whether a turn is open, and the
   queue's prompts by number, with zero for the recovery wake. At a standalone poll,
   the pre-poll hold, owed work and clock constrain real process spawn attempts. *)
EXTENDS Naturals, Sequences, TLC, CodexBootTraceData

VARIABLES phase, held, down, open, queue, given, taken, inOrder, checked, cut, cutAt, cursor

M == INSTANCE CodexBoot WITH MaxPrompts <- 1000, Fault <- "none"

allVars == <<phase, held, down, open, queue, given, taken, inOrder, checked, cut, cutAt, cursor>>

ExpectedPoll(r, p, q, d, o) ==
    IF p # "none" \/ r.blocked \/ o THEN "idle"
    ELSE LET due == r.recoveryOwed /\ r.recoveryRun < 3 /\ r.now >= r.recoveryAt
                      /\ ~r.accountSignedOut /\ ~r.creditsHeld
             wake == IF q = <<>> THEN TRUE ELSE Head(q) # 0
             persons == SelectSeq(q, LAMBDA id : id # 0) # <<>>
             start == q # <<>> /\ (~r.accountSignedOut \/ persons)
                      /\ IF r.workOwed THEN r.polled /\ ~r.creditsHeld
                          ELSE ~d /\ (~r.creditsHeld \/ persons)
         IN IF due /\ r.recoveryWork /\ wake THEN "continue"
            ELSE IF (due /\ q # <<>>) \/ start THEN "start"
            ELSE IF due /\ d THEN "clear" ELSE "idle"

Poll(r) ==
    LET expected == ExpectedPoll(r, phase, queue, down, open)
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

TraceInit == M!Init /\ cursor = 1 /\ cutAt = 0
TraceNext == IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ cutAt' = IF r.op = "exit" /\ open THEN r.now ELSE cutAt
         /\ TraceStep(r)
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

PollMatches(r, before) ==
    IF r.op # "poll" THEN TRUE
    ELSE LET expected == ExpectedPoll(r, before.phase, before.queue, before.down, before.open)
         IN CASE expected = "start" -> r.pollSpawns = 1
              [] expected = "continue" ->
                 /\ r.pollSpawns = 1
                 /\ cutAt # 0
                 /\ r.now >= cutAt + 5000
              [] OTHER -> r.pollSpawns = 0

Matches == LET r == Trace[cursor] IN
    /\ r.phase = phase
    /\ r.held = held
    /\ r.down = down
    /\ r.open = open
    /\ r.queue = queue
    /\ IF cursor > 1 THEN PollMatches(r, Trace[cursor - 1]) ELSE TRUE

TraceTypeOK == M!TypeOK
TraceThreadOnlyAfterAccount == M!ThreadOnlyAfterAccount
TracePromptOnlyWhenReady == M!PromptOnlyWhenReady
TraceHeldHasNoDriver == M!HeldHasNoDriver
TraceNoPromptLost == M!NoPromptLost
TraceOldestFirst == M!OldestFirst
=============================================================================
