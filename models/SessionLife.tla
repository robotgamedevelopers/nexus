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
\*   "dirtyunasked" Command-W archives a session with work in it with no question
\*
\* Clean (AGENTS.md "Sessions"; Glenn, 2026-12-04: "so there is a dirty flag per-session, and if not dirty, no confirm";
\* the owner: "there is only archive"): a session is made clean, and work in it (what the person typed: their prompt, a
\* queued prompt, a bus message, a cleared context: Store::apply) makes it dirty for good. Command-N's opening prompt
\* and the AI's answer to it are no work (Glenn, 2026-12-05: "when I cmd-w on a session, "Let's begin" is marking it
\* dirty, and it shouldn't :)"): the session stays as it was (Opening). Command-W archives a clean session with no question (Unasked: the window's
\* rule, sync::archivesWithoutAsking, over the server's flag); a dirty one closes only by a close the person confirmed
\* (Close: Command-W's archive after its yes, or /close). Either is the same archive on the server.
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
          issued,   \* every id a window has been told of
          work,     \* the sessions with work in them: not clean (store::Info::clean false)
          unasked,  \* the sessions Command-W archived with no question
          dWork, dUnasked   \* what of those is durable
vars == <<next, open, closed, count, dNext, dOpen, dClosed, told, issued, work, unasked, dWork, dUnasked>>

Init == /\ next = 1 /\ open = {} /\ closed = {} /\ count = 0
        /\ dNext = 1 /\ dOpen = {} /\ dClosed = {} /\ told = {} /\ issued = {}
        /\ work = {} /\ unasked = {} /\ dWork = {} /\ dUnasked = {}

\* A create or an ensure that makes a session (Hub::make): refused, changing nothing, at the limit.
MakeOk == count < Limit /\ next <= MaxId
MakeBody == /\ open' = open \cup {next} /\ next' = next + 1 /\ count' = count + 1
            /\ UNCHANGED <<closed, dNext, dOpen, dClosed, told, issued, work, unasked, dWork, dUnasked>>
Make == MakeOk /\ MakeBody

\* A close (Hub::apply, ActionKind::Close) of an open session: it leaves the open sessions for the closed, and its
\* place is free.
CloseBody(i) == /\ open' = open \ {i} /\ closed' = closed \cup {i}
                /\ count' = IF Bug = "count" THEN count ELSE count - 1
                /\ UNCHANGED <<next, dNext, dOpen, dClosed, told, issued, work, unasked, dWork, dUnasked>>
Close(i) == i \in open /\ CloseBody(i)

\* Work in an open session (Hub::apply Send, Queue): it is dirty from then on.
WorkBody(i) == /\ work' = work \cup {i}
               /\ UNCHANGED <<next, open, closed, count, dNext, dOpen, dClosed, told, issued, unasked, dWork, dUnasked>>
Work(i) == i \in open /\ WorkBody(i)

\* Command-N's opening prompt and the AI's answer to it (Hub::apply Send with Action::opening, the AI's and its tools'
\* entries after it): no work, so nothing the spec holds changes; a clean session stays clean.
Opening(i) == i \in open /\ UNCHANGED vars

\* Command-W with no question (view.cpp ArchiveSession, sync::archivesWithoutAsking): the same archive, of a clean
\* session only.
UnaskedOk(i) == i \in open /\ (i \notin work \/ Bug = "dirtyunasked")
UnaskedBody(i) == /\ open' = open \ {i} /\ closed' = closed \cup {i} /\ unasked' = unasked \cup {i}
                  /\ count' = IF Bug = "count" THEN count ELSE count - 1
                  /\ UNCHANGED <<next, dNext, dOpen, dClosed, told, issued, work, dWork, dUnasked>>
Unasked(i) == UnaskedOk(i) /\ UnaskedBody(i)

\* The batch's flush (DurableStore::flush): every step of it durable with one sync, and only then told.
Flush == /\ dNext' = next
         /\ dOpen' = IF Bug = "volatile" THEN open \cup (closed \ dClosed) ELSE open
         /\ dClosed' = IF Bug = "volatile" THEN dClosed ELSE closed
         /\ told' = told \cup closed /\ issued' = issued \cup open \cup closed
         /\ dWork' = work /\ dUnasked' = IF Bug = "volatile" THEN dUnasked ELSE unasked
         /\ UNCHANGED <<next, open, closed, count, work, unasked>>

\* A crash and the restart after it: the store is read again, and the open sessions counted again.
Crash == /\ next' = IF Bug = "reuse" THEN Cardinality(dOpen) + 1 ELSE dNext
         /\ open' = dOpen /\ closed' = dClosed /\ count' = Cardinality(dOpen)
         /\ work' = dWork /\ unasked' = dUnasked
         /\ UNCHANGED <<dNext, dOpen, dClosed, told, issued, dWork, dUnasked>>

Next == Make \/ (\E i \in open : Close(i) \/ Work(i) \/ Opening(i) \/ Unasked(i)) \/ Flush \/ Crash
Spec == Init /\ [][Next]_vars

\* The trace's step: the event as the walk took it, each one total so that a step the code took and the spec would not
\* shows as a mismatch (Matches), never as a deadlock.
Do(event, id) == CASE event = "make"  -> IF MakeOk THEN MakeBody ELSE UNCHANGED vars
                   [] event = "close" -> IF id \in open THEN CloseBody(id) ELSE UNCHANGED vars
                   [] event = "work"  -> IF id \in open THEN WorkBody(id) ELSE UNCHANGED vars
                   [] event = "opening" -> UNCHANGED vars
                   [] event = "unasked" -> IF UnaskedOk(id) THEN UnaskedBody(id) ELSE UNCHANGED vars
                   [] event = "flush" -> Flush
                   [] event = "crash" -> Crash
                   [] OTHER           -> UNCHANGED vars

TypeOK == /\ next \in 1..(MaxId + 1) /\ open \subseteq 1..MaxId /\ closed \subseteq 1..MaxId
          /\ count \in Nat /\ told \subseteq 1..MaxId /\ issued \subseteq 1..MaxId
          /\ work \subseteq 1..MaxId /\ unasked \subseteq closed

\* Every id ever minted is below the next, and no session is both open and closed: the next session made never takes
\* an id a window has been told of, open or closed, across crashes.
IdsNeverReused == /\ \A i \in open \cup closed \cup issued : i < next
                  /\ open \cap closed = {}

\* What the limit is checked against is exactly the open sessions, and never past the limit.
CountIsOpen == count = Cardinality(open) /\ count <= Limit

\* A close a window has been told of is never undone, whatever crashes.
CloseDurable == told \subseteq closed

\* A dirty session is never archived without a confirmed yes: a session archived with no question never had work in it,
\* and one with work closes only by the confirmed close.
DirtyNeverArchivedUnasked == unasked \cap work = {}

\* A closed session never opens again (no step takes a session out of the closed but a crash of an untold close).
ClosedStays == [][\A i \in closed : i \in closed' \/ (i \notin told /\ i \notin closed')]_vars
=============================================================================
