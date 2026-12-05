---------------------------- MODULE TabSessions ----------------------------
(***************************************************************************)
(* Sessions in a tab (AGENTS.md "Sessions";                              *)
(* src/sync/tab_sessions.h, src/sync/mirror.h Mirror::show and awaitNew):  *)
(* one AI's tab in one window, the sessions the server holds with the AI,  *)
(* and which of them the tab shows. The person may show any of the AI's    *)
(* sessions in the state the window holds (held), and makes new ones with  *)
(* Command-N; several run side by side, each with its own transcript.      *)
(* Command-N is refused while the tab awaits its last new session (a       *)
(* second press makes no second one) and when the window holds MaxOpen     *)
(* sessions, the most the server keeps open. The server answers the        *)
(* create by making the session or refusing it; a state that shows it      *)
(* answered (Sessions::nextAction past the create) and holds no new        *)
(* session ends the wait.                                                  *)
(*                                                                         *)
(* The server's side is the environment: it makes a session with the AI    *)
(* (a create, the window's Command-N or anyone's) with the next id, and    *)
(* closes one; the window receives its newest state. The person: picks a  *)
(* session of the AI the window holds (Mirror::show); Command-N asks for a *)
(* new session, which the tab shows once a                                 *)
(* state holds it (the AI's first session above the highest id the window  *)
(* knew).                                                                  *)
(*                                                                         *)
(* Not modelled: the transcript (Link.tla                                  *)
(* has the mirror's entries for a tab whose choice does not move; a choice *)
(* starts the tab from the session's start, as a new tab); the drafts,    *)
(* which a choice never touches (unit-tested, sync_unit).                  *)
(*                                                                         *)
(* A session the tab shows that the server closes (archived, Command-W)  *)
(* gives way to its neighbour in the list: the next older session, or,    *)
(* past the oldest, the AI's first.                                        *)
(*                                                                         *)
(* Bug, for the reversed witnesses: "none"; "first", a receive shows the   *)
(* AI's first session whatever was chosen; "lost", a receive forgets the   *)
(* awaited new session; "stuck", a receive keeps a wait the server        *)
(* answered; "oldest", a closed session gives way to the AI's first.      *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS MaxId, MaxOpen, Bug

ASSUME MaxId >= 2 /\ MaxOpen >= 1 /\ Bug \in {"none", "first", "lost", "stuck", "oldest"}

VARIABLES
    open,       \* the ids of the sessions the server holds with the AI
    nextId,     \* the next id the server mints
    held,       \* the ids of the AI's sessions in the state the window holds
    shown,      \* the session the tab shows, 0 before any
    want,       \* Command-N's mark: the tab awaits the AI's first session above it; 0 for none
    asked,      \* the window's create is with the server, not answered yet
    answered,   \* the server answered the window's last create (made the session or refused it)
    ev          \* the last step's name (a ghost, for the action properties)

vars == <<open, nextId, held, shown, want, asked, answered, ev>>

Ids == 1 .. MaxId
Min(S) == CHOOSE i \in S : \A k \in S : i <= k
Max(S) == CHOOSE i \in S : \A k \in S : i >= k

\* The sessions in h above the mark w of Command-N: the new ones.
Fresh(h, w) == {i \in h : w # 0 /\ i > w}

\* The window starts holding nothing; the server holds the AI's first session (the ensure at launch).
Init ==
    /\ open = {1}
    /\ nextId = 2
    /\ held = {}
    /\ shown = 0
    /\ want = 0
    /\ asked = FALSE
    /\ answered = FALSE
    /\ ev = "init"

\* The server makes a session with the AI.
Make ==
    /\ nextId <= MaxId
    /\ open' = open \cup {nextId}
    /\ nextId' = nextId + 1
    /\ ev' = "make"
    /\ UNCHANGED <<held, shown, want, asked, answered>>

\* The server closes one (the person's /close, here or in another window).
Close(i) ==
    /\ i \in open
    /\ open' = open \ {i}
    /\ ev' = "close"
    /\ UNCHANGED <<nextId, held, shown, want, asked, answered>>

\* The server answers the window's create: it makes the session with the next id, or refuses (its limit on sessions,
\* the AI gone).
Serve(made) ==
    /\ asked
    /\ made => nextId <= MaxId
    /\ open' = IF made THEN open \cup {nextId} ELSE open
    /\ nextId' = IF made THEN nextId + 1 ELSE nextId
    /\ asked' = FALSE
    /\ answered' = TRUE
    /\ ev' = "serve"
    /\ UNCHANGED <<held, shown, want>>

\* The session in h that takes the place of s, which h no longer holds: the next older (the row below it in the list,
\* newest at the top), or the AI's first when none is older (and for a tab that showed none, s = 0).
Neighbour(h, s) ==
    LET older == {i \in h : i < s} IN
    IF older # {} THEN Max(older) ELSE Min(h)

\* What the window does there: its neighbour; the "oldest" bug, the AI's first.
GivesWay(h, s) == IF Bug = "oldest" THEN Min(h) ELSE Neighbour(h, s)

\* What the tab shows in a state holding h: the awaited new session once there is one; else the one it shows while
\* the state holds it; else its neighbour; with none, what it showed.
Shows(h) ==
    LET fresh == Fresh(h, want) IN
    CASE Bug # "lost" /\ fresh # {} -> Min(fresh)
      [] Bug = "first" /\ h # {}    -> Min(h)
      [] shown \in h                -> shown
      [] h # {}                     -> GivesWay(h, shown)
      [] OTHER                      -> shown

\* The window receives the server's newest state.
Receive ==
    /\ held' = open
    /\ shown' = Shows(open)
    /\ want' = IF Fresh(open, want) # {} \/ (answered /\ Bug # "stuck") THEN 0 ELSE want
    /\ ev' = "receive"
    /\ UNCHANGED <<open, nextId, asked, answered>>

\* Command-N: the window sends a create (the server's Make is the environment's) and awaits the session above the
\* highest id it knows; not while it awaits one, and not when it holds as many as the server keeps open.
New ==
    /\ shown # 0
    /\ want = 0
    /\ Cardinality(held) < MaxOpen
    /\ want' = Max(held \cup {shown})
    /\ asked' = TRUE
    /\ answered' = FALSE
    /\ ev' = "new"
    /\ UNCHANGED <<open, nextId, held, shown>>

\* The person picks session i of the AI, one the window holds: the tab shows it; no new session is awaited.
Pick(i) ==
    /\ i \in held
    /\ shown' = i
    /\ want' = 0
    /\ ev' = "pick"
    /\ UNCHANGED <<open, nextId, held, asked, answered>>

Next ==
    \/ Make
    \/ \E i \in Ids : Close(i)
    \/ \E made \in BOOLEAN : Serve(made)
    \/ Receive
    \/ New
    \/ \E i \in Ids : Pick(i)

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Properties

TypeOK ==
    /\ open \subseteq Ids /\ held \subseteq Ids
    /\ nextId \in 2 .. (MaxId + 1)
    /\ shown \in 0 .. MaxId /\ want \in 0 .. MaxId
    /\ asked \in BOOLEAN /\ answered \in BOOLEAN

\* The tab shows one of its AI's sessions in the state it holds, whenever that state holds any.
ShowsHeld == held # {} => shown \in held

\* No wait outlives the new session it waits for: once the window holds a session above the mark, none is awaited.
NoStaleWait == want # 0 => \A i \in held : i <= want

\* A new session asked for in the tab is the one it shows as soon as the window holds it.
NewIsShown ==
    [][ev' = "receive" /\ Fresh(held', want) # {} => shown' = Min(Fresh(held', want))]_vars

\* No wait outlives the server's answer: a state that shows the create answered ends it, whether the session came, was
\* refused, or was closed before the window saw it.
WaitEnds == [][ev' = "receive" /\ answered => want' = 0]_vars

\* A closed session the tab showed gives way to its neighbour in the list (Command-W: "selection moves to the
\* neighbour"), unless the new session asked for comes in the same state.
NeighbourShown ==
    [][ev' = "receive" /\ shown # 0 /\ shown \notin held' /\ held' # {} /\ Fresh(held', want) = {}
        => shown' = Neighbour(held', shown)]_vars

\* The tab's choice stays: what it shows changes only by the person's pick, or at a state that no longer holds it, or
\* that holds the new session asked for, or that gives a tab with none its first.
ChoiceStays ==
    [][shown' # shown =>
        \/ ev' = "pick"
        \/ ev' = "receive" /\ (shown = 0 \/ shown \notin held' \/ Fresh(held', want) # {})]_vars

=============================================================================
