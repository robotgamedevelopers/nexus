------------------------- MODULE ResumeInterrupted -------------------------
(***************************************************************************)
(* An AI that was working when nexus-server stopped is told to go on when *)
(* the server starts again, exactly once per stop; an AI that was idle is  *)
(* told nothing (Glenn, 2026-11-29: "Only do it for AIs that were working *)
(* at the time the nexus server stopped.").                                *)
(*                                                                         *)
(* Working is a turn open, or background agents its driver reports with no *)
(* turn open (Supervisor::childAgents_). Each session's step commits its   *)
(* durable state whole (the store), and with it the mark: whether the AI   *)
(* works (DriverState::working, Supervisor::markWorking). Once the server  *)
(* is stopping the mark is no longer written, so the stop's own ending of  *)
(* the drivers leaves it as it was; a crash or a kill leaves it as last    *)
(* committed. A driver that exits while the server runs ends its work     *)
(* with it: with a turn open it is owed a recovery (Supervisor::owe, with  *)
(* work), which keeps the mark until it runs and writes the same prompt in *)
(* (Supervisor::recover; Glenn, 2026-11-30: "AIs should not go red cursor  *)
(* overnight ideally."), and with the window's recoveries spent, or no     *)
(* turn open, it clears the mark. A turn that opens settles a recovery     *)
(* owed; a stop drops it, and the mark it kept tells the next server.      *)
(* Only a stop is counted                                                  *)
(* in owed and told: a recovery's prompt is Supervisor.tla's (Recover,     *)
(* OwedWorkSurvives). The next server restores each session                *)
(* (Drivers::start, one store step each, and it may crash between them):   *)
(* a marked session gets "The session was interrupted. Please continue" as *)
(* a system prompt, waiting first, and the mark cleared, in one step (the  *)
(* Supervisor's constructor). That prompt is written as a turn once a      *)
(* driver is up (Supervisor.tla, AtMostOnce). A system prompt shows        *)
(* nothing, as a driver's wake does: the AI's turn is what the transcript  *)
(* shows (Glenn, 2026-11-30; Supervisor.tla NoSystemPromptAsPerson, and    *)
(* LoopPass.tla's, where the transcript is modelled; this module counts    *)
(* only what is owed and told).                                            *)
(*                                                                         *)
(* owed counts the stops that found the session working; told counts the  *)
(* prompts the server wrote in for it. Supervisor.tla Restarted is this    *)
(* rule over the supervisor's whole state, bound to the code by            *)
(* tests/server/supervisor_walk; this module adds the background agents    *)
(* and several sessions.                                                   *)
(*                                                                         *)
(* The server's own stops while it runs (Glenn, 2026-11-30: "We aim not to *)
(* interrupt AIs, and when we do, ask them to please continue. It's not    *)
(* hard!"). A reload sets each AI's limit (lim); a session's driver runs   *)
(* under the limit it started with (dlim). A reload never stops a turn but *)
(* to keep the limit: tightened under a turn on a driver started without   *)
(* it, the server stops that turn now (the one change that cannot wait,    *)
(* AGENTS.md's locked limit rule; Supervisor::stopWeaker) and in the same  *)
(* step puts the same prompt first among the waiting prompts, so the AI is *)
(* told to go on, with nobody's nudge, once the turn is done and a driver  *)
(* started under the limit is up (resume: a prompt to go on owed for a     *)
(* stop of the server's). Every other change waits for the turn's end. The *)
(* person's stop (Esc, /stop) is never followed by the prompt: one that    *)
(* finds the server's stop under way takes its prompt back. A driver whose *)
(* limit is no longer its AI's is ended once no turn is open, its          *)
(* background agents with it (Supervisor::retire).                         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS
    S,          \* the sessions
    MaxStops    \* how many times the server stops (cleanly or not)

VARIABLES
    up,         \* the server serves
    restored,   \* the sessions the serving server has restored
    turn,       \* a turn is open
    agents,     \* background agents run
    mark,       \* durable: the AI was working as last committed
    pending,    \* the server's prompt waits for a driver
    owed,       \* stops that found the session working
    told,       \* prompts the server wrote in
    stops,
    rec,        \* a recovery is owed for work its driver failed in (in memory: Supervisor owed_ and owedWork_)
    lim,        \* the AI's limit in ais.json, as the last reload set it
    dlim,       \* the limit the session's driver runs under: the alive one's, or the next one's
    stopping,   \* whose stop of the open turn is under way: "none", "server" or "person"
    resume      \* a prompt to go on is owed for a turn the server stopped (a ghost)

vars == <<up, restored, turn, agents, mark, pending, owed, told, stops, rec, lim, dlim, stopping, resume>>
new == <<lim, dlim, stopping, resume>>

Working(s) == turn[s] \/ agents[s] \/ rec[s]

Init ==
    /\ up = TRUE /\ restored = S
    /\ turn = [s \in S |-> FALSE] /\ agents = [s \in S |-> FALSE] /\ mark = [s \in S |-> FALSE]
    /\ pending = [s \in S |-> FALSE] /\ owed = [s \in S |-> 0] /\ told = [s \in S |-> 0] /\ stops = 0
    /\ rec = [s \in S |-> FALSE]
    /\ lim = [s \in S |-> TRUE] /\ dlim = [s \in S |-> TRUE]
    /\ stopping = [s \in S |-> "none"] /\ resume = [s \in S |-> FALSE]

\* A step of session s while the server serves: its work becomes t, a and r, and the mark is committed with it.
\* MarkOfWork is what the mark is of: both the turn and the agents (a mark that counted the turn alone is a witness,
\* replacing it in its config); a recovery owed for work keeps it too (Supervisor::markWorking).
MarkOfWork(t, a) == t \/ a
Commit(s, t, a, r) ==
    /\ turn' = [turn EXCEPT ![s] = t] /\ agents' = [agents EXCEPT ![s] = a] /\ rec' = [rec EXCEPT ![s] = r]
    /\ mark' = [mark EXCEPT ![s] = MarkOfWork(t, a) \/ r]

\* Background agents still running hold the ending of a driver under another limit than its AI's now, unless the
\* change tightened the limit (Glenn, 2026-11-30: "We aim not to interrupt AIs"): it is ended once they are done
\* (AgentsDone), and nothing is written to it meanwhile (Supervisor::retireWaits). AgentsWait is TRUE; the witness
\* WResumeAgentsCut replaces it with FALSE, the code before 2026-11-30, which ended them at the reload.
AgentsWait == TRUE
Waits(s, l, d) == AgentsWait /\ agents[s] /\ d # l /\ ~(l /\ ~d)
Held(s) == ~turn[s] /\ Waits(s, lim[s], dlim[s])

\* A turn begins: the person's prompt (or a bus message), or the server's own prompt if it waits. It settles a
\* recovery owed. Not while the driver's ending waits for its agents (Held): the prompt waits with it.
Begin(s) ==
    /\ up /\ s \in restored /\ ~turn[s] /\ ~Held(s)
    /\ Commit(s, TRUE, agents[s], FALSE)
    /\ pending' = [pending EXCEPT ![s] = FALSE]
    /\ resume' = [resume EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<up, restored, owed, told, stops, lim, dlim, stopping>>

\* The AI starts background agents in its turn.
Spawn(s) ==
    /\ up /\ turn[s] /\ ~agents[s]
    /\ Commit(s, TRUE, TRUE, rec[s])
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>> /\ UNCHANGED new

\* The turn ends (its done); background agents may run on. A driver under another limit than its AI's now is ended
\* (Supervisor::retire), its agents with it, and the next starts under the AI's. A driver kept, with the server's prompt
\* waiting, is written it at once: the next turn opens in the same step (Supervisor::writeNext).
EndTurn(s) ==
    /\ up /\ turn[s]
    /\ LET kept == dlim[s] = lim[s]
           waits == Waits(s, lim[s], dlim[s])
           next == kept /\ pending[s]
       IN /\ Commit(s, next, (kept \/ waits) /\ agents[s], rec[s] /\ ~next)
          /\ pending' = [pending EXCEPT ![s] = pending[s] /\ ~next]
          /\ resume' = [resume EXCEPT ![s] = resume[s] /\ ~next]
          /\ dlim' = [dlim EXCEPT ![s] = IF waits THEN dlim[s] ELSE lim[s]]
    /\ stopping' = [stopping EXCEPT ![s] = "none"]
    /\ UNCHANGED <<up, restored, owed, told, stops, lim>>

\* The last background agent ends. A driver whose ending waited for them is ended now, and the next starts under the
\* AI's limit.
AgentsDone(s) ==
    /\ up /\ agents[s]
    /\ Commit(s, turn[s], FALSE, rec[s])
    /\ dlim' = [dlim EXCEPT ![s] = IF turn[s] THEN dlim[s] ELSE lim[s]]
    /\ UNCHANGED <<up, restored, pending, owed, told, stops, lim, stopping, resume>>

\* The driver exits while the server runs: its turn is cut and its agents end with it. No prompt is written now. With
\* a turn open, a recovery is owed for its work unless the window's recoveries are spent (the code's choice, by its
\* count and clock: either branch).
DriverExitWith(s, Tell) ==
    /\ up /\ s \in restored /\ (turn[s] \/ agents[s])
    /\ \E r \in {FALSE, turn[s]} : Commit(s, FALSE, FALSE, r)
    /\ told' = IF Tell THEN [told EXCEPT ![s] = @ + 1] ELSE told
    /\ dlim' = [dlim EXCEPT ![s] = lim[s]]
    /\ stopping' = [stopping EXCEPT ![s] = "none"]
    /\ UNCHANGED <<up, restored, pending, owed, stops, lim, resume>>
DriverExit(s) == DriverExitWith(s, FALSE)

\* The server stops, cleanly or by a crash or a kill: no session's step commits after it. M is what the mark becomes
\* (the code keeps it; a server that cleared it as its drivers ended is a witness).
StopWith(M(_)) ==
    /\ up /\ stops < MaxStops
    /\ up' = FALSE /\ stops' = stops + 1
    /\ owed' = [s \in S |-> IF s \in restored /\ Working(s) THEN owed[s] + 1 ELSE owed[s]]
    /\ mark' = M(mark)
    /\ turn' = [s \in S |-> FALSE] /\ agents' = [s \in S |-> FALSE] /\ rec' = [s \in S |-> FALSE]
    /\ dlim' = lim /\ stopping' = [s \in S |-> "none"]
    /\ UNCHANGED <<restored, pending, told, lim, resume>>
Stop == StopWith(LAMBDA m : m)

\* A server starts on the store.
Start ==
    /\ ~up
    /\ up' = TRUE /\ restored' = {}
    /\ UNCHANGED <<turn, agents, mark, pending, owed, told, stops, rec>> /\ UNCHANGED new

\* It restores session s, in one step: a marked session gets the server's prompt, and the mark is cleared. C says
\* whether the mark is cleared (a server that kept it is a witness).
RestoreWith(s, C) ==
    /\ up /\ s \notin restored
    /\ restored' = restored \cup {s}
    /\ IF mark[s]
       THEN /\ told' = [told EXCEPT ![s] = @ + 1] /\ pending' = [pending EXCEPT ![s] = TRUE]
            /\ mark' = [mark EXCEPT ![s] = ~C]
       ELSE UNCHANGED <<told, pending, mark>>
    /\ UNCHANGED <<up, turn, agents, owed, stops, rec>> /\ UNCHANGED new
Restore(s) == RestoreWith(s, TRUE)

\* The recovery owed for s's work runs (Supervisor::recover): the same prompt is written in as a system prompt and
\* waits for a driver, and the mark clears with the debt. It is a failure's, not a stop's: neither owed nor told.
Recover(s) ==
    /\ up /\ s \in restored /\ rec[s]
    /\ Commit(s, turn[s], agents[s], FALSE)
    /\ pending' = [pending EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<up, restored, owed, told, stops>> /\ UNCHANGED new

\* Time passes, or a reload changes nothing of the sessions': nothing moves.
Tick == up /\ UNCHANGED vars

\* What the server's own stop of a turn does beside the stop: puts the prompt to go on first (TRUE; the witness
\* WResumeServerStopUntold replaces it with FALSE, the code before 2026-11-30, which left Stella stopped until she was
\* nudged by hand).
ServerStopTells == TRUE
\* Whether the server stops a turn for a change of the limit only where the turn's driver runs weaker than its AI's
\* limit now (TRUE; the witness WReloadStopsTurn replaces it with FALSE: a reload stops the turn for any change of the
\* limit, as the code stopped one for a change of its account's login before 2026-11-30).
StopsOnlyWeaker == TRUE
\* Whether the person's stop takes back the prompt the server's stop of the same turn put first (TRUE; the witness
\* WResumePersonStopTold replaces it with FALSE: a turn the person stopped would be told to go on).
PersonTakesBack == TRUE

\* A reload sets the AI of session s's limit to v (the walk's AIs, one per session). A turn open on a driver started
\* without the limit now asked for is stopped by the server, and the prompt to go on put first; any other change
\* leaves a turn as it is, to its end. With no turn open a driver under another limit than v is ended now (retire),
\* background agents with it, and the next starts under v.
ReloadLimit(s, v) ==
    /\ up /\ s \in restored
    /\ lim' = [lim EXCEPT ![s] = v]
    /\ IF turn[s]
       THEN IF stopping[s] = "none" /\ ((v /\ ~dlim[s]) \/ (~StopsOnlyWeaker /\ v # lim[s]))
            THEN /\ stopping' = [stopping EXCEPT ![s] = "server"]
                 /\ pending' = [pending EXCEPT ![s] = @ \/ ServerStopTells]
                 /\ resume' = [resume EXCEPT ![s] = TRUE]
                 /\ UNCHANGED <<turn, agents, mark, rec, dlim>>
            ELSE UNCHANGED <<turn, agents, mark, rec, pending, stopping, resume, dlim>>
       ELSE IF agents[s] /\ dlim[s] # v /\ ~Waits(s, v, dlim[s])
            \* A wall cannot wait: the driver is ended now, its agents with it, and the AI told to go on as for a
            \* stopped turn (Supervisor::stopWeaker).
            THEN /\ Commit(s, FALSE, FALSE, rec[s])
                 /\ dlim' = [dlim EXCEPT ![s] = v]
                 /\ pending' = [pending EXCEPT ![s] = @ \/ (ServerStopTells /\ AgentsWait)]
                 /\ resume' = [resume EXCEPT ![s] = AgentsWait]
                 /\ UNCHANGED stopping
            ELSE /\ UNCHANGED <<turn, agents, mark, rec, pending, stopping, resume>>
                 /\ dlim' = [dlim EXCEPT ![s] = IF Waits(s, v, dlim[s]) THEN dlim[s] ELSE v]
    /\ UNCHANGED <<up, restored, owed, told, stops>>

\* The person's stop of the open turn (Esc, /stop): it is never told to go on. One that finds the server's stop under
\* way takes back the prompt that stop put first (Supervisor::stop).
PersonStop(s) ==
    /\ up /\ turn[s] /\ stopping[s] # "person"
    /\ stopping' = [stopping EXCEPT ![s] = "person"]
    /\ IF stopping[s] = "server" /\ PersonTakesBack
       THEN pending' = [pending EXCEPT ![s] = FALSE] /\ resume' = [resume EXCEPT ![s] = FALSE]
       ELSE UNCHANGED <<pending, resume>>
    /\ UNCHANGED <<up, restored, turn, agents, mark, owed, told, stops, rec, lim, dlim>>

NextWith(R(_), Ex(_), St) ==
    \/ \E s \in S : Begin(s) \/ Spawn(s) \/ EndTurn(s) \/ AgentsDone(s) \/ R(s) \/ Ex(s) \/ Recover(s)
                    \/ PersonStop(s) \/ \E v \in BOOLEAN : ReloadLimit(s, v)
    \/ St \/ Start \/ Tick

Next == NextWith(Restore, DriverExit, Stop)

Spec == Init /\ [][Next]_vars

\* The fairness a resume needs: a turn the server stopped ends (the stop's deadline ends a driver that ignores it), a
\* server that stopped starts again and restores its sessions, and the prompt waiting is written once a driver is up.
LiveSpec == Spec /\ \A s \in S : WF_vars(EndTurn(s)) /\ WF_vars(Begin(s)) /\ WF_vars(Restore(s))
                 /\ WF_vars(Start)

TypeOK ==
    /\ up \in BOOLEAN /\ restored \subseteq S /\ stops \in 0 .. MaxStops
    /\ \A s \in S : turn[s] \in BOOLEAN /\ agents[s] \in BOOLEAN /\ mark[s] \in BOOLEAN /\ pending[s] \in BOOLEAN
                    /\ owed[s] \in Nat /\ told[s] \in Nat /\ rec[s] \in BOOLEAN
                    /\ lim[s] \in BOOLEAN /\ dlim[s] \in BOOLEAN /\ resume[s] \in BOOLEAN
                    /\ stopping[s] \in {"none", "server", "person"} /\ (stopping[s] # "none" => turn[s])

\* Exactly once: each stop that found a session working is told once, and nothing else is. What is owed and not yet
\* told is the mark, and it is never more than one.
Debt == \A s \in S : owed[s] = told[s] + (IF mark[s] /\ (~up \/ s \notin restored) THEN 1 ELSE 0)

\* Never told for nothing: no session is told more than the stops that found it working.
NeverIdleTold == \A s \in S : told[s] <= owed[s]

\* A server that has restored every session owes none: each one interrupted has been told.
RestoredPaid == up /\ restored = S => \A s \in S : told[s] = owed[s]

\* The mark is the work while the server serves a restored session.
MarkIsWork == \A s \in restored : up => mark[s] = Working(s)

\* A turn the server stopped is told to go on: from the step of the stop, the prompt to go on waits until a turn opens
\* with it (ServerStopResumed, with Resumed under LiveSpec).
ServerStopResumed == \A s \in S : resume[s] => pending[s]

\* ... and the debt leaves only by that turn opening, or by the person's stop of the turn the server was stopping.
ResumeLeaves ==
    [][\A s \in S : resume[s] /\ ~resume'[s] => (turn'[s] /\ ~pending'[s]) \/ stopping'[s] = "person"]_vars

\* ... and is paid: the AI is told, with nobody's nudge (LiveSpec).
Resumed == \A s \in S : resume[s] ~> ~resume[s]

\* A turn the person stopped is never told to go on.
PersonStopNotResumed == \A s \in S : stopping[s] = "person" => ~pending[s]

\* A reload that loosens the limit (or puts it back) leaves background agents running with no turn open (Glenn,
\* 2026-11-30: "We aim not to interrupt AIs").
ReloadKeepsAgents ==
    [][\A s \in S : agents[s] /\ ~turn[s] /\ lim'[s] # lim[s] /\ ~(lim'[s] /\ ~dlim[s]) => agents'[s]]_vars

\* A reload never stops a turn but to keep the limit: the server stops one only where its driver runs without the
\* limit its AI has now (Glenn, 2026-11-30: "We aim not to interrupt AIs").
ReloadStopsOnlyWeaker ==
    [][\A s \in S : stopping[s] = "none" /\ stopping'[s] = "server" => lim'[s] /\ ~dlim[s]]_vars

\* A turn open is never ended by a reload: only by its done, its driver's exit, the person's stop or a server stop.
ReloadKeepsTurn == [][\A s \in S : turn[s] /\ lim' # lim => turn'[s]]_vars
=============================================================================
