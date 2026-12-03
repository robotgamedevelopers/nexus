------------------------------ MODULE PeerTalk ------------------------------
(***************************************************************************)
(* Peer talk (docs/peer-talk.md): a turn another AI's message opens, and   *)
(* the AI's text and tool lines in it, are marked as peer talk, which the  *)
(* window folds in hide mode into one quiet line a click from whole. A     *)
(* turn the person opens is never marked; from the moment the person      *)
(* writes into a peer turn, nothing after is marked; a notice (an error,   *)
(* a stop) is never marked; nothing is lost from the window: every entry  *)
(* is drawn, or stands in a quiet line that draws it whole on a click.    *)
(*                                                                         *)
(* The server side is the supervisor (src/server/supervisor.h: prompt's   *)
(* peer, into's peer, peerWaiting_, peerTurn_, effect), the hub's bus      *)
(* entry (Hub::receiveBus, Responder::busPeer) and the store; the window   *)
(* side is itemsOf's fold (src/view.cpp) over the marks it is sent.       *)
(*                                                                         *)
(* Entries carry, beside what the code stores (k and peer), what the model *)
(* knows of them: the origin of the turn they belong to (or will open),    *)
(* and whether the person had written into that turn before them.          *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness (none for the spec):   *)
(*   keeps     a person's message into a peer turn leaves its mark on, so  *)
(*             the reply to the person is folded (JoinedIsPerson)          *)
(*   busmarks  another AI's message into the person's turn is marked, so   *)
(*             what the person's turn took in is folded (PersonTurnNever-  *)
(*             Peer)                                                       *)
(*   foldall   the window's fold swallows an entry that shows between two  *)
(*             runs, the person's own message among them (FoldKeepsShown)  *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxEntries,   \* entries in all
          Fault

VARIABLES waiting,      \* the origins of the prompts waiting for a turn, oldest first
          open,         \* the open turn's origin: "none", "person", "peer" or "system"
          marked,       \* the open turn is peer talk (Supervisor::peerTurn)
          joined,       \* the person has written into the open turn
          log           \* the stored transcript

vars == <<waiting, open, marked, joined, log>>

Origins == {"person", "peer", "system"}
Kinds == {"person", "bus", "goal", "ai", "tool", "notice"}

E(k, peer, origin, j) == [k |-> k, peer |-> peer, origin |-> origin, joined |-> j]

\* The window's hide mode hides tool lines and bus messages that are not peer talk; peer talk folds.
Hidden(e) == e.k \in {"tool", "bus"} /\ ~e.peer

Init == waiting = <<>> /\ open = "none" /\ marked = FALSE /\ joined = FALSE /\ log = <<>>

Room == Len(log) < MaxEntries

\* A turn opens on the oldest waiting prompt (Supervisor::writeNext): another AI's message makes it peer talk.
OpenNext(w) == IF w = <<>>
               THEN open' = "none" /\ marked' = FALSE /\ joined' = FALSE /\ waiting' = w
               ELSE open' = Head(w) /\ marked' = (Head(w) = "peer") /\ joined' = FALSE /\ waiting' = Tail(w)

\* A prompt is admitted (the person's, a goal's, another AI's over the bus): its entry, and it waits; with no turn open
\* the driver takes it at once.
Admit(o) == /\ Room
            /\ log' = Append(log, E(IF o = "person" THEN "person" ELSE IF o = "peer" THEN "bus" ELSE "goal",
                                    o = "peer", o, FALSE))
            /\ IF open = "none" THEN OpenNext(Append(waiting, o))
               ELSE waiting' = Append(waiting, o) /\ UNCHANGED <<open, marked, joined>>

\* The AI's text, or a tool line, of the open turn.
Out(k) == /\ Room /\ open # "none"
          /\ log' = Append(log, E(k, marked, open, joined))
          /\ UNCHANGED <<waiting, open, marked, joined>>

\* A notice in the turn: a stop, an error.
Notice == /\ Room /\ open # "none"
          /\ log' = Append(log, E("notice", FALSE, open, joined))
          /\ UNCHANGED <<waiting, open, marked, joined>>

\* The person writes into the open turn (a steer, a follow-up, the queue taken in): the turn is theirs from here.
SteerPerson == /\ Room /\ open # "none"
               /\ log' = Append(log, E("person", FALSE, open, TRUE))
               /\ joined' = TRUE
               /\ marked' = (Fault = "keeps" /\ marked)
               /\ UNCHANGED <<waiting, open>>

\* Another AI's message into the open turn: marked as the turn is, and the turn's mark is unchanged.
SteerPeer == /\ Room /\ open # "none"
             /\ log' = Append(log, E("bus", IF Fault = "busmarks" THEN TRUE ELSE marked, open, joined))
             /\ UNCHANGED <<waiting, open, marked, joined>>

\* The turn's done: the next waiting prompt opens the next.
Done == /\ open # "none"
        /\ OpenNext(waiting)
        /\ UNCHANGED log

Next == \/ \E o \in Origins : Admit(o)
        \/ Out("ai") \/ Out("tool") \/ Notice \/ SteerPerson \/ SteerPeer \/ Done

Spec == Init /\ [][Next]_vars

(* ---- the window's fold (src/view.cpp itemsOf), over the stored marks ---- *)

\* The window's items over entries 1..n: <<from, to, line>>, where a line is a run of peer talk joined by the next peer
\* talk with only hidden entries between, and every other shown entry is an item of its own. Hidden entries outside a
\* run are in no item; foldall joins runs across anything.
RECURSIVE Items(_)
Items(n) ==
    IF n = 0 THEN <<>>
    ELSE LET before == Items(n - 1)
             e == log[n]
             last == IF before = <<>> THEN <<0, 0, FALSE>> ELSE before[Len(before)]
             between(a) == \A j \in (a + 1)..(n - 1) : Hidden(log[j])
             grow == [before EXCEPT ![Len(before)] = <<last[1], n, TRUE>>]
         IN IF e.peer
            THEN IF before # <<>> /\ last[3] /\ between(last[2]) THEN grow ELSE Append(before, <<n, n, TRUE>>)
            ELSE IF Hidden(e) THEN before
            ELSE IF Fault = "foldall" /\ before # <<>> /\ last[3] THEN grow
            ELSE Append(before, <<n, n, FALSE>>)

Window == Items(Len(log))

(* ---- the properties ---- *)

TypeOK == /\ waiting \in Seq(Origins) /\ open \in Origins \cup {"none"} /\ marked \in BOOLEAN /\ joined \in BOOLEAN
          /\ \A i \in 1..Len(log) : log[i].k \in Kinds /\ log[i].peer \in BOOLEAN

\* The person's own message is never peer talk.
PersonNeverPeer == \A i \in 1..Len(log) : log[i].k = "person" => ~log[i].peer

\* Nothing of a turn the person (or a goal, a wake) opened is peer talk.
PersonTurnNeverPeer == \A i \in 1..Len(log) : log[i].origin # "peer" => ~log[i].peer

\* Nothing after the person wrote into a turn is peer talk.
JoinedIsPerson == \A i \in 1..Len(log) : log[i].joined => ~log[i].peer

\* A notice (a stop, an error) always shows.
Surfaces == \A i \in 1..Len(log) : log[i].k = "notice" => ~log[i].peer

\* And everything of a peer turn before the person wrote into it is folded: the person's view is their conversation.
PeerFolded == \A i \in 1..Len(log) :
    (log[i].origin = "peer" /\ ~log[i].joined /\ log[i].k \in {"ai", "tool", "bus"}) => log[i].peer

\* Nothing lost, nothing hidden without a way back: every entry the window would show with hide mode is in exactly one
\* item, a quiet line's span holds only peer talk and hidden entries (never the person's message or an entry that
\* shows), and every peer entry stands in a line, which draws it whole on a click.
Cardinality1(S) == \E x \in S : S = {x}
InItem(i) == {k \in 1..Len(Window) : Window[k][1] <= i /\ i <= Window[k][2]}
FoldKeepsShown == /\ \A i \in 1..Len(log) : ~Hidden(log[i]) => Cardinality1(InItem(i))
                  /\ \A k \in 1..Len(Window) : Window[k][3] =>
                        \A i \in Window[k][1]..Window[k][2] : log[i].peer \/ Hidden(log[i])

Safety == TypeOK /\ PersonNeverPeer /\ PersonTurnNeverPeer /\ JoinedIsPerson /\ Surfaces /\ PeerFolded /\ FoldKeepsShown
=============================================================================
