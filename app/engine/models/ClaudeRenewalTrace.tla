-------------------------- MODULE ClaudeRenewalTrace --------------------------
\* Trace check: claude_renewal_walk drives the real renew_claude_sign_in, its vault store and its HTTPS endpoint over a
\* fake provider that rotates refresh tokens and ends a login on a reuse, cutting runs at any step. After each step it
\* records what the vault holds, whether the lock is held, and what the provider holds; TLC checks that the model
\* allows the step and that its state is the same.
EXTENDS ClaudeRenewal, ClaudeRenewalTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "lock"     -> Lock("a", r.forced)
      [] r.op = "held"     -> Held("a")
      [] r.op = "not-due"  -> NotDue("a")
      [] r.op = "never"    -> NeverLeft("a")
      [] r.op = "journal"  -> Journal("a")
      [] r.op = "send"     -> Send("a")
      [] r.op = "refuse"   -> Refuse("a")
      [] r.op = "reply"    -> Reply("a")
      [] r.op = "lost"     -> Lost("a")
      [] r.op = "save"     -> Save("a")
      [] r.op = "renewed"  -> Renewed("a")
      [] r.op = "revoked"  -> Revoked("a")
      [] r.op = "refused"  -> Refused("a")
      [] r.op = "crash"    -> Crash("a")
      [] r.op = "tick"     -> Tick
      [] r.op = "start"    -> Start
      [] r.op = "end"      -> End
      [] r.op = "sign-in"  -> SignIn
      [] r.op = "ends"     -> ProviderEnds
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1
\* Stutters only at the end of the trace; a record the model does not allow is a deadlock (never run with -deadlock).
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
         /\ phase' = Trace[cursor'].phase    \* where the model leaves open whether a write reached the disk
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ store = r.store /\ phase = r.phase /\ age = r.age /\ live = r.live /\ minted = r.minted
    /\ (lock # {}) = r.locked /\ turn = r.turn /\ out = r.out
=============================================================================
