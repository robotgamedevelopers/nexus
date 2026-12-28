--------------------------- MODULE CodexBootTrace ---------------------------
(* Trace validation: binds CodexBoot.tla (Fault = "none") to a seeded walk of the real DriverSessionManager in
   app/drivers/tests/codex_boot_walk.cpp: one Codex session on a mock process whose answers the walk chooses (each
   kind of v1's account answer among them). Each record is one step the walk took on the code, and what the code
   holds after it: the boot's phase (codex_boot_state), sign_in_held, driver_down, whether a turn is open, and the
   queue's prompts by number, with zero for the recovery wake. *)
EXTENDS Naturals, Sequences, TLC, CodexBootTraceData

VARIABLES phase, held, down, open, queue, given, taken, inOrder, checked, cut, cursor

M == INSTANCE CodexBoot WITH MaxPrompts <- 1000, Fault <- "none"

allVars == <<phase, held, down, open, queue, given, taken, inOrder, checked, cut, cursor>>

TraceStep(r) ==
    CASE r.op = "submit"         -> M!Submit
      [] r.op = "exit"           -> M!Exit
      [] r.op = "poll_idle"      -> M!PollIdle
      [] r.op = "poll_start"     -> M!PollStart
      [] r.op = "poll_continue"  -> M!PollContinue
      [] r.op = "poll_clear"     -> M!PollClear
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

TraceInit == M!Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ TraceStep(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ r.phase = phase
    /\ r.held = held
    /\ r.down = down
    /\ r.open = open
    /\ r.queue = queue

TraceTypeOK == M!TypeOK
TraceThreadOnlyAfterAccount == M!ThreadOnlyAfterAccount
TracePromptOnlyWhenReady == M!PromptOnlyWhenReady
TraceHeldHasNoDriver == M!HeldHasNoDriver
TraceNoPromptLost == M!NoPromptLost
TraceOldestFirst == M!OldestFirst
=============================================================================
