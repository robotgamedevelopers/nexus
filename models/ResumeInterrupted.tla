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
(* owed; a stop drops it, and the mark it kept tells the next server. A    *)
(* reload of the files changes no session's work. Only a stop is counted   *)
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
    rec         \* a recovery is owed for work its driver failed in (in memory: Supervisor owed_ and owedWork_)

vars == <<up, restored, turn, agents, mark, pending, owed, told, stops, rec>>

Working(s) == turn[s] \/ agents[s] \/ rec[s]

Init ==
    /\ up = TRUE /\ restored = S
    /\ turn = [s \in S |-> FALSE] /\ agents = [s \in S |-> FALSE] /\ mark = [s \in S |-> FALSE]
    /\ pending = [s \in S |-> FALSE] /\ owed = [s \in S |-> 0] /\ told = [s \in S |-> 0] /\ stops = 0
    /\ rec = [s \in S |-> FALSE]

\* A step of session s while the server serves: its work becomes t, a and r, and the mark is committed with it.
\* MarkOfWork is what the mark is of: both the turn and the agents (a mark that counted the turn alone is a witness,
\* replacing it in its config); a recovery owed for work keeps it too (Supervisor::markWorking).
MarkOfWork(t, a) == t \/ a
Commit(s, t, a, r) ==
    /\ turn' = [turn EXCEPT ![s] = t] /\ agents' = [agents EXCEPT ![s] = a] /\ rec' = [rec EXCEPT ![s] = r]
    /\ mark' = [mark EXCEPT ![s] = MarkOfWork(t, a) \/ r]

\* A turn begins: the person's prompt (or a bus message), or the server's own prompt if it waits. It settles a
\* recovery owed.
Begin(s) ==
    /\ up /\ s \in restored /\ ~turn[s]
    /\ Commit(s, TRUE, agents[s], FALSE)
    /\ pending' = [pending EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<up, restored, owed, told, stops>>

\* The AI starts background agents in its turn.
Spawn(s) ==
    /\ up /\ turn[s] /\ ~agents[s]
    /\ Commit(s, TRUE, TRUE, rec[s])
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>>

\* The turn ends (its done); background agents may run on.
EndTurn(s) ==
    /\ up /\ turn[s]
    /\ Commit(s, FALSE, agents[s], rec[s])
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>>

\* The last background agent ends.
AgentsDone(s) ==
    /\ up /\ agents[s]
    /\ Commit(s, turn[s], FALSE, rec[s])
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>>

\* The driver exits while the server runs: its turn is cut and its agents end with it. No prompt is written now. With
\* a turn open, a recovery is owed for its work unless the window's recoveries are spent (the code's choice, by its
\* count and clock: either branch).
DriverExitWith(s, Tell) ==
    /\ up /\ s \in restored /\ (turn[s] \/ agents[s])
    /\ \E r \in {FALSE, turn[s]} : Commit(s, FALSE, FALSE, r)
    /\ told' = IF Tell THEN [told EXCEPT ![s] = @ + 1] ELSE told
    /\ UNCHANGED <<up, restored, pending, owed, stops>>
DriverExit(s) == DriverExitWith(s, FALSE)

\* The server stops, cleanly or by a crash or a kill: no session's step commits after it. M is what the mark becomes
\* (the code keeps it; a server that cleared it as its drivers ended is a witness).
StopWith(M(_)) ==
    /\ up /\ stops < MaxStops
    /\ up' = FALSE /\ stops' = stops + 1
    /\ owed' = [s \in S |-> IF s \in restored /\ Working(s) THEN owed[s] + 1 ELSE owed[s]]
    /\ mark' = M(mark)
    /\ turn' = [s \in S |-> FALSE] /\ agents' = [s \in S |-> FALSE] /\ rec' = [s \in S |-> FALSE]
    /\ UNCHANGED <<restored, pending, told>>
Stop == StopWith(LAMBDA m : m)

\* A server starts on the store.
Start ==
    /\ ~up
    /\ up' = TRUE /\ restored' = {}
    /\ UNCHANGED <<turn, agents, mark, pending, owed, told, stops, rec>>

\* It restores session s, in one step: a marked session gets the server's prompt, and the mark is cleared. C says
\* whether the mark is cleared (a server that kept it is a witness).
RestoreWith(s, C) ==
    /\ up /\ s \notin restored
    /\ restored' = restored \cup {s}
    /\ IF mark[s]
       THEN /\ told' = [told EXCEPT ![s] = @ + 1] /\ pending' = [pending EXCEPT ![s] = TRUE]
            /\ mark' = [mark EXCEPT ![s] = ~C]
       ELSE UNCHANGED <<told, pending, mark>>
    /\ UNCHANGED <<up, turn, agents, owed, stops, rec>>
Restore(s) == RestoreWith(s, TRUE)

\* The recovery owed for s's work runs (Supervisor::recover): the same prompt is written in as a system prompt and
\* waits for a driver, and the mark clears with the debt. It is a failure's, not a stop's: neither owed nor told.
Recover(s) ==
    /\ up /\ s \in restored /\ rec[s]
    /\ Commit(s, turn[s], agents[s], FALSE)
    /\ pending' = [pending EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<up, restored, owed, told, stops>>

\* A reload of the files (ais.json, the drivers file): it moves no session's work and writes nothing in.
Reload == up /\ UNCHANGED vars

NextWith(R(_), Ex(_), St) ==
    \/ \E s \in S : Begin(s) \/ Spawn(s) \/ EndTurn(s) \/ AgentsDone(s) \/ R(s) \/ Ex(s) \/ Recover(s)
    \/ St \/ Start \/ Reload

Next == NextWith(Restore, DriverExit, Stop)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ up \in BOOLEAN /\ restored \subseteq S /\ stops \in 0 .. MaxStops
    /\ \A s \in S : turn[s] \in BOOLEAN /\ agents[s] \in BOOLEAN /\ mark[s] \in BOOLEAN /\ pending[s] \in BOOLEAN
                    /\ owed[s] \in Nat /\ told[s] \in Nat /\ rec[s] \in BOOLEAN

\* Exactly once: each stop that found a session working is told once, and nothing else is. What is owed and not yet
\* told is the mark, and it is never more than one.
Debt == \A s \in S : owed[s] = told[s] + (IF mark[s] /\ (~up \/ s \notin restored) THEN 1 ELSE 0)

\* Never told for nothing: no session is told more than the stops that found it working.
NeverIdleTold == \A s \in S : told[s] <= owed[s]

\* A server that has restored every session owes none: each one interrupted has been told.
RestoredPaid == up /\ restored = S => \A s \in S : told[s] = owed[s]

\* The mark is the work while the server serves a restored session.
MarkIsWork == \A s \in restored : up => mark[s] = Working(s)
=============================================================================
