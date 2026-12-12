----------------------------- MODULE SessionLife -----------------------------
\* A session's life over the store: made, then closed for good or archived, and an archived one loaded (src/sync/hub.h
\* Hub::apply Close and Load, src/server/durable.h, src/store/store.h). The server mints each id from the store's
\* durable next id; a session counts toward the limit on sessions while it is open; a close keeps the session in the
\* store, its transcript kept, and frees its place, and a session closed for good (/close) takes no change ever again.
\* An archive (Command-W) is a close that a load (Command-L) may undo: the session is open again under its own id,
\* counted again, and refused past the limit. An archive may cut a turn (it ends the driver): the store keeps the
\* driver's state as it was, and the load cleans it in the same step, so no loaded session carries the old turn.
\* What a batch commits becomes durable at its flush, and only then is it told to a window (sync/hub.h, store.h
\* begin_batch/flush). A crash loses what the batch had not yet made durable, and the server's restart recounts the open
\* sessions from the store.
\*
\* `Bug` selects a broken variant for the reversed witnesses (witnesses/WSession*.cfg); "none" is the code:
\*   "count"    a close that leaves the session counted toward the limit (the limit of 16 counted every session ever
\*              made, as before closing existed)
\*   "volatile" a flush that writes the close nowhere durable (the window is told, a crash brings the session back)
\*   "reuse"    a restart that mints from the count of sessions held, so a closed session's id is minted again
\*   "final"    a load of a session closed for good, not only of an archived one
\*   "limit"    a load that does not count against the limit on open sessions
\*   "renumber" a load that brings the session back under the next id, not its own
\*   "stale"    a load that keeps the driver's state as archived: the cut turn still open
\*   "vload"    a flush that writes a load nowhere durable (the window is told, a crash archives it again)
\*   "dirtyunasked" Command-W archives a session with work in it with no question
\*
\* Clean (AGENTS.md "Sessions"; Glenn, 2026-12-04: "so there is a dirty flag per-session, and if not dirty, no confirm";
\* the owner: "there is only archive"): a session is made clean, and work in it (what the person typed: their prompt, a
\* queued prompt, a bus message, a cleared context: Store::apply) makes it dirty for good. Command-N's opening prompt
\* and the AI's answer to it are no work (Glenn, 2026-12-05: "when I cmd-w on a session, "Let's begin" is marking it
\* dirty, and it shouldn't :)"): the session stays as it was (Opening). Command-W archives a clean session with no question (Unasked: the window's
\* rule, sync::archivesWithoutAsking, over the server's flag); a dirty one closes only by a close the person confirmed
\* (Archive: Command-W's archive after its yes). Either is the same archive on the server. Load clears the server's
\* clean flag but adds no work. With the complete history the window can still recognize a session without work
\* (sync::archivesWithoutAsking). SessionLifeTrace checks the server flag separately.
\*
\* models/SessionLifeTrace.tla binds the code to this spec: tests/store/session_close_walk.cpp drives the real Hub over
\* a DurableStore on MemFs (batches, flushes and crashes) and records what the store holds after each step.
EXTENDS Naturals, FiniteSets
CONSTANTS Limit, MaxId, Bug
VARIABLES next,     \* the id the next session made gets (SessionStore::nextId)
          open,     \* the open sessions (SessionStore::ids)
          closed,   \* the closed sessions, kept in the store (SessionStore::closedIds), archived ones among them
          archived, \* the archived ones (SessionStore::archived): a load may open them again
          turn,     \* the sessions whose stored driver has a turn open (DriverState::openTurn)
          count,    \* what the limit is checked against (SessionStore::size)
          dNext, dOpen, dClosed, dArchived, dTurn,    \* what is durable: what a restart reads
          told,     \* the closes a window has been told of (after their flush), and not loaded since
          back,     \* the sessions loaded, and not closed since (a ghost)
          toldBack, \* the loads a window has been told of (after their flush), and not closed since
          issued,   \* every id a window has been told of
          work,     \* sessions with work in their history, including across archive and load
          unasked,  \* the sessions Command-W archived with no question, and not loaded since
          dWork, dUnasked   \* what of those is durable
vars == <<next, open, closed, archived, turn, count, dNext, dOpen, dClosed, dArchived, dTurn, told, back, toldBack,
          issued, work, unasked, dWork, dUnasked>>

Init == /\ next = 1 /\ open = {} /\ closed = {} /\ archived = {} /\ turn = {} /\ count = 0
        /\ dNext = 1 /\ dOpen = {} /\ dClosed = {} /\ dArchived = {} /\ dTurn = {}
        /\ told = {} /\ back = {} /\ toldBack = {} /\ issued = {}
        /\ work = {} /\ unasked = {} /\ dWork = {} /\ dUnasked = {}

Durable == <<dNext, dOpen, dClosed, dArchived, dTurn, dWork, dUnasked>>
Clean == <<work, unasked>>

\* A create or an ensure that makes a session (Hub::make): refused, changing nothing, at the limit.
MakeOk == count < Limit /\ next <= MaxId
MakeBody == /\ open' = open \cup {next} /\ next' = next + 1 /\ count' = count + 1
            /\ UNCHANGED <<closed, archived, turn, told, back, toldBack, issued>> /\ UNCHANGED Durable
            /\ UNCHANGED Clean
Make == MakeOk /\ MakeBody

\* A turn opens in an open session (its driver's state committed with the turn), and ends.
TurnBody(i) == /\ turn' = turn \cup {i}
               /\ UNCHANGED <<next, open, closed, archived, count, told, back, toldBack, issued>> /\ UNCHANGED Durable
               /\ UNCHANGED Clean
Turn(i) == i \in open /\ TurnBody(i)
EndBody(i) == /\ turn' = turn \ {i}
              /\ UNCHANGED <<next, open, closed, archived, count, told, back, toldBack, issued>> /\ UNCHANGED Durable
              /\ UNCHANGED Clean
End(i) == i \in open /\ EndBody(i)

\* A close (Hub::apply, ActionKind::Close) of an open session: it leaves the open sessions for the closed, and its
\* place is free. The person's /close is refused while a turn is open; an archive (Command-W) is not, and keeps the
\* driver's state as it is.
LeaveBody(i, a) == /\ open' = open \ {i} /\ closed' = closed \cup {i}
                   /\ archived' = IF a THEN archived \cup {i} ELSE archived
                   /\ count' = IF Bug = "count" THEN count ELSE count - 1
                   /\ back' = back \ {i} /\ toldBack' = toldBack \ {i}
                   /\ UNCHANGED <<next, turn, told, issued>> /\ UNCHANGED Durable
Leave(i, a) == LeaveBody(i, a) /\ UNCHANGED Clean
CloseOk(i) == i \in open /\ i \notin turn
Close(i) == CloseOk(i) /\ Leave(i, FALSE)
Archive(i) == i \in open /\ Leave(i, TRUE)

\* Work in an open session (Hub::apply Send, Queue): it is dirty from then on.
WorkBody(i) == /\ work' = work \cup {i}
               /\ UNCHANGED <<next, open, closed, archived, turn, count, told, back, toldBack, issued, unasked>>
               /\ UNCHANGED Durable
Work(i) == i \in open /\ WorkBody(i)

\* Command-N's opening prompt and the AI's answer to it (Hub::apply Send with Action::opening, the AI's and its tools'
\* entries after it): no work, so nothing the spec holds changes; a clean session stays clean.
Opening(i) == i \in open /\ UNCHANGED vars

\* Command-W with no question (view.cpp ArchiveSession, sync::archivesWithoutAsking): the same archive, of a clean
\* session only. A partial view may ask even then.
UnaskedOk(i) == i \in open /\ (i \notin work \/ Bug = "dirtyunasked")
UnaskedBody(i) == LeaveBody(i, TRUE) /\ unasked' = unasked \cup {i} /\ UNCHANGED work
Unasked(i) == UnaskedOk(i) /\ UnaskedBody(i)

\* A load (Hub::apply, ActionKind::Load) of an archived session: open again under its id, counted, its turn
\* cleaned, refused at the limit.
LoadOk(i) == /\ i \in (IF Bug = "final" THEN closed ELSE archived)
             /\ (Bug = "limit" \/ count < Limit)
             /\ (Bug = "renumber" => next <= MaxId)
LoadBody(i) == /\ open' = open \cup {IF Bug = "renumber" THEN next ELSE i}
               /\ next' = IF Bug = "renumber" THEN next + 1 ELSE next
               /\ closed' = closed \ {i} /\ archived' = archived \ {i}
               /\ turn' = IF Bug = "stale" THEN turn ELSE turn \ {i}
               /\ count' = count + 1
               /\ told' = told \ {i} /\ back' = back \cup {i}
               /\ UNCHANGED work /\ unasked' = unasked \ {i}
               /\ UNCHANGED <<toldBack, issued>> /\ UNCHANGED Durable
Load(i) == LoadOk(i) /\ LoadBody(i)

\* The batch's flush (DurableStore::flush): every step of it durable with one sync, and only then told.
Flush == /\ dNext' = next
         /\ dOpen' = (open \ (IF Bug = "vload" THEN back \ dOpen ELSE {})) \cup
                     (IF Bug = "volatile" THEN closed \ dClosed ELSE {})
         /\ dClosed' = (closed \ (IF Bug = "volatile" THEN closed \ dClosed ELSE {})) \cup
                       (IF Bug = "vload" THEN back \ dOpen ELSE {})
         /\ dArchived' = (archived \ (IF Bug = "volatile" THEN closed \ dClosed ELSE {})) \cup
                         (IF Bug = "vload" THEN back \ dOpen ELSE {})
         /\ dTurn' = turn
         /\ told' = told \cup closed /\ toldBack' = back /\ issued' = issued \cup open \cup closed
         /\ dWork' = work /\ dUnasked' = IF Bug = "volatile" THEN dUnasked ELSE unasked
         /\ UNCHANGED <<next, open, closed, archived, turn, count, back, work, unasked>>

\* A crash and the restart after it: the store is read again, and the open sessions counted again.
Crash == /\ next' = IF Bug = "reuse" THEN Cardinality(dOpen) + 1 ELSE dNext
         /\ open' = dOpen /\ closed' = dClosed /\ archived' = dArchived /\ turn' = dTurn
         /\ count' = Cardinality(dOpen)
         /\ back' = back \cap dOpen
         /\ work' = dWork /\ unasked' = dUnasked
         /\ UNCHANGED <<told, toldBack, issued>> /\ UNCHANGED Durable

Next == \/ Make
        \/ \E i \in open : Turn(i) \/ End(i) \/ Close(i) \/ Archive(i) \/ Work(i) \/ Opening(i) \/ Unasked(i)
        \/ \E i \in closed : Load(i)
        \/ Flush \/ Crash
Spec == Init /\ [][Next]_vars

\* The trace's step: the event as the walk took it, each one total so that a step the code took and the spec would not
\* shows as a mismatch (Matches), never as a deadlock.
Do(event, id) == CASE event = "make"    -> IF MakeOk THEN MakeBody ELSE UNCHANGED vars
                   [] event = "turn"    -> IF id \in open THEN TurnBody(id) ELSE UNCHANGED vars
                   [] event = "end"     -> IF id \in open THEN EndBody(id) ELSE UNCHANGED vars
                   [] event = "close"   -> IF CloseOk(id) THEN Leave(id, FALSE) ELSE UNCHANGED vars
                   [] event = "archive" -> IF id \in open THEN Leave(id, TRUE) ELSE UNCHANGED vars
                   [] event = "load"    -> IF LoadOk(id) THEN LoadBody(id) ELSE UNCHANGED vars
                   [] event = "work"    -> IF id \in open THEN WorkBody(id) ELSE UNCHANGED vars
                   [] event = "opening" -> UNCHANGED vars
                   [] event = "unasked" -> IF UnaskedOk(id) THEN UnaskedBody(id) ELSE UNCHANGED vars
                   [] event = "flush"   -> Flush
                   [] event = "crash"   -> Crash
                   [] OTHER             -> UNCHANGED vars

TypeOK == /\ next \in 1..(MaxId + 1) /\ open \subseteq 1..MaxId /\ closed \subseteq 1..MaxId
          /\ archived \subseteq closed /\ turn \subseteq 1..MaxId
          /\ count \in Nat /\ told \subseteq 1..MaxId /\ issued \subseteq 1..MaxId
          /\ work \subseteq 1..MaxId /\ unasked \subseteq closed

\* Every id ever minted is below the next, and no session is both open and closed: the next session made never takes
\* an id a window has been told of, open or closed, across crashes; a load mints none.
IdsNeverReused == /\ \A i \in open \cup closed \cup issued : i < next
                  /\ open \cap closed = {}

\* What the limit is checked against is exactly the open sessions, and never past the limit: a load counts under it.
CountIsOpen == count = Cardinality(open) /\ count <= Limit

\* A close a window has been told of is never undone, whatever crashes, but by a load.
CloseDurable == told \subseteq closed

\* A dirty session is never archived without a confirmed yes: a session archived with no question never had work in it,
\* and one with work is archived only after the person's yes.
DirtyNeverArchivedUnasked == unasked \cap work = {}

\* A loaded session is open under its own id (until it is closed again).
LoadKeepsId == back \subseteq open

\* A load a window has been told of is never undone, whatever crashes.
LoadDurable == toldBack \subseteq open

\* A session closed for good never opens again (no step takes it out of the closed but a crash of an untold close);
\* only an archived one is loaded.
ClosedStays == [][\A i \in closed \ archived : i \in closed' \/ (i \notin told /\ i \notin closed')]_vars

\* No loaded session carries the turn its archive cut: the step that opens an archived session again (a load, not a
\* crash that loses an untold archive) leaves its driver's state with no turn open.
CleanLoad == [][\A i \in archived : i \in back' => i \notin turn']_vars
=============================================================================
