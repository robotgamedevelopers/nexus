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
(* Command-L loads an archived session (gone; Glenn, 2026-12-04:         *)
(* "command-l = LOAD"): its page shows at once, pending, as Command-N's    *)
(* does, and the window asks the server for it back by its id             *)
(* (Mirror::awaitLoadShown); the server opens it again under its own id,  *)
(* or refuses (the limit on open sessions). The tab shows it once a state *)
(* holds it; a state that shows the load answered without it ends the     *)
(* wait. One create or load of the tab's is with the server at a time     *)
(* (OneCreateOut): Command-N's session is the AI's first above a mark, and *)
(* a loaded session's old id may be above it, so a load pressed while a   *)
(* create (a Command-N's, a closed or left page's) is out waits (deferred) *)
(* and goes once that one is answered, made or refused; Command-N pressed *)
(* while a load is out waits likewise. A press on a pending page leaves it *)
(* as a pick does: a create or load already sent is kept in mind (drop,    *)
(* dropBack) and its session kept, one deferred is never sent, and what   *)
(* was entered on the page goes back to the held bubble (fate). A load of *)
(* the session already awaited does nothing. Every press is answered:      *)
(* under fair service (FairSpec) every wait and every deferred press ends  *)
(* (TabSessionsLive.cfg). Its place in the menu is its id's (sessionRows:  *)
(* by creation), which no step here changes. Unarchive: another window     *)
(* loads one (with OthersMake).                                            *)
(*                                                                         *)
(* Bug, for the reversed witnesses: "none"; "first", a receive shows the   *)
(* AI's first session whatever was chosen; "lost", a receive forgets the   *)
(* awaited new session; "stuck", a receive keeps a wait the server        *)
(* answered; "oldest", a closed session gives way to the AI's first;      *)
(* "late", Command-W keeps the wait (the page's session is shown when it  *)
(* comes); "forget", Command-W forgets the create (nothing archived);     *)
(* "again", the archive is sent at every state that holds the session;    *)
(* "show", a session the window archived can be given way to;             *)
(* "rearchive", a closed load's session is archived though the tab's page *)
(* awaits it back (Command-L on it again after Command-W on its page).    *)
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
(* "noopening", the wait ends with the session and none goes. And for     *)
(* Command-L: "unseen", a receive passes over the session loaded;        *)
(* "eager", a load pressed while a create is out goes at once; "losetyped",*)
(* a load pressed on a page drops what was entered there; "stall", a      *)
(* deferred load is never sent.                                            *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS MaxId, MaxOpen, Bug, OthersMake

ASSUME MaxId >= 2 /\ MaxOpen >= 1 /\ OthersMake \in BOOLEAN /\
       Bug \in {"none", "first", "lost", "stuck", "oldest", "late", "forget", "again", "show", "early", "twice",
               "pickopens", "noopening", "unseen", "eager", "losetyped", "stall", "rearchive"}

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
    gone,       \* the AI's archived sessions the server keeps (Command-W), which a load may open again
    back,       \* Command-L: the archived session the tab's page awaits back (sent, or deferred); 0 for none
    dropBack,   \* the closed or left page's load: the session it names; 0 when that create is no load (or none)
    seenMax,    \* the highest id of the AI's any state the window received held (Mirror::highestSeen)
    fate,       \* what the last step did with what was entered on a page it ended: "sent", "back" (to the held
                \* bubble) or "none" (a ghost)
    ev          \* the last step's name (a ghost, for the action properties)

vars == <<open, nextId, held, shown, want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, deferred, archived,
          twice, lastMade, doomed, doomedAll, ev, due, typed, opened, newMade, early, openedTwice, gone, back, dropBack,
          fate, seenMax>>
openVars == <<due, typed, opened, newMade, early, openedTwice>>
dropVars == <<drop, dropAsked, dropAnswered, dropKeep, deferred, archived, twice, lastMade, doomed, doomedAll, back,
              dropBack, seenMax>>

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
    /\ gone = {} /\ back = 0 /\ dropBack = 0 /\ fate = "none" /\ seenMax = 0
    /\ ev = "init"

\* The server makes a session with the AI.
Make ==
    /\ OthersMake
    /\ nextId <= MaxId
    /\ open' = open \cup {nextId}
    /\ nextId' = nextId + 1
    /\ ev' = "make" /\ fate' = "none"
    /\ UNCHANGED <<held, shown, want, asked, answered, gone>> /\ UNCHANGED dropVars /\ UNCHANGED openVars

\* The server archives one (the person's Command-W, here or in another window); it keeps it, for a load.
Close(i) ==
    /\ i \in open
    /\ open' = open \ {i}
    /\ gone' = gone \cup {i}
    /\ ev' = "close" /\ fate' = "none"
    /\ UNCHANGED <<nextId, held, shown, want, asked, answered>> /\ UNCHANGED dropVars /\ UNCHANGED openVars

\* Another window loads one of the AI's archived sessions, one this window has held. Not modelled: one made and
\* archived by others wholly between two states this window received, then loaded by them during this window's
\* Command-N: like another device's create in that round trip, the window may take it for its own (above).
Unarchive(i) ==
    /\ OthersMake
    /\ i \in gone
    /\ i <= seenMax
    /\ open' = open \cup {i}
    /\ gone' = gone \ {i}
    /\ ev' = "unarchive" /\ fate' = "none"
    /\ UNCHANGED <<nextId, held, shown, want, asked, answered>> /\ UNCHANGED dropVars /\ UNCHANGED openVars

\* The server answers the window's create or load: a create makes the session with the next id, a load opens the
\* archived session again under its own id; or it refuses (its limit on sessions, the AI gone, a load of one no longer
\* archived). The one with the server is the closed or left page's (dropAsked) or the live one (asked), never both.
Serve(made) ==
    /\ asked \/ dropAsked
    /\ LET b == IF dropAsked THEN dropBack ELSE back
           id == IF b # 0 THEN b ELSE nextId
       IN /\ made => IF b # 0 THEN b \in gone ELSE nextId <= MaxId
          /\ open' = IF made THEN open \cup {id} ELSE open
          /\ nextId' = IF made /\ b = 0 THEN nextId + 1 ELSE nextId
          /\ gone' = IF made THEN gone \ {id} ELSE gone
          /\ IF dropAsked
             THEN /\ dropAsked' = FALSE /\ dropAnswered' = TRUE
                  /\ doomed' = IF made /\ ~dropKeep THEN id ELSE 0
                  /\ doomedAll' = IF made /\ ~dropKeep THEN doomedAll \cup {id} ELSE doomedAll
                  /\ UNCHANGED <<asked, answered, lastMade>>
             ELSE /\ asked' = FALSE /\ answered' = TRUE
                  /\ lastMade' = IF made THEN id ELSE 0
                  /\ UNCHANGED <<dropAsked, dropAnswered, doomed, doomedAll>>
    /\ ev' = "serve" /\ fate' = "none"
    /\ UNCHANGED <<held, shown, want, drop, dropKeep, deferred, archived, twice, back, dropBack, seenMax>>
    /\ UNCHANGED openVars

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
Shows(h, arch, lb) ==
    LET fresh == Fresh(h \ arch, want)
        g == Showable(h, arch) IN
    CASE Bug # "unseen" /\ lb # 0 /\ lb \in h \ arch -> back
      [] Bug # "lost" /\ fresh # {} -> Min(fresh)
      [] Bug = "first" /\ g # {}    -> Min(g)
      [] shown \in g                -> shown
      [] g # {}                     -> GivesWay(g, shown)
      [] OTHER                      -> shown

\* A state that shows a closed page's load answered, while the tab's page awaits that same session back (Command-L on
\* it again after Command-W on its page, deferred behind the closed one): the person asked for it again, so it is
\* theirs, as Load's "loaded again" makes it. The window does not archive it (Mirror::apply); a state that holds it
\* shows it, and one that does not sends the deferred load.
ReloadsClosed == dropAnswered /\ dropBack # 0 /\ deferred /\ back = dropBack

\* The window receives the server's newest state. First the closed page's create, once a state shows it answered:
\* the AI's first session above its mark that the window has not archived is archived now, once, and the wait on it
\* ends, with or without one (the "again" bug: archive at every state, never ending). Never before the answer: a
\* session above the mark may be another window's until then, and each state before the answer raises the mark past
\* every session it holds, which are not the create's. A closed page's load archives the session it named, if the
\* state holds it. Then the tab's own wait: Command-N's ends with the AI's first session above its mark, a load's with
\* the session it named, each shown; either ends with none once the state shows it answered. A deferred create or load
\* goes once the one it waited for has ended, whatever its answer: a create awaiting above the highest id the window
\* holds, or, at the limit on sessions, given up as a refused create is; a load as it was pressed (the "stall" bug:
\* a deferred load never goes).
Receive ==
    LET fd == IF dropBack # 0 THEN ({dropBack} \cap open) \ archived
              ELSE IF Bug = "again" THEN Fresh(open, drop) ELSE Fresh(open, drop) \ archived
        res == (drop # 0 \/ dropBack # 0) /\ dropAnswered
        \* A closed load's session the tab has come to show meanwhile (given way to) is the tab's: not archived.
        \* So is one the tab's page awaits back (ReloadsClosed; the "rearchive" bug: archived all the same).
        reload == ReloadsClosed /\ Bug # "rearchive"
        arch == IF res /\ ~dropKeep /\ fd # {} /\ dropBack \notin {shown} \ {0} /\ ~reload THEN {Min(fd)} ELSE {}
        archived2 == archived \cup arch
        stalled == Bug = "stall" /\ back # 0
        \* The load the page awaits now: one sent, or one held back whose wait is over (a state that holds its session
        \* already, another window having loaded it, ends it with no load sent).
        lb == IF back # 0 /\ (~deferred \/ (res /\ ~stalled)) THEN back ELSE 0
        shown2 == Shows(open, archived2, lb)
        fr == Fresh(open \ archived2, want)
        newEnd == want # 0 /\ fr # {}                  \* Command-N's wait ends with its session: WaitEnd Made
        loadEnd == lb # 0 /\ lb \in open \ archived2     \* a load's: WaitEnd Made
        sendNow == deferred /\ res /\ ~stalled /\ IF back # 0 THEN ~loadEnd ELSE Cardinality(open) < MaxOpen
        madeEnd == newEnd \/ loadEnd
        otherEnd == (want # 0 /\ fr = {} /\ answered /\ Bug # "stuck") \/
                    (back # 0 /\ ~deferred /\ ~loadEnd /\ answered) \/
                    (deferred /\ res /\ ~stalled /\ ~sendNow /\ ~loadEnd)
        made == IF newEnd THEN Min(fr) ELSE IF loadEnd THEN back ELSE 0
        sendOpening == newEnd /\ due /\ Bug # "noopening"
    IN
    /\ held' = open
    /\ archived' = archived2 \cap open    \* one the server no longer holds is let go (ids are never reused)
    /\ twice' = (twice \/ arch \cap archived # {})
    /\ drop' = IF res /\ Bug # "again" THEN 0
              ELSE IF drop # 0 /\ ~res THEN Max({drop} \cup open)    \* held before the answer: not the create's
              ELSE drop
    /\ dropBack' = IF res /\ Bug # "again" THEN 0 ELSE dropBack
    /\ dropAnswered' = IF res /\ Bug # "again" THEN FALSE ELSE dropAnswered
    \* A closed load's session that a state holds before the answer was loaded by another window: not the window's to
    \* archive.
    /\ dropKeep' = IF res /\ Bug # "again" THEN FALSE ELSE dropKeep \/ (dropBack # 0 /\ ~res /\ dropBack \in open)
    /\ deferred' = (deferred /\ ~(res /\ ~stalled))
    /\ shown' = shown2
    /\ seenMax' = Max(open \cup {seenMax})
    /\ want' = IF sendNow /\ back = 0 THEN Max(open \cup {shown2, seenMax})
               ELSE IF fr # {} \/ (answered /\ Bug # "stuck") THEN 0 ELSE want
    /\ back' = IF madeEnd \/ otherEnd THEN 0 ELSE back
    /\ asked' = (asked \/ sendNow)
    /\ answered' = (answered /\ ~sendNow)
    \* The page settles (sendAfterCreate): the session made takes the opening first, then what was typed; any other
    \* end drops the opening (and gives what was typed back to the held bubble).
    /\ newMade' = IF newEnd THEN newMade \cup {made} ELSE newMade
    /\ opened' = IF sendOpening THEN opened \cup {made} ELSE opened
    /\ openedTwice' = (openedTwice \/ (sendOpening /\ made \in opened) \/
                       (Bug = "twice" /\ ~newEnd /\ shown \in opened))
    /\ early' = (early \/ (newEnd /\ due /\ typed /\ Bug = "early"))
    /\ due' = (due /\ ~madeEnd /\ ~otherEnd)
    /\ typed' = (typed /\ ~madeEnd /\ ~otherEnd)
    /\ fate' = IF typed /\ madeEnd THEN "sent" ELSE IF typed /\ otherEnd THEN "back" ELSE "none"
    \* Asked for again (ReloadsClosed): no longer a session closed while it was being made.
    /\ doomed' = IF ReloadsClosed /\ doomed = dropBack THEN 0 ELSE doomed
    /\ doomedAll' = IF ReloadsClosed THEN doomedAll \ {dropBack} ELSE doomedAll
    /\ ev' = "receive"
    /\ UNCHANGED <<open, nextId, dropAsked, lastMade, gone>>

\* A pending page's wait left for another press's page (leave: its create or load sent, not deferred): kept in mind as
\* a left page's (drop, dropBack), whose session is kept, not archived (dropKeep), so the next create or load waits for
\* its answer. A deferred one is never sent.
Leave ==
    /\ drop' = want /\ dropBack' = back /\ dropAsked' = asked /\ dropAnswered' = ~asked /\ dropKeep' = TRUE

\* Command-N: the window sends a create (the server's Make is the environment's) and awaits the session above the
\* highest id it knows; not while it awaits one (or defers one), and not when it holds as many as the server keeps
\* open. On a load's page it leaves that page first. While a closed or left page's create or load is out (drop,
\* dropBack), the page shows at once and the create waits (deferred).
New ==
    /\ shown # 0
    /\ want = 0
    /\ ~(deferred /\ back = 0)
    /\ Cardinality(held) < MaxOpen
    /\ LET leave == back # 0 /\ ~deferred
           out == leave \/ drop # 0 \/ dropBack # 0
       IN /\ IF leave THEN Leave ELSE UNCHANGED <<drop, dropBack, dropAsked, dropAnswered, dropKeep>>
          /\ IF out
             THEN /\ deferred' = TRUE /\ want' = 0 /\ asked' = (asked /\ ~leave) /\ UNCHANGED answered
             ELSE /\ want' = Max(held \cup {shown, seenMax}) /\ asked' = TRUE /\ answered' = FALSE /\ deferred' = FALSE
    /\ back' = 0
    /\ due' = TRUE /\ typed' = FALSE      \* the opening prompt first on the page (queueOpening)
    /\ fate' = IF typed THEN "back" ELSE "none"
    /\ ev' = "new"
    /\ UNCHANGED <<open, nextId, held, shown, archived, twice, lastMade, doomed, doomedAll, opened, newMade, early,
                   openedTwice, gone, seenMax>>

\* Command-L's pick: the window loads archived session i, one it does not hold (a page of the server's named it), not
\* the one its page awaits already nor the one the tab shows (gone from a state holding none of the AI's, until the
\* ensure that follows an archive makes one): the page shows at once, and the load goes now, or, while a create or load of the
\* tab's is out, once that one is answered (deferred; the "eager" bug: at once). A pending page is left first.
Load(i) ==
    /\ i \in gone
    /\ i \notin held
    /\ shown \notin {0, i}
    /\ back # i
    /\ LET leave == want # 0 \/ (back # 0 /\ ~deferred)
           out == leave \/ drop # 0 \/ dropBack # 0
       IN /\ IF leave THEN Leave ELSE UNCHANGED <<drop, dropBack, dropAsked, dropAnswered, dropKeep>>
          /\ IF out /\ Bug # "eager"
             THEN /\ deferred' = TRUE /\ asked' = (asked /\ ~leave) /\ UNCHANGED answered
             ELSE /\ deferred' = FALSE /\ asked' = TRUE /\ answered' = FALSE
    /\ back' = i
    /\ want' = 0
    /\ due' = FALSE /\ typed' = FALSE    \* no opening prompt; what was entered on a page left goes back
    /\ fate' = IF typed /\ Bug # "losetyped" THEN "back" ELSE "none"
    \* Loaded again: no longer a session closed while it was being made.
    /\ doomed' = IF doomed = i THEN 0 ELSE doomed
    /\ doomedAll' = doomedAll \ {i}
    /\ ev' = "load"
    /\ UNCHANGED <<open, nextId, held, shown, archived, twice, lastMade, opened, newMade, early, openedTwice, gone,
                   seenMax>>

\* Command-W on the new page before its session came: the tab shows what it showed (shown is unchanged: the model's
\* tab never left it), the wait ends; a create or load with the server, or answered and not yet received, becomes the
\* closed page's (its session, if made, is doomed); a deferred one is never sent.
CloseNew ==
    /\ want # 0 \/ back # 0 \/ deferred
    /\ IF deferred
       THEN /\ deferred' = FALSE /\ back' = 0
            /\ UNCHANGED <<want, asked, answered, drop, dropBack, dropAsked, dropAnswered, dropKeep, doomed, doomedAll>>
       ELSE /\ want' = IF Bug = "late" THEN want ELSE 0
            /\ back' = IF Bug = "late" THEN back ELSE 0
            /\ drop' = IF Bug \in {"late", "forget"} THEN 0 ELSE want
            /\ dropBack' = IF Bug \in {"late", "forget"} THEN 0 ELSE back
            /\ dropAsked' = asked
            /\ dropKeep' = FALSE
            /\ asked' = (asked /\ Bug = "late")
            /\ dropAnswered' = ~asked
            /\ doomed' = IF ~asked THEN lastMade ELSE 0
            /\ doomedAll' = IF ~asked /\ lastMade # 0 THEN doomedAll \cup {lastMade} ELSE doomedAll
            /\ UNCHANGED <<answered, deferred>>
    /\ due' = FALSE /\ typed' = FALSE    \* the opening dropped, what was typed back to the held bubble
    /\ fate' = IF typed THEN "back" ELSE "none"
    /\ ev' = "closenew"
    /\ UNCHANGED <<open, nextId, held, shown, archived, twice, lastMade, opened, newMade, early, openedTwice, gone,
                   seenMax>>

\* The person picks session i of the AI, one the window holds and has not archived: the tab shows it; no new session
\* or load is awaited, none deferred. A page left so, its create or load sent, is kept in mind (Leave).
Pick(i) ==
    /\ i \in held
    /\ i \notin archived
    /\ shown' = i
    /\ want' = 0
    /\ back' = 0
    /\ deferred' = FALSE
    /\ IF want # 0 \/ (back # 0 /\ ~deferred)
       THEN Leave /\ asked' = FALSE
       ELSE UNCHANGED <<drop, dropBack, dropAsked, asked, dropAnswered, dropKeep>>
    /\ due' = FALSE /\ typed' = FALSE    \* a page left: the same as a close
    /\ fate' = IF typed THEN "back" ELSE "none"
    /\ opened' = IF Bug = "pickopens" THEN opened \cup {i} ELSE opened
    /\ openedTwice' = (openedTwice \/ (Bug = "pickopens" /\ i \in opened))
    /\ ev' = "pick"
    /\ UNCHANGED <<open, nextId, held, answered, archived, twice, lastMade, doomed, doomedAll, newMade, early, gone,
                   seenMax>>

\* The person enters a prompt on a pending page before its session came: it waits behind the opening, if any
\* (PageQueue::enter).
Type ==
    /\ want # 0 \/ back # 0 \/ deferred
    /\ typed' = TRUE
    /\ ev' = "type" /\ fate' = "none"
    /\ UNCHANGED <<open, nextId, held, shown, want, asked, answered, gone>> /\ UNCHANGED dropVars
    /\ UNCHANGED <<due, opened, newMade, early, openedTwice>>

Next ==
    \/ Make
    \/ \E i \in Ids : Close(i)
    \/ \E made \in BOOLEAN : Serve(made)
    \/ Receive
    \/ New
    \/ \E i \in Ids : Load(i)
    \/ \E i \in Ids : Unarchive(i)
    \/ CloseNew
    \/ \E i \in Ids : Pick(i)
    \/ Type

Spec == Init /\ [][Next]_vars

\* The server answers what is asked of it, and the window receives its states, sooner or later: under these, every
\* press is answered (PressAnswered).
FairSpec == Spec /\ WF_vars(\E made \in BOOLEAN : Serve(made)) /\ WF_vars(Receive)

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
    /\ gone \subseteq Ids /\ open \cap gone = {}
    /\ back \in 0 .. MaxId /\ dropBack \in 0 .. MaxId /\ fate \in {"none", "sent", "back"} /\ seenMax \in 0 .. MaxId

\* The tab shows one of its AI's sessions in the state it holds, whenever that state holds any it may show.
ShowsHeld == held \ archived # {} => shown \in held

\* No wait outlives the new session it waits for: once the window holds a session above the mark, none is awaited.
NoStaleWait == want # 0 => \A i \in held \ archived : i <= want

\* One create or load of the tab's is with the server at a time: a deferred page waits for no create or load but the
\* closed or left one's; a page awaits a new session or a loaded one, never both.
OneCreateOut == ~(asked /\ dropAsked) /\ (deferred => want = 0 /\ ~asked) /\ (want = 0 \/ back = 0)

\* A session the window archived is never the one the tab shows.
ShownNotArchived == shown \notin archived

\* Each archive is sent once.
ArchiveOnce == ~twice

\* The opening prompt: only on a new page; only to a session a Command-N wait ended with; once; before anything typed;
\* and it goes when the wait ends with the session.
OpeningOnPage == (due \/ typed) => (want # 0 \/ back # 0 \/ deferred)
OpeningOnlyNew == opened \subseteq newMade
OpeningOnce == ~openedTwice
OpeningFirst == ~early
OpeningSent == [][ev' = "receive" /\ due /\ newMade' # newMade => newMade' \ newMade \subseteq opened']_vars

\* With no other window making sessions: a session closed while it was being made is never shown...
NeverShowsClosed == shown \notin doomedAll
\* ... the window archives only such sessions ...
ArchivesItsOwn == archived \subseteq doomedAll
\* ... and archives it at the first state that holds it, unless the person asked for it again (ReloadsClosed).
ArchiveSent == [][ev' = "receive" /\ doomed # 0 /\ ~ReloadsClosed /\ doomed \in held' => doomed \in archived']_vars
\* ... and never archives the session the tab's page awaits back (else a load of it, sent behind the archive, is
\* answered by a state the window passes over, the session open and never shown).
LoadNotArchived == back # 0 => back \notin archived

\* A new session asked for in the tab is the one it shows as soon as the window holds it.
NewIsShown ==
    [][ev' = "receive" /\ Fresh(held' \ archived', want) # {} => shown' = Min(Fresh(held' \ archived', want))]_vars

\* No wait outlives the server's answer: a state that shows the create answered ends it, whether the session came, was
\* refused, or was closed before the window saw it (unless a deferred create goes in that step, which starts a new
\* wait).
WaitEnds == [][ev' = "receive" /\ answered /\ answered' => want' = 0]_vars

\* Nothing entered on a page is lost: a step that ends the page sends it to the session made, or gives it back to the
\* held bubble.
NoTypedLost == [][typed /\ ~typed' => fate' \in {"sent", "back"}]_vars

\* An archived session loaded in the tab (Command-L) is the one it shows as soon as the window holds it.
LoadShown == [][ev' = "receive" /\ back # 0 /\ ~deferred /\ back \in held' \ archived' => shown' = back]_vars

\* Every press is answered (with FairSpec): each wait the tab's page holds ends, Command-N's and a load's, and each
\* deferred create or load goes or is given up; a later press may end it sooner.
PressAnswered ==
    /\ \A i \in Ids : want = i ~> want # i
    /\ \A i \in Ids : back = i ~> back # i
    /\ deferred ~> ~deferred

\* A closed session the tab showed gives way to its neighbour in the list (Command-W: "selection moves to the
\* neighbour"), unless the new session asked for comes in the same state.
NeighbourShown ==
    [][ev' = "receive" /\ shown # 0 /\ shown \notin held' /\ held' \ archived' # {} /\
        Fresh(held' \ archived', want) = {} /\ ~(back # 0 /\ back \in held')
        => shown' = Neighbour(held' \ archived', shown)]_vars

\* The tab's choice stays: what it shows changes only by the person's pick, or at a state that no longer holds it, or
\* that holds the new session asked for, or that gives a tab with none its first.
ChoiceStays ==
    [][shown' # shown =>
        \/ ev' = "pick"
        \/ ev' = "receive" /\ (shown = 0 \/ shown \notin held' \/ Fresh(held' \ archived', want) # {} \/
                              (back # 0 /\ back \in held'))]_vars

=============================================================================
