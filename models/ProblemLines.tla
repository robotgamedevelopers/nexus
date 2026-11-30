---------------------------- MODULE ProblemLines ----------------------------
(***************************************************************************)
(* The window's problem line, per tab: src/sync/problem_lines.h            *)
(* (followProblem, problemFor, dropProblems), as src/view.cpp follows the  *)
(* tab showing each round and src/frame_host.cpp writes an upload's        *)
(* failure for the tab it was sent from.                                   *)
(*                                                                         *)
(* Session isolation (roadmap session-isolation): an error belongs to the  *)
(* session of the tab it was written for. The line drawn is the showing    *)
(* tab's own; another tab's waits until its tab shows again; none is ever  *)
(* drawn on another tab, and none is lost while its tab stands.            *)
(*                                                                         *)
(* The person selects a tab (Select: the round's follow runs before the   *)
(* transcript is drawn); the showing tab's round writes or clears its      *)
(* line (Write: a refused prompt, a send that clears it); something outside *)
(* the round writes one for any tab (WriteFor: an upload that ended); a    *)
(* tab that does not show closes (Close: its problem goes with it); a      *)
(* closed tab may stand again only as a new tab, which the bounded Tabs    *)
(* stands for by never reopening one.                                      *)
(*                                                                         *)
(* State:                                                                  *)
(*   open     the tabs that stand                                          *)
(*   showing  the tab showing                                              *)
(*   line     the problem line drawn on it (view.problem); "" for none     *)
(*   ptab     the tab whose problem `line` is (ProblemLines::tab)          *)
(*   away     each other tab's problem (ProblemLines::away); "" for none   *)
(*   written  a ghost: the last problem written for each tab, "" cleared   *)
(*                                                                         *)
(* Properties:                                                             *)
(*   DrawnIsOwn     the line drawn is one written for the tab showing      *)
(*   NoneLost       every open tab's last problem is held: drawn if it     *)
(*                  shows, put away for it otherwise                       *)
(*   AwayOnlyOpen   nothing is held for a tab that does not stand, nor for *)
(*                  the tab showing                                        *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Tabs, Texts

None == ""
ASSUME None \notin Texts

VARIABLES open, showing, line, ptab, away, written

vars == <<open, showing, line, ptab, away, written>>

Text == Texts \cup {None}

TypeOK ==
    /\ open \subseteq Tabs
    /\ showing \in open
    /\ line \in Text
    /\ ptab \in Tabs
    /\ away \in [Tabs -> Text]
    /\ written \in [Tabs -> Text]

Init ==
    /\ open = Tabs
    /\ showing \in Tabs
    /\ line = None
    /\ ptab = showing
    /\ away = [t \in Tabs |-> None]
    /\ written = [t \in Tabs |-> None]

\* followProblem: the line of the tab that showed is put away under it, and the one put away for `t` taken back.
Follow(t) ==
    IF t = ptab THEN [line |-> line, ptab |-> ptab, away |-> away]
    ELSE [line |-> away[t],
          ptab |-> t,
          away |-> [away EXCEPT ![ptab] = line, ![t] = None]]

\* problemFor: written for the tab whose line shows, or put away for its tab.
For(t, x) ==
    IF t = ptab THEN [line |-> x, ptab |-> ptab, away |-> away]
    ELSE [line |-> line, ptab |-> ptab, away |-> [away EXCEPT ![t] = x]]

Take(r) == line' = r.line /\ ptab' = r.ptab /\ away' = r.away

SelectWith(F(_), t) ==
    /\ t \in open
    /\ showing' = t
    /\ Take(F(t))
    /\ UNCHANGED <<open, written>>
Select(t) == SelectWith(Follow, t)

\* The round of the tab showing writes its line, or clears it (None).
Write(x) ==
    /\ line' = x
    /\ written' = [written EXCEPT ![showing] = x]
    /\ UNCHANGED <<open, showing, ptab, away>>

WriteForWith(P(_, _), t, x) ==
    /\ t \in open
    /\ Take(P(t, x))
    /\ written' = [written EXCEPT ![t] = x]
    /\ UNCHANGED <<open, showing>>
WriteFor(t, x) == WriteForWith(For, t, x)

\* A tab that does not show closes; dropProblems takes its problem with it.
Close(t) ==
    /\ t \in open
    /\ t # showing
    /\ open' = open \ {t}
    /\ away' = [away EXCEPT ![t] = None]
    /\ written' = [written EXCEPT ![t] = None]
    /\ UNCHANGED <<showing, line, ptab>>

NextWith(S(_), W(_, _)) ==
    \/ \E t \in Tabs : S(t)
    \/ \E x \in Text : Write(x)
    \/ \E t \in Tabs, x \in Text : W(t, x)
    \/ \E t \in Tabs : Close(t)

Next == NextWith(Select, WriteFor)

Spec == Init /\ [][Next]_vars

\* Isolation: what the tab showing draws was written for that tab.
DrawnIsOwn == line # None => line = written[showing]
NoneLost ==
    /\ ptab = showing
    /\ line = written[showing]
    /\ \A t \in open \ {showing} : away[t] = written[t]
AwayOnlyOpen == \A t \in Tabs : away[t] # None => t \in open /\ t # ptab

=============================================================================
