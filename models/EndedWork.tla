------------------------------ MODULE EndedWork ------------------------------
(***************************************************************************)
(* What became of an AI's background work when its driver ended, told to  *)
(* the AI once, across restarts, and never guessed (docs/coming-back.md,   *)
(* "What became of your previous driver's background work"; the AIs       *)
(* living in nexus, 2026-12-05, after a failed swap: "What is still       *)
(* alive, and would starting it again do it twice?").                     *)
(*                                                                         *)
(* A session's driver runs (alive) or not. Two durable things are kept in *)
(* its driver record (store tag 0xAA): the mark live, set in the step     *)
(* that starts a driver and cleared in the step that sees it end          *)
(* (Supervisor::startDriver, exited), and the facts owed to the AI (seen  *)
(* and unknown, each a count of lines; Supervisor::noteEndedWork). A      *)
(* driver nexus sees end (its own exit, or the server's clean stop ending *)
(* it) owes one seen fact: what it ran, ended by nexus, finished or left  *)
(* running, each by name. A server that ends without seeing its drivers   *)
(* end (a crash, a kill, a failed swap) leaves the mark; the next server, *)
(* restoring the session, owes one unknown fact for it and clears the     *)
(* mark in the same step (Supervisor's constructor). The AI's next send   *)
(* carries every fact owed and clears them in its own step, so a restart  *)
(* before it still tells them and none after it repeats them.             *)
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
    endsSeen, endsUnseen, toldSeen, toldUnknown,   \* ghosts
    stops, ends

vars == <<up, restored, alive, live, seen, unknown, endsSeen, endsUnseen, toldSeen, toldUnknown, stops, ends>>
ghosts == <<endsSeen, endsUnseen, toldSeen, toldUnknown>>

Zero == [s \in S |-> 0]
No == [s \in S |-> FALSE]

Init ==
    /\ up = TRUE /\ restored = S /\ alive = No /\ live = No /\ seen = Zero /\ unknown = Zero
    /\ endsSeen = Zero /\ endsUnseen = Zero /\ toldSeen = Zero /\ toldUnknown = Zero /\ stops = 0 /\ ends = 0

\* A driver starts: the mark is durable in the step that starts it, before the process runs.
StartDriver(s) ==
    /\ up /\ s \in restored /\ ~alive[s]
    /\ alive' = [alive EXCEPT ![s] = TRUE] /\ live' = [live EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<up, restored, seen, unknown, ghosts, stops, ends>>

\* nexus sees the driver end (it exited, or nexus ended it): one fact owed, and the mark cleared, in one step. Keeps
\* says whether the fact is kept in the store (TRUE; a witness keeps it in memory only, as the code did before).
SeeEnd(s) ==
    /\ alive[s] /\ live' = [live EXCEPT ![s] = FALSE] /\ alive' = [alive EXCEPT ![s] = FALSE]
    /\ seen' = [seen EXCEPT ![s] = @ + 1] /\ endsSeen' = [endsSeen EXCEPT ![s] = @ + 1]

DriverExit(s) ==
    /\ up /\ s \in restored /\ ends < MaxEnds
    /\ SeeEnd(s) /\ ends' = ends + 1
    /\ UNCHANGED <<up, restored, unknown, endsUnseen, toldSeen, toldUnknown, stops>>

\* The AI's next send: every fact owed goes with it, cleared in the same step (Clears; a witness tells without
\* clearing).
Clears == TRUE
Send(s) ==
    /\ up /\ s \in restored /\ seen[s] + unknown[s] > 0
    /\ toldSeen' = [toldSeen EXCEPT ![s] = @ + seen[s]] /\ toldUnknown' = [toldUnknown EXCEPT ![s] = @ + unknown[s]]
    /\ seen' = IF Clears THEN [seen EXCEPT ![s] = 0] ELSE seen
    /\ unknown' = IF Clears THEN [unknown EXCEPT ![s] = 0] ELSE unknown
    /\ UNCHANGED <<up, restored, alive, live, endsSeen, endsUnseen, stops, ends>>

\* A clean stop: nexus ends every driver it runs and sees each end, then stops. Kept says what of the facts the stop
\* leaves in the store (the identity; a witness drops them, as an in-memory note did).
Kept(f) == f
CleanStop ==
    /\ up /\ stops < MaxStops
    /\ up' = FALSE /\ stops' = stops + 1
    /\ alive' = No
    \* only the marks of the drivers it ends: a session not yet restored keeps its mark for the next server
    /\ live' = [s \in S |-> live[s] /\ ~alive[s]]
    /\ seen' = Kept([s \in S |-> seen[s] + (IF alive[s] /\ s \in restored THEN 1 ELSE 0)])
    /\ endsSeen' = [s \in S |-> endsSeen[s] + (IF alive[s] /\ s \in restored THEN 1 ELSE 0)]
    /\ UNCHANGED <<restored, unknown, endsUnseen, toldSeen, toldUnknown, ends>>

\* A crash, a kill or a failed swap: no step is taken after it. Its drivers end unseen; the mark stays.
Crash ==
    /\ up /\ stops < MaxStops
    /\ up' = FALSE /\ stops' = stops + 1
    /\ alive' = No
    /\ endsUnseen' = [s \in S |-> endsUnseen[s] + (IF alive[s] THEN 1 ELSE 0)]
    /\ UNCHANGED <<restored, live, seen, unknown, endsSeen, toldSeen, toldUnknown, ends>>

ServerStart ==
    /\ ~up
    /\ up' = TRUE /\ restored' = {}
    /\ UNCHANGED <<alive, live, seen, unknown, ghosts, stops, ends>>

\* The next server restores session s, in one step: a mark left owes one unknown fact, and is cleared. Unknown says
\* which kind the restore owes (unknown; a witness claims it ended).
RestoreSaysUnknown == TRUE
Restore(s) ==
    /\ up /\ s \notin restored
    /\ restored' = restored \cup {s}
    /\ live' = [live EXCEPT ![s] = FALSE]
    /\ IF live[s] /\ RestoreSaysUnknown
       THEN unknown' = [unknown EXCEPT ![s] = @ + 1] /\ UNCHANGED seen
       ELSE IF live[s]
            THEN seen' = [seen EXCEPT ![s] = @ + 1] /\ UNCHANGED unknown
            ELSE UNCHANGED <<seen, unknown>>
    /\ UNCHANGED <<up, alive, ghosts, stops, ends>>

\* Time passes: nothing moves (and a walk at its bounds is no deadlock).
Tick == UNCHANGED vars

Next ==
    \/ \E s \in S : StartDriver(s) \/ DriverExit(s) \/ Send(s) \/ Restore(s)
    \/ CleanStop \/ Crash \/ ServerStart \/ Tick

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ up \in BOOLEAN /\ restored \subseteq S /\ stops \in 0 .. MaxStops /\ ends \in 0 .. MaxEnds
    /\ \A s \in S : alive[s] \in BOOLEAN /\ live[s] \in BOOLEAN /\ seen[s] \in Nat /\ unknown[s] \in Nat

\* Every end nexus saw is told exactly once, or still owed in the store; none is told twice.
SeenOnce == \A s \in S : endsSeen[s] = toldSeen[s] + seen[s]

\* Every end no server saw is told exactly once as unknown, or still owed: in the store, or as the mark not yet
\* restored. None is told as ended.
UnseenOnce == \A s \in S : endsUnseen[s] = toldUnknown[s] + unknown[s] + (IF live[s] /\ ~alive[s] THEN 1 ELSE 0)

\* The mark is the truth while the server serves a restored session.
LiveIsAlive == \A s \in restored : up => live[s] = alive[s]
=============================================================================
