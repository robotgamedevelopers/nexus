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
(* committed. A driver that exits while the server runs (its own restart)  *)
(* ends its work with it, and so clears the mark; a reload of the files    *)
(* changes no session's work. The next server restores each session       *)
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
    stops

vars == <<up, restored, turn, agents, mark, pending, owed, told, stops>>

Working(s) == turn[s] \/ agents[s]

Init ==
    /\ up = TRUE /\ restored = S
    /\ turn = [s \in S |-> FALSE] /\ agents = [s \in S |-> FALSE] /\ mark = [s \in S |-> FALSE]
    /\ pending = [s \in S |-> FALSE] /\ owed = [s \in S |-> 0] /\ told = [s \in S |-> 0] /\ stops = 0

\* A step of session s while the server serves: its work becomes t and a, and the mark is committed with it.
\* MarkOfWork is what the mark is of: both the turn and the agents (a mark that counted the turn alone is a witness,
\* replacing it in its config).
MarkOfWork(t, a) == t \/ a
Commit(s, t, a) ==
    /\ turn' = [turn EXCEPT ![s] = t] /\ agents' = [agents EXCEPT ![s] = a]
    /\ mark' = [mark EXCEPT ![s] = MarkOfWork(t, a)]

\* A turn begins: the person's prompt (or a bus message), or the server's own prompt if it waits.
Begin(s) ==
    /\ up /\ s \in restored /\ ~turn[s]
    /\ Commit(s, TRUE, agents[s])
    /\ pending' = [pending EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<up, restored, owed, told, stops>>

\* The AI starts background agents in its turn.
Spawn(s) ==
    /\ up /\ turn[s] /\ ~agents[s]
    /\ Commit(s, TRUE, TRUE)
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>>

\* The turn ends (its done); background agents may run on.
EndTurn(s) ==
    /\ up /\ turn[s]
    /\ Commit(s, FALSE, agents[s])
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>>

\* The last background agent ends.
AgentsDone(s) ==
    /\ up /\ agents[s]
    /\ Commit(s, turn[s], FALSE)
    /\ UNCHANGED <<up, restored, pending, owed, told, stops>>

\* The driver exits while the server runs: its turn is cut and its agents end with it. No prompt is written.
DriverExitWith(s, Tell) ==
    /\ up /\ s \in restored /\ Working(s)
    /\ Commit(s, FALSE, FALSE)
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
    /\ turn' = [s \in S |-> FALSE] /\ agents' = [s \in S |-> FALSE]
    /\ UNCHANGED <<restored, pending, told>>
Stop == StopWith(LAMBDA m : m)

\* A server starts on the store.
Start ==
    /\ ~up
    /\ up' = TRUE /\ restored' = {}
    /\ UNCHANGED <<turn, agents, mark, pending, owed, told, stops>>

\* It restores session s, in one step: a marked session gets the server's prompt, and the mark is cleared. C says
\* whether the mark is cleared (a server that kept it is a witness).
RestoreWith(s, C) ==
    /\ up /\ s \notin restored
    /\ restored' = restored \cup {s}
    /\ IF mark[s]
       THEN /\ told' = [told EXCEPT ![s] = @ + 1] /\ pending' = [pending EXCEPT ![s] = TRUE]
            /\ mark' = [mark EXCEPT ![s] = ~C]
       ELSE UNCHANGED <<told, pending, mark>>
    /\ UNCHANGED <<up, turn, agents, owed, stops>>
Restore(s) == RestoreWith(s, TRUE)

\* A reload of the files (ais.json, the drivers file): it moves no session's work and writes nothing in.
Reload == up /\ UNCHANGED vars

NextWith(R(_), Ex(_), St) ==
    \/ \E s \in S : Begin(s) \/ Spawn(s) \/ EndTurn(s) \/ AgentsDone(s) \/ R(s) \/ Ex(s)
    \/ St \/ Start \/ Reload

Next == NextWith(Restore, DriverExit, Stop)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ up \in BOOLEAN /\ restored \subseteq S /\ stops \in 0 .. MaxStops
    /\ \A s \in S : turn[s] \in BOOLEAN /\ agents[s] \in BOOLEAN /\ mark[s] \in BOOLEAN /\ pending[s] \in BOOLEAN
                    /\ owed[s] \in Nat /\ told[s] \in Nat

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
