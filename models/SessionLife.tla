----------------------------- MODULE SessionLife -----------------------------
\* A session's life over the store: made, then closed (src/sync/hub.h Hub::apply Close, src/server/durable.h,
\* src/store/store.h). The server mints each id from the store's durable next id; a session counts toward the limit on
\* sessions while it is open; a close keeps the session in the store, its transcript kept, and frees its place, and a
\* closed session takes no change ever again. What a batch commits becomes durable at its flush, and only then is it
\* told to a window (sync/hub.h, store.h begin_batch/flush). A crash loses what the batch had not yet made durable, and
\* the server's restart recounts the open sessions from the store.
\*
\* `Bug` selects a broken variant for the reversed witnesses (witnesses/WSession*.cfg); "none" is the code:
\*   "count"    a close that leaves the session counted toward the limit (the limit of 16 counted every session ever
\*              made, as before closing existed)
\*   "volatile" a flush that writes the close nowhere durable (the window is told, a crash brings the session back)
\*   "reuse"    a restart that mints from the count of sessions held, so a closed session's id is minted again
\*
\* models/SessionLifeTrace.tla binds the code to this spec: tests/store/session_close_walk.cpp drives the real Hub over
\* a DurableStore on MemFs (batches, flushes and crashes) and records what the store holds after each step.
EXTENDS Naturals, FiniteSets
CONSTANTS Limit, MaxId, Bug
VARIABLES next,     \* the id the next session made gets (SessionStore::nextId)
          open,     \* the open sessions (SessionStore::ids)
          closed,   \* the closed sessions, kept in the store (SessionStore::closedIds)
          count,    \* what the limit is checked against (SessionStore::size)
          dNext, dOpen, dClosed,    \* what is durable: what a restart reads
          told,     \* the closes a window has been told of (after their flush)
          issued    \* every id a window has been told of
vars == <<next, open, closed, count, dNext, dOpen, dClosed, told, issued>>

Init == /\ next = 1 /\ open = {} /\ closed = {} /\ count = 0
        /\ dNext = 1 /\ dOpen = {} /\ dClosed = {} /\ told = {} /\ issued = {}

\* A create or an ensure that makes a session (Hub::make): refused, changing nothing, at the limit.
MakeOk == count < Limit /\ next <= MaxId
MakeBody == /\ open' = open \cup {next} /\ next' = next + 1 /\ count' = count + 1
            /\ UNCHANGED <<closed, dNext, dOpen, dClosed, told, issued>>
Make == MakeOk /\ MakeBody

\* A close (Hub::apply, ActionKind::Close) of an open session: it leaves the open sessions for the closed, and its
\* place is free.
CloseBody(i) == /\ open' = open \ {i} /\ closed' = closed \cup {i}
                /\ count' = IF Bug = "count" THEN count ELSE count - 1
                /\ UNCHANGED <<next, dNext, dOpen, dClosed, told, issued>>
Close(i) == i \in open /\ CloseBody(i)

\* The batch's flush (DurableStore::flush): every step of it durable with one sync, and only then told.
Flush == /\ dNext' = next
         /\ dOpen' = IF Bug = "volatile" THEN open \cup (closed \ dClosed) ELSE open
         /\ dClosed' = IF Bug = "volatile" THEN dClosed ELSE closed
         /\ told' = told \cup closed /\ issued' = issued \cup open \cup closed
         /\ UNCHANGED <<next, open, closed, count>>

\* A crash and the restart after it: the store is read again, and the open sessions counted again.
Crash == /\ next' = IF Bug = "reuse" THEN Cardinality(dOpen) + 1 ELSE dNext
         /\ open' = dOpen /\ closed' = dClosed /\ count' = Cardinality(dOpen)
         /\ UNCHANGED <<dNext, dOpen, dClosed, told, issued>>

Next == Make \/ (\E i \in open : Close(i)) \/ Flush \/ Crash
Spec == Init /\ [][Next]_vars

\* The trace's step: the event as the walk took it, each one total so that a step the code took and the spec would not
\* shows as a mismatch (Matches), never as a deadlock.
Do(event, id) == CASE event = "make"  -> IF MakeOk THEN MakeBody ELSE UNCHANGED vars
                   [] event = "close" -> IF id \in open THEN CloseBody(id) ELSE UNCHANGED vars
                   [] event = "flush" -> Flush
                   [] event = "crash" -> Crash
                   [] OTHER           -> UNCHANGED vars

TypeOK == /\ next \in 1..(MaxId + 1) /\ open \subseteq 1..MaxId /\ closed \subseteq 1..MaxId
          /\ count \in Nat /\ told \subseteq 1..MaxId /\ issued \subseteq 1..MaxId

\* Every id ever minted is below the next, and no session is both open and closed: the next session made never takes
\* an id a window has been told of, open or closed, across crashes.
IdsNeverReused == /\ \A i \in open \cup closed \cup issued : i < next
                  /\ open \cap closed = {}

\* What the limit is checked against is exactly the open sessions, and never past the limit.
CountIsOpen == count = Cardinality(open) /\ count <= Limit

\* A close a window has been told of is never undone, whatever crashes.
CloseDurable == told \subseteq closed

\* A closed session never opens again (no step takes a session out of the closed but a crash of an untold close).
ClosedStays == [][\A i \in closed : i \in closed' \/ (i \notin told /\ i \notin closed')]_vars
=============================================================================
