---------------------- MODULE AppSessionAccountTrace ----------------------
(* Trace validation: a seeded walk over the real session manager
   (app/drivers/tests/session_account_walk.cpp) is a behaviour of
   AppSessionAccount.tla. Each record names the step and what the manager
   shows after it; `real` is the account the process that runs was launched
   with, `live` whether one runs and `left` the accounts of those asked to
   end that have not, all read from the processes, not from the manager. *)
EXTENDS Naturals, Sequences, AppSessionAccountTraceData

VARIABLES acct, next, turn, kids, q, out, had, book, down, own, live, left, real, want, asked, hit, cuts, i

M == INSTANCE AppSessionAccount WITH Accounts <- {1, 2, 3}, MaxQueue <- 3, MaxKids <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"    -> M!Send
      [] r.op = "choose"  -> M!Choose(r.to)
      [] r.op = "done"    -> M!Done
      [] r.op = "limit"   -> M!Limit
      [] r.op = "agent+"  -> M!AgentStarts
      [] r.op = "agent-"  -> M!AgentEnds
      [] r.op = "restart" -> M!Restart
      [] r.op = "compact" -> M!Compact
      [] r.op = "gone"    -> M!Gone(r.to)
      [] OTHER            -> FALSE

Is(r) ==
    /\ acct = r.acct /\ next = r.next /\ turn = r.turn /\ kids = r.kids /\ q = r.q /\ out = r.out
    /\ (turn => real = r.real) /\ live = r.live /\ left = r.left

Becomes(r) ==
    /\ acct' = r.acct /\ next' = r.next /\ turn' = r.turn /\ kids' = r.kids /\ q' = r.q /\ out' = r.out
    /\ (turn' => real' = r.real) /\ live' = r.live /\ left' = r.left

traceVars == <<acct, next, turn, kids, q, out, had, book, down, own, live, left, real, want, asked, hit, cuts, i>>
TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1
End == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ End]_traceVars

TraceMatches == i > 1 => Is(Trace[i - 1])
TraceTypeOK == M!TypeOK
TraceNothingCut == M!NothingCut
TraceChoiceKept == M!ChoiceKept
TraceNextTurnOnChoice == M!NextTurnOnChoice
TraceTakenWhenIdle == M!TakenWhenIdle
TraceSaysItIsOut == M!SaysItIsOut
TraceNeverTwoOnOneLogin == M!NeverTwoOnOneLogin
TraceHeldByTheOldDriverOnly == M!HeldByTheOldDriverOnly
=============================================================================
