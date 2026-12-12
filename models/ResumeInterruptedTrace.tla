------------------------ MODULE ResumeInterruptedTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real server's restore  *)
(* of interrupted AIs is a behaviour of ResumeInterrupted.tla. The trace   *)
(* is written by tests/server/resume_walk.cpp (a seeded random walk) as    *)
(* ResumeInterruptedTraceData.tla beside this module. The walk drives the  *)
(* real Drivers (src/server/drivers.cpp: start, the restore of each        *)
(* session, shutdown, serve) and Supervisor (supervisor.cpp: markWorking,  *)
(* DriverState::working, childAgents_, the constructor's prompt, owe and   *)
(* recover), the real Hub and DurableStore over a MemFs, for two sessions. *)
(*                                                                         *)
(* The seams, where the walk plays a part: the driver processes are an     *)
(* in-memory Drivers::Host (the walk writes each driver's hello, child     *)
(* agents, done, and its exit as its output closing); the clock is the     *)
(* walk's counter (a tick moves it past the recovery backoff); a crash is  *)
(* MemFs::crash, and a crash between two sessions' restores is a store     *)
(* write that fails (MemFs::fail_at) inside Drivers::start; a reload is    *)
(* the hub given ais.json again (Hub::useAccounts), with one AI's limit    *)
(* changed or none; the person's stop is the hub given a Stop action.      *)
(*                                                                         *)
(* Each record names the step and the code's state after it: whether the   *)
(* server serves, the sessions restored, and per session the open turn,    *)
(* the background agents, the committed mark (the store's                  *)
(* DriverState::working), the server's prompt waiting (the store's         *)
(* waiting prompts), a recovery owed for work, and each AI's limit in the  *)
(* files the hub holds. owed and told are the spec's own counts, and dlim, *)
(* stopping and resume its own ghosts; Debt, NeverIdleTold,                *)
(* ServerStopResumed and PersonStopNotResumed are checked on them. A step  *)
(* no action of the spec takes to the code's state is a deadlock.          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, ResumeInterruptedTraceData

VARIABLES up, restored, turn, agents, mark, pending, owed, told, stops, rec, lim, dlim, stopping, resume, i

Q == INSTANCE ResumeInterrupted WITH S <- TraceS, MaxStops <- TraceMaxStops

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "begin"      -> Q!Begin(r.s)
      [] r.op = "spawn"      -> Q!Spawn(r.s)
      [] r.op = "endturn"    -> Q!EndTurn(r.s)
      [] r.op = "agentsdone" -> Q!AgentsDone(r.s)
      [] r.op = "exit"       -> Q!DriverExit(r.s)
      [] r.op = "recover"    -> Q!Recover(r.s)
      [] r.op = "stop"       -> Q!Stop
      [] r.op = "start"      -> Q!Start
      [] r.op = "restore"    -> Q!Restore(r.s)
      [] r.op = "reload"     -> Q!ReloadLimit(r.s, r.lim[r.s])
      [] r.op = "tick"       -> Q!Tick
      [] r.op = "personstop" -> Q!PersonStop(r.s)
      [] OTHER               -> FALSE

\* The state after the step is the code's in record r.
Is(r) ==
    /\ up' = r.up /\ restored' = r.restored /\ turn' = r.turn /\ agents' = r.agents /\ mark' = r.mark
    /\ pending' = r.pending /\ rec' = r.rec /\ lim' = r.lim

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        up = r.up /\ restored = r.restored /\ turn = r.turn /\ agents = r.agents /\ mark = r.mark
        /\ pending = r.pending /\ rec = r.rec /\ lim = r.lim

traceVars == <<up, restored, turn, agents, mark, pending, owed, told, stops, rec, lim, dlim, stopping, resume, i>>

TraceInit == Q!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
Debt == Q!Debt
NeverIdleTold == Q!NeverIdleTold
RestoredPaid == Q!RestoredPaid
MarkIsWork == Q!MarkIsWork
ServerStopResumed == Q!ServerStopResumed
PersonStopNotResumed == Q!PersonStopNotResumed
PersonStopEndsAgents == Q!PersonStopEndsAgents
ResumeLeaves == Q!ResumeLeaves
ReloadStopsOnlyWeaker == Q!ReloadStopsOnlyWeaker
ReloadKeepsTurn == Q!ReloadKeepsTurn
=============================================================================
