---------------------------- MODULE AppComposer ----------------------------
(***************************************************************************)
(* One session's prompt (app/window/composer.h, and SentPrompts there;      *)
(* driven by app/engine/prompt_keys.cpp): what the person wrote is in the   *)
(* draft, held above it, on its way to the server, or with the server, in   *)
(* one of them and never in two, until he clears it (docs/ui-spec/05,       *)
(* "Nothing lost").                                                         *)
(*                                                                         *)
(* A text is its number, 1, 2, ... in the order written.                    *)
(*   draft     the text being typed, 0 for none                             *)
(*   held      the texts held, in the bubble's order                        *)
(*   back      how many of the held texts, from the first, were sent and came  *)
(*             back                                                         *)
(*   order     every text, in the order it was last sent, those never sent   *)
(*             after all the others in the order written                    *)
(*   sent      the messages on their way, oldest first: their texts, and    *)
(*             whether the server took them ("taken"); each is a sending    *)
(*             bubble                                                       *)
(*   server    the texts the server took, in order                          *)
(*   applied   how many of the server's messages its state shows            *)
(*   shown     the same, of the state the window heard                      *)
(*   cleared   the texts the person cleared                                 *)
(*   bubbleless  the texts taken but not shown yet when a window started    *)
(*             again: it knows only of what was not answered                *)
(* A message with files is an upload first, the newest and one at a time:   *)
(* no command carries it until they land, and it can fail at any time,      *)
(* before the server has answered what was sent ahead of it.                *)
(* The server takes or refuses commands in order, once each. Reopen is a    *)
(* new window from what the old one kept: a handover, or the disk.          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS MaxText, Fault

VARIABLES n, draft, held, back, order, sent, server, applied, shown, cleared, bubbleless
vars == <<n, draft, held, back, order, sent, server, applied, shown, cleared, bubbleless>>

Range(s) == {s[i] : i \in DOMAIN s}
RECURSIVE Flat(_)
Flat(ss) == IF ss = <<>> THEN <<>> ELSE Head(ss) \o Flat(Tail(ss))
Texts(s) == [i \in DOMAIN s |-> s[i].texts]
Waiting(s) == SelectSeq(s, LAMBDA m : m.st = "sent")
Taken(s) == SelectSeq(s, LAMBDA m : m.st = "taken")
Uploads(s) == SelectSeq(s, LAMBDA m : m.st = "upload")
Place(t) == CHOOSE i \in DOMAIN order : order[i] = t
Drafted == IF draft = 0 THEN <<>> ELSE <<draft>>

TypeOK == /\ n \in 0..MaxText
          /\ draft \in 0..MaxText
          /\ held \in Seq(1..MaxText)
          /\ back \in 0..Len(held)
          /\ order \in Seq(1..MaxText) /\ Len(order) = n
          /\ \A i \in DOMAIN sent : /\ sent[i].texts \in Seq(1..MaxText) /\ sent[i].texts # <<>>
                                    /\ sent[i].st \in {"sent", "taken", "upload"}
          /\ server \in Seq(Seq(1..MaxText))
          /\ shown \in 0..Len(server) /\ applied \in 0..Len(server)
          /\ cleared \subseteq 1..MaxText
          /\ bubbleless \subseteq 1..MaxText

Init == /\ n = 0 /\ draft = 0 /\ held = <<>> /\ back = 0 /\ order = <<>> /\ sent = <<>> /\ server = <<>>
        /\ applied = 0 /\ shown = 0 /\ cleared = {} /\ bubbleless = {}

Type == /\ draft = 0 /\ n < MaxText
        /\ n' = n + 1 /\ draft' = n + 1 /\ order' = Append(order, n + 1)
        /\ UNCHANGED <<held, back, sent, server, applied, shown, cleared, bubbleless>>

\* Enter on text: it goes after what is held.
Hold == /\ draft # 0
        /\ held' = IF Fault = "hold-over" THEN <<draft>> ELSE Append(held, draft)
        /\ draft' = 0
        /\ UNCHANGED <<n, back, order, sent, server, applied, shown, cleared, bubbleless>>

\* A send: everything held and the draft last, as one message, out of the prompt on the press.
Press(st) ==
           /\ held \o Drafted # <<>> /\ Uploads(sent) = <<>>
           /\ sent' = Append(sent, [texts |-> held \o Drafted, st |-> st])
           /\ held' = IF Fault = "keep-held" THEN held ELSE <<>>
           /\ draft' = 0 /\ back' = 0
           /\ order' = SelectSeq(order, LAMBDA t : t \notin Range(held \o Drafted)) \o held \o Drafted
           /\ UNCHANGED <<n, server, applied, shown, cleared, bubbleless>>
Release == Press("sent")
Upload == Press("upload")

\* Its files are there: a command carries it.
Land == /\ Uploads(sent) # <<>>
        /\ sent' = [sent EXCEPT ![Len(sent)].st = "sent"]
        /\ UNCHANGED <<n, draft, held, back, order, server, applied, shown, cleared, bubbleless>>

First == CHOOSE i \in DOMAIN sent : sent[i].st = "sent" /\ \A j \in DOMAIN sent : sent[j].st = "sent" => i <= j
Without(s, i) == SubSeq(s, 1, i - 1) \o SubSeq(s, i + 1, Len(s))

\* The server takes the oldest, and the window hears that it did.
Take == /\ Waiting(sent) # <<>>
        /\ server' = Append(server, sent[First].texts)
        /\ sent' = IF Fault = "answer-ends" THEN Without(sent, First) ELSE [sent EXCEPT ![First].st = "taken"]
        /\ UNCHANGED <<n, draft, held, back, order, applied, shown, cleared, bubbleless>>

\* A message comes back: its texts are held again in the order they were pressed among those that came back, ahead of
\* what was held since.
Return(texts) ==
    LET at == IF Fault = "refused-first" THEN 0
              ELSE IF Fault = "returned-last" THEN back
              ELSE Cardinality({i \in 1..back : Place(held[i]) < Place(texts[1])})
    IN IF Fault = "drop-refused" THEN UNCHANGED <<held, back>>
       ELSE /\ held' = SubSeq(held, 1, at) \o texts \o SubSeq(held, at + 1, Len(held))
            /\ back' = back + Len(texts)
\* The server refuses the oldest.
Refuse == /\ Waiting(sent) # <<>>
          /\ Return(sent[First].texts)
          /\ sent' = Without(sent, First)
          /\ UNCHANGED <<n, draft, order, server, applied, shown, cleared, bubbleless>>
\* A file does not arrive.
Fail == /\ Uploads(sent) # <<>>
        /\ Return(sent[Len(sent)].texts)
        /\ sent' = Without(sent, Len(sent))
        /\ UNCHANGED <<n, draft, order, server, applied, shown, cleared, bubbleless>>

\* The server's state shows its next message, in the queue or the transcript; then the window hears a state.
Apply == /\ applied < Len(server) /\ applied' = applied + 1
         /\ UNCHANGED <<n, draft, held, back, order, sent, server, shown, cleared, bubbleless>>
Hear == /\ shown < applied
        /\ shown' = applied
        /\ sent' = SelectSeq(sent, LAMBDA m : ~(m.st = "taken" /\ \E i \in 1..applied : server[i] = m.texts))
        /\ UNCHANGED <<n, draft, held, back, order, server, applied, cleared, bubbleless>>

Clear == /\ held \o Drafted # <<>>
         /\ cleared' = cleared \cup Range(held \o Drafted)
         /\ held' = <<>> /\ draft' = 0 /\ back' = 0
         /\ UNCHANGED <<n, order, sent, server, applied, shown, bubbleless>>

Reopen == /\ sent' = IF Fault = "reopen-forgets" THEN <<>> ELSE Waiting(sent)
          /\ bubbleless' = bubbleless \cup Range(Flat(Texts(Taken(sent))))
          \* An upload was not sent: the next window has it held.
          /\ IF Uploads(sent) = <<>> THEN UNCHANGED <<held, back>> ELSE Return(sent[Len(sent)].texts)
          /\ UNCHANGED <<n, draft, order, server, applied, shown, cleared>>

Next == Type \/ Hold \/ Release \/ Upload \/ Land \/ Fail \/ Take \/ Refuse \/ Apply \/ Hear \/ Clear \/ Reopen
Spec == Init /\ [][Next]_vars

Times(t, s) == Cardinality({i \in DOMAIN s : s[i] = t})
Places(t) == Times(t, Drafted) + Times(t, held) + Times(t, Flat(Texts(Waiting(sent)))) +
             Times(t, Flat(Texts(Uploads(sent)))) + Times(t, Flat(server)) +
             (IF t \in cleared THEN 1 ELSE 0)

\* Every text written is in exactly one place: none is lost, and none is sent twice or sent and still held.
InOnePlace == \A t \in 1..n : Places(t) = 1
\* What is held is in the order it was sent, and what was never sent after that, in the order written.
HeldInOrder == \A i, j \in DOMAIN held : i < j => Place(held[i]) < Place(held[j])
\* What the server took and the window's state does not show yet is still a bubble: it never leaves the screen between.
NeverOffScreen == \A i \in (shown + 1)..Len(server) : \A t \in Range(server[i]) :
                     t \in bubbleless \/ t \in Range(Flat(Texts(Taken(sent))))
\* And once it is shown its bubble is gone: a message never stands twice.
NeverTwiceOnScreen == \A i \in 1..shown : \A t \in Range(server[i]) : t \notin Range(Flat(Texts(sent)))
=============================================================================
