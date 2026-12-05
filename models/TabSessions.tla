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
(* Command-W on the new session's page before its session came (Glenn,  *)
(* 2026-12-04: "user input cmd-w must have instant feedback."; CloseNew,   *)
(* Mirror::closeNewPage): the tab shows the session it showed, at once;   *)
(* the create is not taken back, so the window remembers its mark (drop)  *)
(* and archives the AI's first session above it once a state holds it,    *)
(* once, never showing it; a state that shows that create answered with   *)
(* none ends it. Command-N while that create is out makes its page at     *)
(* once but sends its own create only once the closed one is answered     *)
(* (deferred, Mirror::awaitNewDeferred), so one create of the window's is *)
(* with the server at a time and the window tells the two sessions apart. *)
(* The ghosts lastMade and doomed say which session the server made for   *)
(* the closed page's create; doomedAll every such session.                *)
(*                                                                         *)
(* OthersMake: other windows make sessions with the AI too (Make). With   *)
(* them, the first new session in the state that answers the closed       *)
(* page's create may be another window's made in that same interval, as   *)
(* "the first above the mark" may be for NewIsShown; the properties that  *)
(* need the window's own session (NeverShowsClosed, ArchivesItsOwn,       *)
(* ArchiveSent) are checked with OthersMake FALSE (TabSessionsOwn.cfg);   *)
(* with it TRUE the window still never shows what it archived, archives   *)
(* once, and keeps one create out.                                         *)
(*                                                                         *)
(* Bug, for the reversed witnesses: "none"; "first", a receive shows the   *)
(* AI's first session whatever was chosen; "lost", a receive forgets the   *)
(* awaited new session; "stuck", a receive keeps a wait the server        *)
(* answered; "oldest", a closed session gives way to the AI's first;      *)
(* "late", Command-W keeps the wait (the page's session is shown when it  *)
(* comes); "forget", Command-W forgets the create (nothing archived);     *)
(* "again", the archive is sent at every state that holds the session;    *)
(* "show", a session the window archived can be given way to.             *)
(*                                                                         *)
(* The opening prompt (Glenn, 2026-12-04: "When I load a new session with *)
(* cmd-n, please implicitly put in as if i typed it "Let's begin"";        *)
(* sync::PageQueue, FrameHost::queueOpening and sendAfterCreate): Command-N*)
(* puts it on the page first (due); what the person enters on the page     *)
(* waits behind it (Type, typed). When the wait ends with the session the  *)
(* opening goes to it first, once; a wait that ends otherwise (refused,    *)
(* closed, left) drops it. No other step sends one. The ghosts: newMade,   *)
(* the sessions a Command-N wait ended with; opened, those the opening     *)
(* went to; early, a typed prompt went before it; openedTwice, it went     *)
(* twice to one session. More bugs: "early", the typed prompts go first;   *)
(* "twice", it goes again at a later state; "pickopens", a pick sends one; *)
(* "noopening", the wait ends with the session and none goes.              *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS MaxId, MaxOpen, Bug, OthersMake

ASSUME MaxId >= 2 /\ MaxOpen >= 1 /\ OthersMake \in BOOLEAN /\
       Bug \in {"none", "first", "lost", "stuck", "oldest", "late", "forget", "again", "show", "early", "twice",
               "pickopens", "noopening"}

VARIABLES
    open,       \* the ids of the sessions the server holds with the AI
    nextId,     \* the next id the server mints
    held,       \* the ids of the AI's sessions in the state the window holds
    shown,      \* the session the tab shows, 0 before any
    want,       \* Command-N's mark: the tab awaits the AI's first session above it; 0 for none
    asked,      \* the window's create is with the server, not answered yet
    answered,   \* the server answered the window's last create (made the session or refused it)
    drop,       \* the mark of the closed page's create whose session the window will archive; 0 for none
    dropAsked,  \* that create is with the server, not answered yet
    dropAnswered, \* the server answered it (made its session or refused it)
    dropKeep,   \* that create's page was left by a pick, not closed: its session is kept, never archived
    deferred,   \* Command-N's page whose create waits for the closed page's to be answered
    archived,   \* the sessions the window archived that way
    twice,      \* an archive was sent for a session already archived (a ghost)
    lastMade,   \* the session the server made for the window's last live create; 0 if refused (a ghost)
    doomed,     \* the session the server made for the closed page's create; 0 for none yet (a ghost)
    doomedAll,  \* every such session (a ghost)
    due,        \* the opening prompt waits on the new page (PageQueue::due)
    typed,      \* something the person entered waits on the new page, behind it (PageQueue::typed)
    opened,     \* the sessions the opening prompt was sent to (a ghost)
    newMade,    \* the sessions a Command-N wait ended with (a ghost)
    early,      \* a typed prompt was sent before the opening prompt that was due (a ghost)
    openedTwice, \* the opening prompt was sent to a session that had it (a ghost)
    ev          \* the last step's name (a ghost, for the action properties)

vars == <<open, nextId, held, shown, want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, deferred, archived,
          twice, lastMade, doomed, doomedAll, ev, due, typed, opened, newMade, early, openedTwice>>
openVars == <<due, typed, opened, newMade, early, openedTwice>>
dropVars == <<drop, dropAsked, dropAnswered, dropKeep, deferred, archived, twice, lastMade, doomed, doomedAll>>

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
    /\ drop = 0 /\ dropAsked = FALSE /\ dropAnswered = FALSE /\ dropKeep = FALSE /\ deferred = FALSE
    /\ archived = {} /\ twice = FALSE /\ lastMade = 0 /\ doomed = 0 /\ doomedAll = {}
    /\ due = FALSE /\ typed = FALSE /\ opened = {} /\ newMade = {} /\ early = FALSE /\ openedTwice = FALSE
    /\ ev = "init"

\* The server makes a session with the AI.
Make ==
    /\ OthersMake
    /\ nextId <= MaxId
    /\ open' = open \cup {nextId}
    /\ nextId' = nextId + 1
    /\ ev' = "make"
    /\ UNCHANGED <<held, shown, want, asked, answered>> /\ UNCHANGED dropVars /\ UNCHANGED openVars

\* The server closes one (the person's /close, here or in another window).
Close(i) ==
    /\ i \in open
    /\ open' = open \ {i}
    /\ ev' = "close"
    /\ UNCHANGED <<nextId, held, shown, want, asked, answered>> /\ UNCHANGED dropVars /\ UNCHANGED openVars

\* The server answers the window's create: it makes the session with the next id, or refuses (its limit on sessions,
\* the AI gone). The one with the server is the closed page's (dropAsked) or the live one (asked), never both.
Serve(made) ==
    /\ asked \/ dropAsked
    /\ made => nextId <= MaxId
    /\ open' = IF made THEN open \cup {nextId} ELSE open
    /\ nextId' = IF made THEN nextId + 1 ELSE nextId
    /\ IF dropAsked
       THEN /\ dropAsked' = FALSE /\ dropAnswered' = TRUE
            /\ doomed' = IF made /\ ~dropKeep THEN nextId ELSE 0
            /\ doomedAll' = IF made /\ ~dropKeep THEN doomedAll \cup {nextId} ELSE doomedAll
            /\ UNCHANGED <<asked, answered, lastMade>>
       ELSE /\ asked' = FALSE /\ answered' = TRUE
            /\ lastMade' = IF made THEN nextId ELSE 0
            /\ UNCHANGED <<dropAsked, dropAnswered, doomed, doomedAll>>
    /\ ev' = "serve"
    /\ UNCHANGED <<held, shown, want, drop, dropKeep, deferred, archived, twice>> /\ UNCHANGED openVars

\* The session in h that takes the place of s, which h no longer holds: the next older (the row below it in the list,
\* newest at the top), or the AI's first when none is older (and for a tab that showed none, s = 0).
Neighbour(h, s) ==
    LET older == {i \in h : i < s} IN
    IF older # {} THEN Max(older) ELSE Min(h)

\* What the window does there: its neighbour; the "oldest" bug, the AI's first.
GivesWay(h, s) == IF Bug = "oldest" THEN Min(h) ELSE Neighbour(h, s)

\* What the tab shows in a state holding h: the awaited new session once there is one; else the one it shows while
\* the state holds it; else its neighbour; with none, what it showed.
\* What the tab may show of h: none the window archived (the "show" bug: those too).
Showable(h, arch) == IF Bug = "show" THEN h ELSE h \ arch
Shows(h, arch) ==
    LET fresh == Fresh(h \ arch, want)
        g == Showable(h, arch) IN
    CASE Bug # "lost" /\ fresh # {} -> Min(fresh)
      [] Bug = "first" /\ g # {}    -> Min(g)
      [] shown \in g                -> shown
      [] g # {}                     -> GivesWay(g, shown)
      [] OTHER                      -> shown

\* The window receives the server's newest state. First the closed page's create, once a state shows it answered:
\* the AI's first session above its mark that the window has not archived is archived now, once, and the wait on it
\* ends, with or without one (the "again" bug: archive at every state, never ending). Never before the answer: a
\* session above the mark may be another window's until then, and each state before the answer raises the mark past
\* every session it holds, which are not the create's. Then the tab's own wait, as before; a deferred
\* Command-N sends its create once the closed one has ended, awaiting above the highest id the window holds, or, at
\* the limit on sessions, gives up as a refused create does.
Receive ==
    LET fd == IF Bug = "again" THEN Fresh(open, drop) ELSE Fresh(open, drop) \ archived
        res == drop # 0 /\ dropAnswered
        arch == IF res /\ ~dropKeep /\ fd # {} THEN {Min(fd)} ELSE {}
        archived2 == archived \cup arch
        shown2 == Shows(open, archived2)
        sendNow == deferred /\ res /\ Cardinality(open) < MaxOpen
        fr == Fresh(open \ archived2, want)
        madeEnd == want # 0 /\ fr # {}                  \* the wait ends with its session: Mirror's WaitEnd Made
        otherEnd == (want # 0 /\ fr = {} /\ answered /\ Bug # "stuck") \/ (deferred /\ res /\ ~sendNow)
        made == IF madeEnd THEN Min(fr) ELSE 0
        sendOpening == madeEnd /\ due /\ Bug # "noopening"
    IN
    /\ held' = open
    /\ archived' = archived2 \cap open    \* one the server no longer holds is let go (ids are never reused)
    /\ twice' = (twice \/ arch \cap archived # {})
    /\ drop' = IF res /\ Bug # "again" THEN 0
              ELSE IF drop # 0 /\ ~res THEN Max({drop} \cup open)    \* held before the answer: not the create's
              ELSE drop
    /\ dropAnswered' = IF res /\ Bug # "again" THEN FALSE ELSE dropAnswered
    /\ dropKeep' = IF res /\ Bug # "again" THEN FALSE ELSE dropKeep
    /\ deferred' = (deferred /\ ~res)
    /\ shown' = shown2
    /\ want' = IF sendNow THEN Max(open \cup {shown2})
               ELSE IF Fresh(open \ archived2, want) # {} \/ (answered /\ Bug # "stuck") THEN 0 ELSE want
    /\ asked' = (asked \/ sendNow)
    /\ answered' = (answered /\ ~sendNow)
    \* The page settles (sendAfterCreate): the session made takes the opening first, then what was typed; any other
    \* end drops the opening (and gives what was typed back to the held bubble).
    /\ newMade' = IF madeEnd THEN newMade \cup {made} ELSE newMade
    /\ opened' = IF sendOpening THEN opened \cup {made} ELSE opened
    /\ openedTwice' = (openedTwice \/ (sendOpening /\ made \in opened) \/
                       (Bug = "twice" /\ ~madeEnd /\ shown \in opened))
    /\ early' = (early \/ (madeEnd /\ due /\ typed /\ Bug = "early"))
    /\ due' = (due /\ ~madeEnd /\ ~otherEnd)
    /\ typed' = (typed /\ ~madeEnd /\ ~otherEnd)
    /\ ev' = "receive"
    /\ UNCHANGED <<open, nextId, dropAsked, lastMade, doomed, doomedAll>>

\* Command-N: the window sends a create (the server's Make is the environment's) and awaits the session above the
\* highest id it knows; not while it awaits one, and not when it holds as many as the server keeps open.
\* While a closed page's create is out (drop), the page shows at once and the create waits (deferred).
New ==
    /\ shown # 0
    /\ want = 0
    /\ ~deferred
    /\ Cardinality(held) < MaxOpen
    /\ IF drop # 0
       THEN /\ deferred' = TRUE /\ UNCHANGED <<want, asked, answered>>
       ELSE /\ want' = Max(held \cup {shown}) /\ asked' = TRUE /\ answered' = FALSE /\ UNCHANGED deferred
    /\ due' = TRUE /\ typed' = FALSE      \* the opening prompt first on the page (queueOpening)
    /\ ev' = "new"
    /\ UNCHANGED <<open, nextId, held, shown, drop, dropAsked, dropAnswered, dropKeep, archived, twice, lastMade, doomed,
                   doomedAll, opened, newMade, early, openedTwice>>

\* Command-W on the new page before its session came: the tab shows what it showed (shown is unchanged: the model's
\* tab never left it), the wait ends; a create with the server, or answered and not yet received, becomes the closed
\* page's (its session, if made, is doomed); a deferred one is never sent.
CloseNew ==
    /\ want # 0 \/ deferred
    /\ IF deferred
       THEN /\ deferred' = FALSE
            /\ UNCHANGED <<want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, doomed, doomedAll>>
       ELSE /\ want' = IF Bug = "late" THEN want ELSE 0
            /\ drop' = IF Bug \in {"late", "forget"} THEN 0 ELSE want
            /\ dropAsked' = asked
            /\ dropKeep' = FALSE
            /\ asked' = (asked /\ Bug = "late")
            /\ dropAnswered' = ~asked
            /\ doomed' = IF ~asked THEN lastMade ELSE 0
            /\ doomedAll' = IF ~asked /\ lastMade # 0 THEN doomedAll \cup {lastMade} ELSE doomedAll
            /\ UNCHANGED <<answered, deferred>>
    /\ due' = FALSE /\ typed' = FALSE    \* the opening dropped, what was typed back to the held bubble
    /\ ev' = "closenew"
    /\ UNCHANGED <<open, nextId, held, shown, archived, twice, lastMade, opened, newMade, early, openedTwice>>

\* The person picks session i of the AI, one the window holds and has not archived: the tab shows it; no new session
\* is awaited, none deferred. A new page left so, its create sent, keeps that create in mind as a closed page's
\* (drop) whose session is kept, not archived (dropKeep), so the next Command-N waits for its answer and tells the
\* two apart.
Pick(i) ==
    /\ i \in held
    /\ i \notin archived
    /\ shown' = i
    /\ want' = 0
    /\ deferred' = FALSE
    /\ IF want # 0
       THEN /\ drop' = want /\ dropAsked' = asked /\ asked' = FALSE /\ dropAnswered' = ~asked /\ dropKeep' = TRUE
       ELSE UNCHANGED <<drop, dropAsked, asked, dropAnswered, dropKeep>>
    /\ due' = FALSE /\ typed' = FALSE    \* a page left: the same as a close
    /\ opened' = IF Bug = "pickopens" THEN opened \cup {i} ELSE opened
    /\ openedTwice' = (openedTwice \/ (Bug = "pickopens" /\ i \in opened))
    /\ ev' = "pick"
    /\ UNCHANGED <<open, nextId, held, answered, archived, twice, lastMade, doomed, doomedAll, newMade, early>>

\* The person enters a prompt on the new page before its session came: it waits behind the opening (PageQueue::enter).
Type ==
    /\ want # 0 \/ deferred
    /\ typed' = TRUE
    /\ ev' = "type"
    /\ UNCHANGED <<open, nextId, held, shown, want, asked, answered>> /\ UNCHANGED dropVars
    /\ UNCHANGED <<due, opened, newMade, early, openedTwice>>

Next ==
    \/ Make
    \/ \E i \in Ids : Close(i)
    \/ \E made \in BOOLEAN : Serve(made)
    \/ Receive
    \/ New
    \/ CloseNew
    \/ \E i \in Ids : Pick(i)
    \/ Type

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Properties

TypeOK ==
    /\ open \subseteq Ids /\ held \subseteq Ids
    /\ nextId \in 2 .. (MaxId + 1)
    /\ shown \in 0 .. MaxId /\ want \in 0 .. MaxId
    /\ asked \in BOOLEAN /\ answered \in BOOLEAN
    /\ drop \in 0 .. MaxId /\ dropAsked \in BOOLEAN /\ dropAnswered \in BOOLEAN /\ dropKeep \in BOOLEAN
    /\ deferred \in BOOLEAN
    /\ archived \subseteq Ids /\ twice \in BOOLEAN
    /\ lastMade \in 0 .. MaxId /\ doomed \in 0 .. MaxId /\ doomedAll \subseteq Ids
    /\ due \in BOOLEAN /\ typed \in BOOLEAN /\ opened \subseteq Ids /\ newMade \subseteq Ids
    /\ early \in BOOLEAN /\ openedTwice \in BOOLEAN

\* The tab shows one of its AI's sessions in the state it holds, whenever that state holds any it may show.
ShowsHeld == held \ archived # {} => shown \in held

\* No wait outlives the new session it waits for: once the window holds a session above the mark, none is awaited.
NoStaleWait == want # 0 => \A i \in held \ archived : i <= want

\* One create of the window's is with the server at a time: a deferred page waits for no create but the closed one's.
OneCreateOut == ~(asked /\ dropAsked) /\ (deferred => want = 0 /\ ~asked)

\* A session the window archived is never the one the tab shows.
ShownNotArchived == shown \notin archived

\* Each archive is sent once.
ArchiveOnce == ~twice

\* The opening prompt: only on a new page; only to a session a Command-N wait ended with; once; before anything typed;
\* and it goes when the wait ends with the session.
OpeningOnPage == (due \/ typed) => (want # 0 \/ deferred)
OpeningOnlyNew == opened \subseteq newMade
OpeningOnce == ~openedTwice
OpeningFirst == ~early
OpeningSent == [][ev' = "receive" /\ due /\ newMade' # newMade => newMade' \ newMade \subseteq opened']_vars

\* With no other window making sessions: a session closed while it was being made is never shown...
NeverShowsClosed == shown \notin doomedAll
\* ... the window archives only such sessions ...
ArchivesItsOwn == archived \subseteq doomedAll
\* ... and archives it at the first state that holds it.
ArchiveSent == [][ev' = "receive" /\ doomed # 0 /\ doomed \in held' => doomed \in archived']_vars

\* A new session asked for in the tab is the one it shows as soon as the window holds it.
NewIsShown ==
    [][ev' = "receive" /\ Fresh(held' \ archived', want) # {} => shown' = Min(Fresh(held' \ archived', want))]_vars

\* No wait outlives the server's answer: a state that shows the create answered ends it, whether the session came, was
\* refused, or was closed before the window saw it (unless a deferred create goes in that step, which starts a new
\* wait).
WaitEnds == [][ev' = "receive" /\ answered /\ answered' => want' = 0]_vars

\* A closed session the tab showed gives way to its neighbour in the list (Command-W: "selection moves to the
\* neighbour"), unless the new session asked for comes in the same state.
NeighbourShown ==
    [][ev' = "receive" /\ shown # 0 /\ shown \notin held' /\ held' \ archived' # {} /\
        Fresh(held' \ archived', want) = {}
        => shown' = Neighbour(held' \ archived', shown)]_vars

\* The tab's choice stays: what it shows changes only by the person's pick, or at a state that no longer holds it, or
\* that holds the new session asked for, or that gives a tab with none its first.
ChoiceStays ==
    [][shown' # shown =>
        \/ ev' = "pick"
        \/ ev' = "receive" /\ (shown = 0 \/ shown \notin held' \/ Fresh(held' \ archived', want) # {})]_vars

=============================================================================
