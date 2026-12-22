------------------------- MODULE RpcChildAgentsTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's      *)
(* child-agent count (drivers/rpc/nexus_rpc: serve, Turn.run, Turn.idle,   *)
(* Turn.release, Turn.child_agents, Turn.reaped, Turn.say_busy, and the    *)
(* backends' trackers CodexAgents, GrokAgents, MuseAgents and              *)
(* AntigravityAgents behind codex, acp and muse) is a behaviour of         *)
(* RpcChildAgents.tla. The trace is written by                             *)
(* drivers/rpc/child_agents_walk.py as RpcChildAgentsTraceData.tla beside   *)
(* this module; each seed walks one harness (seed mod 4: Codex, Grok, Muse, *)
(* Antigravity), and TraceKeeps and TraceParks say whether that harness    *)
(* keeps its host for its agents, or parks it.                             *)
(* Each record names the step and the state after it; TraceMatches        *)
(* requires the spec's to equal the code's, and a step the spec cannot     *)
(* take is a deadlock. The model's invariants are checked on the trace.    *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - the harness: a fake app server per harness in the walk's process,     *)
(*   speaking each one's protocol as recorded (fixtures/*-subagent-*.json): *)
(*   its handshake, the agents' starts and ends as the harness reports      *)
(*   them, in each of the forms the tracker reads, the parent's turn        *)
(*   completing, failing, and closing. `running` is the walk's truth of    *)
(*   which agents have work; an end never reported is the walk dropping    *)
(*   one without a word. `hq` is the walk's own ledger of the agent        *)
(*   notifications written and not yet taken by a tracker: each one is     *)
(*   tagged, and the tracker's call on it is the read;                     *)
(* - the server and the person: the walk sends, stops (a stop of the open  *)
(*   turn fails it; with none open it releases a kept host), passes the    *)
(*   idle grace on the event loop's clock, reads the driver's lines one at  *)
(*   a time (count, busy and done; a wake is RpcWake's, and left out), and *)
(*   restarts the driver; `dq` and the server's state are the walk's;      *)
(* - the crash: the driver's stdin closing (serve's end, as when the       *)
(*   server ends it), which abandons its turn and host writing nothing.    *)
(* - Muse's spawn calls (seed 3 and every fourth after): the walk plays    *)
(*   the AI's subagent_spawn call (its toolCall item started, with its     *)
(*   task name, and completed or failed), and the item of the child the    *)
(*   call makes under main/<task name>/, while the call is open or after   *)
(*   its answer. maker, calls and blamed are the model's own, not the      *)
(*   code's: the walk names each start's call (r.c), and TLC holds         *)
(*   OwnChildOnly on the trace.                                            *)
(* The driver's own state (open, host, known, reported, busy) is read off  *)
(* the real Turn and tracker (stalled, and MuseAgents' waiting, spawns,    *)
(* tied and named too: a stall is the driver's own timer,                  *)
(* Turn._stall_check, on the loop's clock, which only the walk moves, or   *)
(* a failed spawn call's; a step is a sub-agent's own tool call); a send's *)
(* noted is whether the prompt the                                         *)
(* harness was given carries the driver's note on a restart that never     *)
(* happened (backends.reload_note), and must be exactly when it is owed.   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, RpcChildAgentsTraceData

VARIABLES turns, work, open, host, running, spawned, hq, known, reported, busy, dq, sOpen, sCount, sBusy, up,
          falseRestart, fresh, falseNotice, toldEnded, stalled, waiting, maker, calls, spawns, tied, named, blamed, i

M == INSTANCE RpcChildAgents WITH Agents <- TraceAgents, MaxTurn <- TraceMaxTurn, MaxWork <- TraceMaxWork,
                                  Keeps <- TraceKeeps, Parks <- TraceParks, Calls <- TraceCalls,
                                  Tasks <- TraceTasks, Ties <- "turn"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"          -> M!Send /\ r.noted = M!NoteOwed
      [] r.op = "start"         -> M!StartAs(r.a, r.c, r.w)
      [] r.op = "call"          -> M!CallStart(r.c, r.t)
      [] r.op = "callok"        -> M!CallEnd(r.c, TRUE)
      [] r.op = "callfail"      -> M!CallEnd(r.c, FALSE)
      [] r.op = "step"          -> M!Step(r.a)
      [] r.op = "stall"         -> M!Stall(r.stalled \ stalled)
      [] r.op = "finish-told"   -> M!Finish(r.a, TRUE)
      [] r.op = "finish-untold" -> M!Finish(r.a, FALSE)
      [] r.op = "complete"      -> M!ParentDone
      [] r.op = "read"          -> M!ReadWith(TRUE, TRUE, FALSE)
      [] r.op = "end"           -> M!ReadWith(TRUE, TRUE, r.keep)
      [] r.op = "fail"          -> IF r.keep THEN M!Refuse ELSE M!FailWith(TRUE)
      [] r.op = "release"       -> M!Release
      [] r.op = "serve"         -> M!Serve
      [] r.op = "crash"         -> M!Crash
      [] r.op = "restart"       -> M!Restart
      [] OTHER                  -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ up = r.up /\ open = r.open /\ host = r.host /\ running = r.running /\ known = r.known
             /\ reported = r.reported /\ busy = r.busy /\ hq = r.hq /\ dq = r.dq /\ sOpen = r.sOpen
             /\ sCount = r.sCount /\ sBusy = r.sBusy /\ stalled = r.stalled
             /\ waiting = r.waiting /\ spawns = r.spawns /\ tied = r.tied /\ named = r.named

traceVars == <<turns, work, open, host, running, spawned, hq, known, reported, busy, dq, sOpen, sCount, sBusy, up,
               falseRestart, fresh, falseNotice, toldEnded, stalled, waiting, maker, calls, spawns, tied, named, blamed,
               i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
RpcChildAgentsSpec == M!SafeSpec
TypeOK == M!TypeOK
DrainSafe == M!DrainSafe
NeverUnder == M!NeverUnder
ShownCovers == M!ShownCovers
ZeroWhenIdle == M!ZeroWhenIdle
ParkedQuiet == M!ParkedQuiet
NoFalseRestart == M!NoFalseRestart
NoFalseNotice == M!NoFalseNotice
NoPhantomEnded == M!NoPhantomEnded
CountIsLive == M!CountIsLive
StalledWaits == M!StalledWaits
OwnChildOnly == M!OwnChildOnly
=============================================================================
