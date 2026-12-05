------------------------------ MODULE EndedWork ------------------------------
(***************************************************************************)
(* What became of an AI's background work when its driver ended, told to  *)
(* the AI once, across restarts, and never guessed (docs/coming-back.md,   *)
(* "What became of your previous driver's background work"; the AIs       *)
(* living in nexus, 2026-12-05, after a failed swap: "What is still       *)
(* alive, and would starting it again do it twice?").                     *)
(*                                                                         *)
(* A session's driver runs (alive) or not. Two durable things are kept in *)
(* its driver record (store tag 0xAE): the mark live, set in the step     *)
(* that starts a driver and cleared in the step that sees it end          *)
(* (Supervisor::startDriver, exited), and the facts owed to the AI (seen  *)
(* and unknown, each a count of lines; Supervisor::noteEndedWork). A      *)
(* driver nexus sees end (its own exit, or the server's clean stop ending *)
(* it) owes one seen fact: what it ran, ended by nexus, finished or left  *)
(* running, each by name. A server that ends without seeing its drivers   *)
(* end (a crash, a kill, a failed swap) leaves the mark; the next server, *)
(* restoring the session, owes one unknown fact for it and clears the     *)
(* mark in the same step (Supervisor's constructor).                      *)
(*                                                                         *)
(* Telling is three steps, never one (Stella's review of #1015): the      *)
(* store's step that writes the send carrying the facts (Write: carried,  *)
(* durable, the facts kept), the bytes reaching the driver (Pipe: what    *)
(* the AI received; a crash before it loses them in flight), and the      *)
(* driver's confirmation of that turn (Confirm), which alone clears the   *)
(* facts. A restart or a driver's end with the notice carried and not     *)
(* confirmed clears carried, so the next send writes it again, labelled   *)
(* possibly repeated: a fact may reach the AI twice, never zero times.    *)
(*                                                                         *)
(* endsSeen and endsUnseen count the driver ends of each kind; toldSeen   *)
(* and toldUnknown what the AI was told. Nothing in memory survives a     *)
(* stop: only the store's mark and facts do.                              *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    S,          \* the sessions
    MaxStops,   \* how many times the server stops (cleanly or not)
    MaxEnds     \* how many times a driver ends while the server runs

VARIABLES
    up,         \* the server serves
    restored,   \* the sessions the serving server has restored
    alive,      \* a driver process runs for the session
    live,       \* durable: a driver was started that no server has seen end
    seen,       \* durable: facts owed of driver ends nexus saw
    unknown,    \* durable: facts owed of driver ends no server saw
    carried,    \* durable: a send carrying the facts owed was committed (DriverState::endedWorkTurn # 0)
    arrived,    \* in memory: that send's bytes reached the driver now running
    endsSeen, endsUnseen,   \* ghosts: the driver ends of each kind
    gotSeen, gotUnknown,    \* ghosts: the facts the AI received, repeats counted
    confSeen, confUnknown,  \* ghosts: the facts cleared by a confirmation
    stops, ends

vars == <<up, restored, alive, live, seen, unknown, carried, arrived, endsSeen, endsUnseen, gotSeen, gotUnknown,
          confSeen, confUnknown, stops, ends>>
ghosts == <<endsSeen, endsUnseen, gotSeen, gotUnknown, confSeen, confUnknown>>

Zero == [s \in S |-> 0]
No == [s \in S |-> FALSE]

Init ==
    /\ up = TRUE /\ restored = S /\ alive = No /\ live = No /\ seen = Zero /\ unknown = Zero
    /\ carried = No /\ arrived = No
    /\ endsSeen = Zero /\ endsUnseen = Zero /\ gotSeen = Zero /\ gotUnknown = Zero /\ confSeen = Zero
    /\ confUnknown = Zero /\ stops = 0 /\ ends = 0

\* A driver starts: the mark is durable in the step that starts it, before the process runs.
StartDriver(s) ==
    /\ up /\ s \in restored /\ ~alive[s]
    /\ alive' = [alive EXCEPT ![s] = TRUE] /\ live' = [live EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<up, restored, seen, unknown, carried, arrived, ghosts, stops, ends>>

\* nexus sees the driver end (it exited, or nexus ended it): one fact owed and the mark cleared, in one step; a notice
\* carried to it and not confirmed is to be written again (Supervisor::exited: endedWorkRepeat 2).
DriverExit(s) ==
    /\ up /\ s \in restored /\ alive[s] /\ ends < MaxEnds
    /\ live' = [live EXCEPT ![s] = FALSE] /\ alive' = [alive EXCEPT ![s] = FALSE]
    /\ seen' = [seen EXCEPT ![s] = @ + 1] /\ endsSeen' = [endsSeen EXCEPT ![s] = @ + 1]
    /\ carried' = [carried EXCEPT ![s] = FALSE] /\ arrived' = [arrived EXCEPT ![s] = FALSE]
    /\ ends' = ends + 1
    /\ UNCHANGED <<up, restored, unknown, endsUnseen, gotSeen, gotUnknown, confSeen, confUnknown, stops>>

\* The store's step of the send that carries the facts owed: they stay owed, the send is marked carried. OneStep says
\* whether this step also counts them told and clears them (FALSE; the witness WEndedWorkOneStep, the code before
\* Stella's review of #1015, treats the commit as the delivery).
OneStep == FALSE
Write(s) ==
    /\ up /\ s \in restored /\ alive[s] /\ ~carried[s] /\ seen[s] + unknown[s] > 0
    /\ IF OneStep
       THEN /\ confSeen' = [confSeen EXCEPT ![s] = @ + seen[s]] /\ confUnknown' = [confUnknown EXCEPT ![s] = @ + unknown[s]]
            /\ seen' = [seen EXCEPT ![s] = 0] /\ unknown' = [unknown EXCEPT ![s] = 0]
            /\ UNCHANGED carried
       ELSE /\ carried' = [carried EXCEPT ![s] = TRUE]
            /\ UNCHANGED <<seen, unknown, confSeen, confUnknown>>
    /\ UNCHANGED <<up, restored, alive, live, arrived, endsSeen, endsUnseen, gotSeen, gotUnknown, stops, ends>>

\* The bytes reach the driver: the AI has the facts (a crash before this step loses them in flight).
Pipe(s) ==
    /\ up /\ alive[s] /\ carried[s] /\ ~arrived[s]
    /\ arrived' = [arrived EXCEPT ![s] = TRUE]
    /\ gotSeen' = [gotSeen EXCEPT ![s] = @ + seen[s]] /\ gotUnknown' = [gotUnknown EXCEPT ![s] = @ + unknown[s]]
    /\ UNCHANGED <<up, restored, alive, live, seen, unknown, carried, endsSeen, endsUnseen, confSeen, confUnknown,
                   stops, ends>>

\* The driver speaks of the turn that carried them: confirmed, and only now cleared (Clears; a witness keeps them).
Clears == TRUE
Confirm(s) ==
    /\ up /\ alive[s] /\ arrived[s]
    /\ confSeen' = [confSeen EXCEPT ![s] = @ + seen[s]] /\ confUnknown' = [confUnknown EXCEPT ![s] = @ + unknown[s]]
    /\ seen' = IF Clears THEN [seen EXCEPT ![s] = 0] ELSE seen
    /\ unknown' = IF Clears THEN [unknown EXCEPT ![s] = 0] ELSE unknown
    /\ carried' = [carried EXCEPT ![s] = FALSE] /\ arrived' = [arrived EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<up, restored, alive, live, endsSeen, endsUnseen, gotSeen, gotUnknown, stops, ends>>

\* A clean stop: nexus ends every driver it runs and sees each end, then stops. Kept says what of the facts the stop
\* leaves in the store (the identity; a witness drops them, as an in-memory note did). Only the marks of the drivers it
\* ends are cleared: a session not yet restored keeps its mark for the next server.
Kept(f) == f
CleanStop ==
    /\ up /\ stops < MaxStops
    /\ up' = FALSE /\ stops' = stops + 1
    /\ alive' = No /\ arrived' = No
    /\ live' = [s \in S |-> live[s] /\ ~alive[s]]
    /\ seen' = Kept([s \in S |-> seen[s] + (IF alive[s] THEN 1 ELSE 0)])
    /\ endsSeen' = [s \in S |-> endsSeen[s] + (IF alive[s] THEN 1 ELSE 0)]
    /\ carried' = [s \in S |-> carried[s] /\ ~alive[s]]
    /\ UNCHANGED <<restored, unknown, endsUnseen, gotSeen, gotUnknown, confSeen, confUnknown, ends>>

\* A crash, a kill or a failed swap: no step is taken after it. Its drivers end unseen; the durable marks stay, and
\* what was in flight is lost.
Crash ==
    /\ up /\ stops < MaxStops
    /\ up' = FALSE /\ stops' = stops + 1
    /\ alive' = No /\ arrived' = No
    /\ endsUnseen' = [s \in S |-> endsUnseen[s] + (IF alive[s] THEN 1 ELSE 0)]
    /\ UNCHANGED <<restored, live, seen, unknown, carried, endsSeen, gotSeen, gotUnknown, confSeen, confUnknown, ends>>

ServerStart ==
    /\ ~up
    /\ up' = TRUE /\ restored' = {}
    /\ UNCHANGED <<alive, live, seen, unknown, carried, arrived, ghosts, stops, ends>>

\* The next server restores session s, in one step: a mark left owes one unknown fact, and is cleared; a notice carried
\* and not confirmed is to be written again, labelled possibly repeated. RestoreSaysUnknown says which kind the
\* restore owes (unknown; a witness claims it ended).
RestoreSaysUnknown == TRUE
Restore(s) ==
    /\ up /\ s \notin restored
    /\ restored' = restored \cup {s}
    /\ live' = [live EXCEPT ![s] = FALSE] /\ carried' = [carried EXCEPT ![s] = FALSE]
    /\ IF live[s] /\ RestoreSaysUnknown
       THEN unknown' = [unknown EXCEPT ![s] = @ + 1] /\ UNCHANGED seen
       ELSE IF live[s]
            THEN seen' = [seen EXCEPT ![s] = @ + 1] /\ UNCHANGED unknown
            ELSE UNCHANGED <<seen, unknown>>
    /\ UNCHANGED <<up, alive, arrived, ghosts, stops, ends>>

\* Time passes: nothing moves (and a walk at its bounds is no deadlock).
Tick == UNCHANGED vars

Next ==
    \/ \E s \in S : StartDriver(s) \/ DriverExit(s) \/ Write(s) \/ Pipe(s) \/ Confirm(s) \/ Restore(s)
    \/ CleanStop \/ Crash \/ ServerStart \/ Tick

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ up \in BOOLEAN /\ restored \subseteq S /\ stops \in 0 .. MaxStops /\ ends \in 0 .. MaxEnds
    /\ \A s \in S : alive[s] \in BOOLEAN /\ live[s] \in BOOLEAN /\ seen[s] \in Nat /\ unknown[s] \in Nat
                    /\ carried[s] \in BOOLEAN /\ arrived[s] \in BOOLEAN /\ (arrived[s] => carried[s] /\ alive[s])

\* Every end nexus saw is confirmed told exactly once, or still owed in the store.
SeenOnce == \A s \in S : endsSeen[s] = confSeen[s] + seen[s]

\* Every end no server saw is confirmed told exactly once as unknown, or still owed: in the store, or as the mark not
\* yet restored. None is told as ended.
UnseenOnce == \A s \in S : endsUnseen[s] = confUnknown[s] + unknown[s] + (IF live[s] /\ ~alive[s] THEN 1 ELSE 0)

\* Nothing leaves the store unreceived: every fact cleared had reached the AI (repeats allowed, losses never).
ClearedWasReceived == \A s \in S : confSeen[s] <= gotSeen[s] /\ confUnknown[s] <= gotUnknown[s]

\* The mark is the truth while the server serves a restored session.
LiveIsAlive == \A s \in restored : up => live[s] = alive[s]
=============================================================================
