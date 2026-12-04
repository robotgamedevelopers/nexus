----------------------------- MODULE SessionLife -----------------------------
\* A session's life over the store: made, then closed for good or archived, and an archived one reopened (src/sync/hub.h
\* Hub::apply Close and Reopen, src/server/durable.h, src/store/store.h). The server mints each id from the store's
\* durable next id; a session counts toward the limit on sessions while it is open; a close keeps the session in the
\* store, its transcript kept, and frees its place, and a session closed for good (/close) takes no change ever again.
\* An archive (Command-W) is a close that a reopen (Command-L) may undo: the session is open again under its own id,
\* counted again, and refused past the limit. An archive may cut a turn (it ends the driver): the store keeps the
\* driver's state as it was, and the reopen cleans it in the same step, so no reopened session carries the old turn.
\* What a batch commits becomes durable at its flush, and only then is it told to a window (sync/hub.h, store.h
\* begin_batch/flush). A crash loses what the batch had not yet made durable, and the server's restart recounts the open
\* sessions from the store.
\*
\* `Bug` selects a broken variant for the reversed witnesses (witnesses/WSession*.cfg); "none" is the code:
\*   "count"    a close that leaves the session counted toward the limit (the limit of 16 counted every session ever
\*              made, as before closing existed)
\*   "volatile" a flush that writes the close nowhere durable (the window is told, a crash brings the session back)
\*   "reuse"    a restart that mints from the count of sessions held, so a closed session's id is minted again
\*   "final"    a reopen of a session closed for good, not only of an archived one
\*   "limit"    a reopen that does not count against the limit on open sessions
\*   "renumber" a reopen that brings the session back under the next id, not its own
\*   "stale"    a reopen that keeps the driver's state as archived: the cut turn still open
\*   "vreopen"  a flush that writes a reopen nowhere durable (the window is told, a crash archives it again)
\*
\* models/SessionLifeTrace.tla binds the code to this spec: tests/store/session_close_walk.cpp drives the real Hub over
\* a DurableStore on MemFs (batches, flushes and crashes) and records what the store holds after each step.
EXTENDS Naturals, FiniteSets
CONSTANTS Limit, MaxId, Bug
VARIABLES next,     \* the id the next session made gets (SessionStore::nextId)
          open,     \* the open sessions (SessionStore::ids)
          closed,   \* the closed sessions, kept in the store (SessionStore::closedIds), archived ones among them
          archived, \* the archived ones (SessionStore::archived): a reopen may open them again
          turn,     \* the sessions whose stored driver has a turn open (DriverState::openTurn)
          count,    \* what the limit is checked against (SessionStore::size)
          dNext, dOpen, dClosed, dArchived, dTurn,    \* what is durable: what a restart reads
          told,     \* the closes a window has been told of (after their flush), and not reopened since
          back,     \* the sessions reopened, and not closed since (a ghost)
          toldBack, \* the reopens a window has been told of (after their flush), and not closed since
          issued    \* every id a window has been told of
vars == <<next, open, closed, archived, turn, count, dNext, dOpen, dClosed, dArchived, dTurn, told, back, toldBack,
          issued>>

Init == /\ next = 1 /\ open = {} /\ closed = {} /\ archived = {} /\ turn = {} /\ count = 0
        /\ dNext = 1 /\ dOpen = {} /\ dClosed = {} /\ dArchived = {} /\ dTurn = {}
        /\ told = {} /\ back = {} /\ toldBack = {} /\ issued = {}

Durable == <<dNext, dOpen, dClosed, dArchived, dTurn>>

\* A create or an ensure that makes a session (Hub::make): refused, changing nothing, at the limit.
MakeOk == count < Limit /\ next <= MaxId
MakeBody == /\ open' = open \cup {next} /\ next' = next + 1 /\ count' = count + 1
            /\ UNCHANGED <<closed, archived, turn, told, back, toldBack, issued>> /\ UNCHANGED Durable
Make == MakeOk /\ MakeBody

\* A turn opens in an open session (its driver's state committed with the turn), and ends.
TurnBody(i) == /\ turn' = turn \cup {i}
               /\ UNCHANGED <<next, open, closed, archived, count, told, back, toldBack, issued>> /\ UNCHANGED Durable
Turn(i) == i \in open /\ TurnBody(i)
EndBody(i) == /\ turn' = turn \ {i}
              /\ UNCHANGED <<next, open, closed, archived, count, told, back, toldBack, issued>> /\ UNCHANGED Durable
End(i) == i \in open /\ EndBody(i)

\* A close (Hub::apply, ActionKind::Close) of an open session: it leaves the open sessions for the closed, and its
\* place is free. The person's /close is refused while a turn is open; an archive (Command-W) is not, and keeps the
\* driver's state as it is.
Leave(i, a) == /\ open' = open \ {i} /\ closed' = closed \cup {i}
               /\ archived' = IF a THEN archived \cup {i} ELSE archived
               /\ count' = IF Bug = "count" THEN count ELSE count - 1
               /\ back' = back \ {i} /\ toldBack' = toldBack \ {i}
               /\ UNCHANGED <<next, turn, told, issued>> /\ UNCHANGED Durable
CloseOk(i) == i \in open /\ i \notin turn
Close(i) == CloseOk(i) /\ Leave(i, FALSE)
Archive(i) == i \in open /\ Leave(i, TRUE)

\* A reopen (Hub::apply, ActionKind::Reopen) of an archived session: open again under its id, counted, its turn
\* cleaned, refused at the limit.
ReopenOk(i) == /\ i \in (IF Bug = "final" THEN closed ELSE archived)
               /\ (Bug = "limit" \/ count < Limit)
               /\ (Bug = "renumber" => next <= MaxId)
ReopenBody(i) == /\ open' = open \cup {IF Bug = "renumber" THEN next ELSE i}
                 /\ next' = IF Bug = "renumber" THEN next + 1 ELSE next
                 /\ closed' = closed \ {i} /\ archived' = archived \ {i}
                 /\ turn' = IF Bug = "stale" THEN turn ELSE turn \ {i}
                 /\ count' = count + 1
                 /\ told' = told \ {i} /\ back' = back \cup {i}
                 /\ UNCHANGED <<toldBack, issued>> /\ UNCHANGED Durable
Reopen(i) == ReopenOk(i) /\ ReopenBody(i)

\* The batch's flush (DurableStore::flush): every step of it durable with one sync, and only then told.
Flush == /\ dNext' = next
         /\ dOpen' = (open \ (IF Bug = "vreopen" THEN back \ dOpen ELSE {})) \cup
                     (IF Bug = "volatile" THEN closed \ dClosed ELSE {})
         /\ dClosed' = (closed \ (IF Bug = "volatile" THEN closed \ dClosed ELSE {})) \cup
                       (IF Bug = "vreopen" THEN back \ dOpen ELSE {})
         /\ dArchived' = (archived \ (IF Bug = "volatile" THEN closed \ dClosed ELSE {})) \cup
                         (IF Bug = "vreopen" THEN back \ dOpen ELSE {})
         /\ dTurn' = turn
         /\ told' = told \cup closed /\ toldBack' = back /\ issued' = issued \cup open \cup closed
         /\ UNCHANGED <<next, open, closed, archived, turn, count, back>>

\* A crash and the restart after it: the store is read again, and the open sessions counted again.
Crash == /\ next' = IF Bug = "reuse" THEN Cardinality(dOpen) + 1 ELSE dNext
         /\ open' = dOpen /\ closed' = dClosed /\ archived' = dArchived /\ turn' = dTurn
         /\ count' = Cardinality(dOpen)
         /\ back' = back \cap dOpen
         /\ UNCHANGED <<told, toldBack, issued>> /\ UNCHANGED Durable

Next == \/ Make
        \/ \E i \in open : Turn(i) \/ End(i) \/ Close(i) \/ Archive(i)
        \/ \E i \in closed : Reopen(i)
        \/ Flush \/ Crash
Spec == Init /\ [][Next]_vars

\* The trace's step: the event as the walk took it, each one total so that a step the code took and the spec would not
\* shows as a mismatch (Matches), never as a deadlock.
Do(event, id) == CASE event = "make"    -> IF MakeOk THEN MakeBody ELSE UNCHANGED vars
                   [] event = "turn"    -> IF id \in open THEN TurnBody(id) ELSE UNCHANGED vars
                   [] event = "end"     -> IF id \in open THEN EndBody(id) ELSE UNCHANGED vars
                   [] event = "close"   -> IF CloseOk(id) THEN Leave(id, FALSE) ELSE UNCHANGED vars
                   [] event = "archive" -> IF id \in open THEN Leave(id, TRUE) ELSE UNCHANGED vars
                   [] event = "reopen"  -> IF ReopenOk(id) THEN ReopenBody(id) ELSE UNCHANGED vars
                   [] event = "flush"   -> Flush
                   [] event = "crash"   -> Crash
                   [] OTHER             -> UNCHANGED vars

TypeOK == /\ next \in 1..(MaxId + 1) /\ open \subseteq 1..MaxId /\ closed \subseteq 1..MaxId
          /\ archived \subseteq closed /\ turn \subseteq 1..MaxId
          /\ count \in Nat /\ told \subseteq 1..MaxId /\ issued \subseteq 1..MaxId

\* Every id ever minted is below the next, and no session is both open and closed: the next session made never takes
\* an id a window has been told of, open or closed, across crashes; a reopen mints none.
IdsNeverReused == /\ \A i \in open \cup closed \cup issued : i < next
                  /\ open \cap closed = {}

\* What the limit is checked against is exactly the open sessions, and never past the limit: a reopen counts under it.
CountIsOpen == count = Cardinality(open) /\ count <= Limit

\* A close a window has been told of is never undone, whatever crashes, but by a reopen.
CloseDurable == told \subseteq closed

\* A reopened session is open under its own id (until it is closed again).
ReopenKeepsId == back \subseteq open

\* A reopen a window has been told of is never undone, whatever crashes.
ReopenDurable == toldBack \subseteq open

\* A session closed for good never opens again (no step takes it out of the closed but a crash of an untold close);
\* only an archived one is reopened.
ClosedStays == [][\A i \in closed \ archived : i \in closed' \/ (i \notin told /\ i \notin closed')]_vars

\* No reopened session carries the turn its archive cut: the step that opens an archived session again (a reopen, not a
\* crash that loses an untold archive) leaves its driver's state with no turn open.
CleanReopen == [][\A i \in archived : i \in back' => i \notin turn']_vars
=============================================================================
