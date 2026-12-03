------------------------------ MODULE PeerTalk ------------------------------
(***************************************************************************)
(* Peer talk (docs/peer-talk.md): a turn another AI's message opens, and   *)
(* the AI's text and tool lines in it, are marked as peer talk, which the  *)
(* window shows as nothing in hide mode: no line, no count, no space. A   *)
(* turn the person opens is never marked; from the moment the person      *)
(* writes into a peer turn, nothing after is marked; a notice (an error,   *)
(* a stop) is never marked; nothing else is lost from the window: every   *)
(* entry that is not peer talk and shows is drawn, in one item.           *)
(*                                                                         *)
(* The server side is the supervisor (src/server/supervisor.h: prompt's   *)
(* peer, into's peer, peerWaiting_, peerTurn_, effect), the hub's bus      *)
(* entry (Hub::receiveBus, Responder::busPeer) and the store; the window   *)
(* side is itemsOf's hiding (src/view.cpp) over the marks it is sent.     *)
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
(*   foldall   the window's hiding swallows the entry that shows right    *)
(*             after peer talk, the person's own message among them        *)
(*             (FoldKeepsShown)                                            *)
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

\* The window's hide mode hides tool lines and bus messages that are not peer talk; peer talk shows nothing.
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

(* ---- the window's hiding (src/view.cpp itemsOf), over the stored marks ---- *)

\* The window's items over entries 1..n in hide mode: the index of each entry that shows, one item each. Peer talk
\* shows nothing (Glenn, 2026-12-02: "i don't need or want to see 3 messages with stella"): no line, no count, no
\* space. (The AI's question that ends a peer turn, which the window does show, is text the model does not tell
\* apart; src/peer_talk.h decides it and window_functional_peer_talk drives it.) foldall hides the entry that comes
\* right after peer talk, the person's own message among them.
RECURSIVE Items(_)
Items(n) ==
    IF n = 0 THEN <<>>
    ELSE LET before == Items(n - 1)
             e == log[n]
         IN IF e.peer \/ Hidden(e) THEN before
            ELSE IF Fault = "foldall" /\ n > 1 /\ log[n - 1].peer THEN before
            ELSE Append(before, n)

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

\* And everything of a peer turn before the person wrote into it is hidden: the person's view is their conversation.
PeerFolded == \A i \in 1..Len(log) :
    (log[i].origin = "peer" /\ ~log[i].joined /\ log[i].k \in {"ai", "tool", "bus"}) => log[i].peer

\* Nothing lost, and peer talk takes no place: every entry that shows with hide mode (neither hidden by kind nor peer
\* talk) is exactly one item, and no item is peer talk (hide mode off, or peer_talk "show", draws it).
Cardinality1(S) == \E x \in S : S = {x}
InItem(i) == {k \in 1..Len(Window) : Window[k] = i}
FoldKeepsShown == /\ \A i \in 1..Len(log) : (~Hidden(log[i]) /\ ~log[i].peer) => Cardinality1(InItem(i))
                  /\ \A k \in 1..Len(Window) : ~log[Window[k]].peer

Safety == TypeOK /\ PersonNeverPeer /\ PersonTurnNeverPeer /\ JoinedIsPerson /\ Surfaces /\ PeerFolded /\ FoldKeepsShown
=============================================================================
