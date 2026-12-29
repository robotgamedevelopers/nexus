------------------------- MODULE AppTerminalFrames -------------------------
(* How the server sends a window the terminals (app/terminals/terminal_link.cpp): one state at a time, each of one or more
   frames, never more than Credit of them (kFramesAhead) past those the window said it has taken; over new links, a
   server's end put in the place of another (Swap), and a window that says hello twice.

   One step is one tick of an end: it reads the first k messages that came, any k, and then says what is due. The version
   of the screens stands for what a state holds; a state of version v has Size(v) frames, 1 to Most. An end that has heard no hello
   answers whatever else it reads with a greeting, on which the window says hello.

   What it keeps: the frames on the way since the last hello are never more than Credit (Bounded); nothing an honest server
   sends makes the window give up (NeverMute); and the window comes to hold the newest version (Newest).

   srv.era is a history variable: it grows with each hello and each new end, and frames carry it. Bug names a reversed
   witness's fault: "hello_keeps" goes on with the old state after a hello, "stale_word" lets the window say to a new end
   what it took from the one before, "no_wait" starts the next state before the last is taken. *)
EXTENDS Integers, Sequences

CONSTANTS Credit, Most, Step, MaxVer, MaxLinks, MaxExtra, Bug

VARIABLES ver, srv, win, s2w, w2s, links, extra

vars == <<ver, srv, win, s2w, w2s, links, extra>>

Size(v) == 1 + ((Step * v) % Most)
Min(a, b) == IF a < b THEN a ELSE b
Max(a, b) == IF a > b THEN a ELSE b
From(q, i) == SubSeq(q, i, Len(q))

Fresh(era) == [heard |-> FALSE, going |-> FALSE, num |-> 0, sent |-> 0, taken |-> 0, v |-> 0, shown |-> -1,
               whole |-> TRUE, all |-> TRUE, era |-> era]

LinkUp(w) == [w EXCEPT !.due = TRUE, !.linked = FALSE, !.current = FALSE, !.broken = FALSE, !.mute = FALSE,
                       !.stage = 0, !.ack = 0, !.count = 0]

Init ==
    /\ ver = 0
    /\ srv = Fresh(0)
    /\ win = [due |-> TRUE, linked |-> FALSE, current |-> FALSE, broken |-> FALSE, mute |-> FALSE,
              stage |-> 0, ack |-> 0, count |-> 0, held |-> -1]
    /\ s2w = <<>> /\ w2s = <<>>
    /\ links = 0 /\ extra = 0

\* ---- The server's end: TerminalServerLink::tick ----

Heard(s, m) ==
    CASE m.t = "hello" -> [s EXCEPT !.heard = TRUE, !.whole = TRUE, !.going = (@ /\ Bug = "hello_keeps"),
                                    !.era = @ + 1]
      [] m.t = "took" ->
            IF ~s.heard \/ ~s.going \/ m.n # s.num THEN s
            ELSE LET taken == Min(Max(s.taken, m.count), s.sent) IN
                 [s EXCEPT !.taken = taken, !.going = ~(s.sent = Size(s.v) /\ taken = s.sent)]
      [] OTHER -> s

RECURSIVE HeardAll(_, _)
HeardAll(s, q) == IF q = <<>> THEN s ELSE HeardAll(Heard(s, Head(q)), Tail(q))

Started(s) ==
    LET over == ~s.going \/ (Bug = "no_wait" /\ s.sent = Size(s.v)) IN
    IF s.heard /\ over /\ (s.whole \/ s.shown # ver)
    THEN [s EXCEPT !.going = TRUE, !.num = @ + 1, !.sent = 0, !.taken = 0, !.v = ver, !.shown = ver,
                   !.all = s.whole, !.whole = FALSE]
    ELSE s

ServerTick(k) ==
    LET read == SubSeq(w2s, 1, k)
        s1 == HeardAll(srv, read)
        hello == \E i \in 1..k : read[i].t = "hello"
        s2 == Started(s1)
        n == IF s2.heard /\ s2.going THEN Max(0, Min(Size(s2.v), s2.taken + Credit) - s2.sent) ELSE 0
        frames == [i \in 1..n |-> [t |-> "frame", n |-> s2.num, first |-> s2.sent + i = 1,
                                   last |-> s2.sent + i = Size(s2.v), all |-> s2.all, v |-> s2.v, era |-> s2.era]]
        \* A second hello read in one tick takes back the first's welcome; the word of what was applied follows once.
        said == IF hello THEN <<[t |-> "welcome"], [t |-> "applied"]>>
                ELSE IF k > 0 /\ ~s1.heard THEN <<[t |-> "greeting"]>> ELSE <<>> IN
    /\ srv' = [s2 EXCEPT !.sent = @ + n]
    /\ s2w' = s2w \o said \o frames
    /\ w2s' = From(w2s, k + 1)
    /\ UNCHANGED <<ver, win, links, extra>>

\* ---- The window's end: TerminalWindowLink::tick ----

RECURSIVE Read(_, _)
Read(w, q) ==
    IF q = <<>> THEN w
    ELSE LET m == Head(q) IN
         CASE m.t = "greeting" -> Read([w EXCEPT !.linked = FALSE, !.due = TRUE], Tail(q))
           [] m.t = "welcome" ->
                Read([w EXCEPT !.linked = TRUE, !.current = FALSE, !.stage = 0,
                               !.ack = IF Bug = "stale_word" THEN @ ELSE 0,
                               !.count = IF Bug = "stale_word" THEN @ ELSE 0], Tail(q))
           [] m.t = "frame" /\ w.linked ->
                IF (m.first /\ ~m.all /\ ~w.current) \/ (~m.first /\ w.stage # m.n)
                THEN [LinkUp(w) EXCEPT !.broken = TRUE, !.mute = w.broken]    \* and what came after it is passed over
                ELSE LET w1 == [w EXCEPT !.stage = m.n, !.ack = m.n, !.count = IF m.first THEN 1 ELSE @ + 1] IN
                     Read(IF m.last THEN [w1 EXCEPT !.stage = 0, !.held = m.v, !.current = TRUE, !.broken = FALSE]
                          ELSE w1, Tail(q))
           [] OTHER -> Read(w, Tail(q))

WindowTick(k) ==
    LET w == IF win.mute THEN win ELSE Read(win, SubSeq(s2w, 1, k)) IN
    /\ s2w' = From(s2w, k + 1)
    /\ IF w.mute THEN win' = w /\ UNCHANGED w2s
       ELSE /\ win' = [w EXCEPT !.due = FALSE, !.ack = IF w.linked THEN 0 ELSE @]
            /\ w2s' = w2s \o (IF w.due THEN <<[t |-> "hello"]>> ELSE <<>>)
                          \o (IF w.linked /\ w.ack # 0 THEN <<[t |-> "took", n |-> w.ack, count |-> w.count]>> ELSE <<>>)
    /\ UNCHANGED <<ver, srv, links, extra>>

\* The window says anything else (a key typed) to an end that has not heard its hello.
Word ==
    /\ win.linked /\ ~srv.heard
    /\ LET answered == w2s = <<>> /\ \A i \in 1..Len(s2w) : s2w[i].t # "greeting" IN
       /\ (answered \/ extra < MaxExtra)
       /\ extra' = IF answered THEN extra ELSE extra + 1
    /\ w2s' = Append(w2s, [t |-> "word"])
    /\ UNCHANGED <<ver, srv, win, s2w, links>>

\* ---- Around them ----

Change == ver < MaxVer /\ ver' = ver + 1 /\ UNCHANGED <<srv, win, s2w, w2s, links, extra>>

\* A new link: both ends know, and what was on the old one is gone.
Relink ==
    /\ links < MaxLinks /\ links' = links + 1
    /\ srv' = Fresh(srv.era + 1) /\ win' = LinkUp(win)
    /\ s2w' = <<>> /\ w2s' = <<>>
    /\ UNCHANGED <<ver, extra>>

\* The server's end is another, and the window does not know; what the old one said still comes.
Swap ==
    /\ links < MaxLinks /\ links' = links + 1
    /\ win.linked
    /\ srv' = Fresh(srv.era + 1) /\ w2s' = <<>>
    /\ UNCHANGED <<ver, win, s2w, extra>>

Next ==
    \/ \E k \in 0..Len(w2s) : ServerTick(k)
    \/ \E k \in 0..Len(s2w) : WindowTick(k)
    \/ Word \/ Change \/ Relink \/ Swap

Spec == Init /\ [][Next]_vars /\ WF_vars(ServerTick(Len(w2s))) /\ WF_vars(WindowTick(Len(s2w))) /\ WF_vars(Word)

\* ---- Properties ----

TypeOK ==
    /\ srv.taken <= srv.sent /\ srv.sent <= Size(srv.v)
    /\ srv.sent <= srv.taken + Credit

RECURSIVE Frames(_)
Frames(q) == IF q = <<>> THEN 0
             ELSE (IF Head(q).t = "frame" THEN IF Head(q).era = srv.era THEN 1 ELSE 0 ELSE 0) + Frames(Tail(q))

Bounded == Frames(s2w) <= Credit

NeverMute == ~win.mute

Newest == <>[](win.held = ver)

\* The same without fairness, for the larger instance (TLC works out ENABLED of a whole tick for Newest at every state):
\* where nothing is on the way and neither end has anything to say, no state waits for ever and the newest is held.
Quiet ==
    /\ s2w = <<>> /\ w2s = <<>> /\ ~win.due /\ win.ack = 0 /\ srv.heard
    /\ IF srv.going THEN srv.sent = Min(Size(srv.v), srv.taken + Credit) ELSE srv.shown = ver /\ ~srv.whole
Settled == Quiet => (~srv.going /\ win.held = ver)
=============================================================================
