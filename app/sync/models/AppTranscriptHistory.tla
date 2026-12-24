------------------------ MODULE AppTranscriptHistory ------------------------
(* Port piece D1: a window is sent the newest entries of a transcript, and the older ones when it asks
   (app/sync/server_sync.cpp leave_out_older_entries and handle_history_request; app/sync/window_sync.cpp
   handle_history_page, below_history_unlocked and note_transcript_length_unlocked). v1.0.80 did it with a
   Tail and Hub::historyPage.

   The server's store has a transcript of positions 1..n, changed one transaction at a time: an entry
   appended, one rewritten (a redaction), or all of it made shorter (a conversation cleared, a turn rolled
   back). To the window go, in one order on one channel, each transaction, a snapshot (its Newest
   entries, and the position they start at), and pages. The window holds positions first..n. It drops a put
   below first. A transcript that becomes shorter than first - 1 leaves it holding none, so it starts just
   past the end and asks. A page is of the store at the moment it is made, so the server first sends every
   transaction up to that moment; the window takes a page only if it still starts where it did when it asked.
   A dropped link loses what was on it; the window comes back at its position and asks again.

   The link takes Room frames. A frame it refuses waits in the server's outbox (send_frame_unlocked), and while one
   waits the server sends no further transaction and reads no ask or hello (send_delta_range, pump_channel). An ask it
   has read while there are transactions left to send waits for them, and its page follows the last. So at most two
   frames wait, however far the window is behind: the last transaction and the page. wire is what the link holds and
   what waits, in order.

   The arithmetic is the code's: positions from 1, first in 1..n+1, a page of before-Page..before-1.
   Cap is 3, Newest and Page are 1.

   Invariants:
     Held     the window holds exactly the entries first..n of the store as it was at the window's
              position, and nothing before first
     Bounds   first is never past the entry after the last
     Paced    no more than two frames wait for the link
   Liveness:
     Whole    once the transcript and the link rest, a window that wants the history has all of it
   Reversed witnesses (witnesses/WAppTranscriptHistory*.cfg), each refused by the property named:
     pageahead   a page is made before the transactions it stands on are sent      Held
     keepbelow   the window keeps a put below its first                            Held
     shrinkstays first is left where it was when the transcript became shorter     Bounds
     stalepage   a page is taken wherever the window starts by then                Held
     lostask     a dropped link leaves the ask waiting for its answer              Whole
     unpaced     the transactions are all sent, whether or not the link takes them Paced
     askdropped  an ask read while transactions are left to send is forgotten      Whole *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Cap, Vals, Newest, Page, MaxTx, MaxDrops, MaxSnaps, Room, Bug

Pos == 1..Cap
None == "-"
Empty == [i \in Pos |-> None]

VARIABLES log,    \* the store: its state after each transaction, [n, e]
          sent,   \* the position the server has sent the window up to
          wire,   \* what is on the channel to the window, in order
          asks,   \* asks on the channel to the server, in order
          win,    \* [at, n, e, first, asked]: asked is the position asked before, 0 for none
          drops, snaps

vars == <<log, sent, wire, asks, win, drops, snaps>>

Store == log[Len(log)]
Min(a, b) == IF a < b THEN a ELSE b
Max(a, b) == IF a > b THEN a ELSE b

SnapFirst(s) == Max(1, s.n - Newest + 1)
Snap == [kind |-> "snap", at |-> Len(log), first |-> SnapFirst(Store), n |-> Store.n,
         e |-> [i \in Pos |-> IF i >= SnapFirst(Store) THEN Store.e[i] ELSE None]]
Delta(i) == [kind |-> "delta", at |-> i]
PageOf(before) ==
    LET top == Min(before, Store.n + 1)     \* a store shorter than asked gives nothing
        f == IF top < before THEN before ELSE Max(1, before - Page) IN
    [kind |-> "page", at |-> Len(log), before |-> before, first |-> f,
     e |-> [i \in Pos |-> IF i >= f /\ i < before THEN Store.e[i] ELSE None]]

Init ==
    /\ log = <<[n |-> 0, e |-> Empty]>>
    /\ sent = 1
    /\ wire = <<>>
    /\ asks = <<>>
    /\ win = [at |-> 1, n |-> 0, e |-> Empty, first |-> 1, asked |-> 0]
    /\ drops = 0
    /\ snaps = 0

Commit(s) ==
    /\ Len(log) <= MaxTx
    /\ log' = Append(log, s)
    /\ UNCHANGED <<sent, wire, asks, win, drops, snaps>>
AddLine(v) == Store.n < Cap /\ Commit([n |-> Store.n + 1, e |-> [Store.e EXCEPT ![Store.n + 1] = v]])
Edit(i, v) == i <= Store.n /\ Store.e[i] # v /\ Commit([n |-> Store.n, e |-> [Store.e EXCEPT ![i] = v]])
\* Cleared and begun again in one step: shorter, its first entry another.
Shorter(n, v) ==
    /\ n < Store.n
    /\ Commit([n |-> n, e |-> [i \in Pos |-> IF i > n THEN None ELSE IF i = 1 THEN v ELSE Store.e[i]]])

Waits == Len(wire) > Room    \* a frame waits in the outbox

Stream ==
    /\ sent < Len(log)
    /\ ~Waits \/ Bug = "unpaced"
    /\ wire' = Append(wire, Delta(sent + 1))
    /\ sent' = sent + 1
    /\ UNCHANGED <<log, asks, win, drops, snaps>>

\* The window is too far behind, or its view changed.
SendSnapshot ==
    /\ snaps < MaxSnaps
    /\ ~Waits
    /\ snaps' = snaps + 1
    /\ wire' = Append(wire, Snap)
    /\ sent' = Len(log)
    /\ UNCHANGED <<log, asks, win, drops>>

Ask ==
    /\ win.first > 1
    /\ win.asked = 0
    /\ asks' = Append(asks, win.first)
    /\ win' = [win EXCEPT !.asked = win.first]
    /\ UNCHANGED <<log, sent, wire, drops, snaps>>

\* The ask is at the head of what the server reads. Stream brings the window up to the store; the page goes behind the
\* last transaction, in the same step as it even if the link refused that one.
Answer ==
    /\ asks # <<>>
    /\ sent = Len(log) \/ Bug = "pageahead"
    /\ Len(wire) <= Room + 1
    /\ asks' = SubSeq(asks, 2, Len(asks))
    /\ wire' = Append(wire, PageOf(Head(asks)))
    /\ UNCHANGED <<log, sent, win, drops, snaps>>

ForgetAsk ==
    /\ Bug = "askdropped"
    /\ asks # <<>> /\ sent < Len(log) /\ Waits
    /\ asks' = SubSeq(asks, 2, Len(asks))
    /\ UNCHANGED <<log, sent, wire, win, drops, snaps>>

TakeDelta(m) ==
    LET s == log[m.at]
        was == log[m.at - 1]
        e == [i \in Pos |-> IF i >= win.first \/ s.e[i] = None THEN s.e[i]
                            ELSE IF Bug = "keepbelow" /\ s.e[i] # was.e[i] THEN s.e[i] ELSE win.e[i]]
        short == s.n + 1 < win.first /\ Bug # "shrinkstays" IN
    win' = [at |-> m.at, n |-> s.n, e |-> e,
            first |-> IF short THEN s.n + 1 ELSE win.first,
            asked |-> IF short THEN 0 ELSE win.asked]

TakePage(m) ==
    LET mine == win.first = m.before /\ (m.at = win.at \/ Bug = "pageahead")
        cleared == IF win.asked = m.before THEN 0 ELSE win.asked IN
    IF mine \/ Bug = "stalepage"
    THEN win' = [win EXCEPT !.asked = cleared,
                            !.first = IF m.first = m.before THEN 1 ELSE m.first,
                            !.e = [i \in Pos |-> IF i >= m.first /\ i < m.before THEN m.e[i] ELSE win.e[i]]]
    ELSE win' = [win EXCEPT !.asked = cleared]

Take ==
    /\ wire # <<>>
    /\ LET m == Head(wire) IN
       CASE m.kind = "delta" -> TakeDelta(m)
         [] m.kind = "page" -> TakePage(m)
         [] m.kind = "snap" -> win' = [at |-> m.at, n |-> m.n, e |-> m.e, first |-> m.first, asked |-> win.asked]
    /\ wire' = SubSeq(wire, 2, Len(wire))
    /\ UNCHANGED <<log, sent, asks, drops, snaps>>

\* The link drops and comes back: the hello says the window's position, and the stream goes on from there.
Drop ==
    /\ drops < MaxDrops
    /\ drops' = drops + 1
    /\ wire' = <<>>
    /\ asks' = <<>>
    /\ sent' = win.at
    /\ win' = IF Bug = "lostask" THEN win ELSE [win EXCEPT !.asked = 0]
    /\ UNCHANGED <<log, snaps>>

Next ==
    \/ \E v \in Vals : AddLine(v)
    \/ \E i \in Pos, v \in Vals : Edit(i, v)
    \/ \E n \in 0..Cap, v \in Vals : Shorter(n, v)
    \/ Stream \/ SendSnapshot \/ Ask \/ Answer \/ ForgetAsk \/ Take \/ Drop
    \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars
Fair == Spec /\ WF_vars(Stream) /\ WF_vars(Ask) /\ WF_vars(Answer) /\ WF_vars(Take)

Held ==
    LET s == log[win.at] IN
    /\ win.n = s.n
    /\ \A i \in Pos : win.e[i] = IF i >= win.first THEN s.e[i] ELSE None
Bounds == win.first >= 1 /\ win.first <= win.n + 1
Paced == Len(wire) <= Room + 2

Whole == <>[](win.first = 1 /\ win.e = Store.e)
=============================================================================
