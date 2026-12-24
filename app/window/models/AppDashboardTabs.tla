-------------------------- MODULE AppDashboardTabs --------------------------
(***************************************************************************)
(* The dashboards' tabs of the window's strip as the server's list changes *)
(* (app/window/chrome.h TabStrip::reconcile_dashboard_tabs; v1.0.80's      *)
(* models/Window.tla, its board part). The dashboards stand first, then    *)
(* the AIs. A list with no dashboard in it leaves none, and a strip with   *)
(* no tab shows None. The person chooses tabs and moves dashboards among themselves;   *)
(* AIs come, and go or are closed (reconcile_roster_tabs, close_tab).      *)
(*                                                                         *)
(* A tab is its name. `active` is the tab that shows. `asked` is a ghost:  *)
(* the dashboards the last list asked for. `before` is another: the strip, *)
(* the active tab and `seen` before the last list. `seen` is the open tabs *)
(* that have shown, the one that shows now last.                           *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Boards, Ais, None, Bug

VARIABLES strip, active, seen, asked, before
vars == <<strip, active, seen, asked, before>>

Range(s) == {s[i] : i \in DOMAIN s}
Place(s, t) == CHOOSE i \in DOMAIN s : s[i] = t
IsBoard(t) == t \notin Ais
BoardsOf(s) == SelectSeq(s, IsBoard)
AisOf(s) == SelectSeq(s, LAMBDA t : t \in Ais)
Lists == UNION {{s \in [1..n -> Boards] : Cardinality(Range(s)) = n} : n \in 0..Cardinality(Boards)}

Min(a, b) == IF a < b THEN a ELSE b
Last(s) == s[Len(s)]
\* What shows once `a` went from `s` and `stay` is left of it.
After(s, a, stay) ==
    LET left == Cardinality({i \in 1..(Place(s, a) - 1) : s[i] \in Range(stay)})
        back == SelectSeq(seen, LAMBDA t : t \in Range(stay))
    IN IF Bug # "neighbour" /\ back # <<>> THEN Last(back) ELSE stay[Min(left + 1, Len(stay))]
\* `seen` once the strip is `s` and `a` shows.
Shown(h, s, a) == IF s = <<>> THEN <<>> ELSE Append(SelectSeq(h, LAMBDA t : t # a /\ t \in Range(s)), a)

\* The strip and the active tab once the list `l` is taken.
Taken(s, a, l) ==
    LET want == l
        kept == SelectSeq(BoardsOf(s), LAMBDA t : t \in Range(want))
        new == SelectSeq(want, LAMBDA t : t \notin Range(s))
        out == (IF Bug = "reorder" THEN SelectSeq(want, LAMBDA t : t \in Range(kept)) ELSE kept) \o new \o AisOf(s)
        \* those that stay, before the new ones come
        stay == kept \o AisOf(s)
    IN [strip |-> out,
        active |-> IF out = <<>> THEN None ELSE IF a \in Range(out) \/ Bug = "stale" THEN a
                   ELSE IF Bug = "first" \/ stay = <<>> THEN out[1]
                   ELSE After(s, a, stay)]

Init == /\ strip = <<>>
        /\ active = None
        /\ seen = <<>>
        /\ asked = <<>>
        /\ before = [strip |-> <<>>, active |-> None, seen |-> <<>>]

List(l) == LET t == Taken(strip, active, l)
           IN /\ strip' = t.strip
              /\ active' = t.active
              /\ seen' = Shown(seen, t.strip, t.active)
              /\ asked' = l
              /\ before' = [strip |-> strip, active |-> active, seen |-> seen]

Still == asked' = asked /\ seen' = Shown(seen, strip', active') /\ before' = [strip |-> strip', active |-> active', seen |-> seen']
Choose(t) == t \in Range(strip) /\ active' = t /\ UNCHANGED strip /\ Still
\* The dashboard at place i goes to place j, both among the dashboards.
Move(i, j) == /\ i \in 1..Len(BoardsOf(strip)) /\ j \in 1..Len(BoardsOf(strip))
              /\ LET rest == [k \in 1..(Len(strip) - 1) |-> IF k < i THEN strip[k] ELSE strip[k + 1]]
                 IN strip' = SubSeq(rest, 1, j - 1) \o <<strip[i]>> \o SubSeq(rest, j, Len(rest))
              /\ UNCHANGED active /\ Still
Leave(t) == /\ t \in Ais \cap Range(strip)
            /\ LET stay == SelectSeq(strip, LAMBDA u : u # t)
                   shows == IF stay = <<>> THEN None ELSE IF active = t THEN After(strip, t, stay) ELSE active
               IN strip' = stay /\ active' = shows /\ seen' = Shown(seen, stay, shows)
            /\ asked' = asked /\ before' = [strip |-> strip, active |-> active, seen |-> seen]
Arrive(t) == t \in Ais \ Range(strip) /\ strip' = Append(strip, t) /\ active' = (IF strip = <<>> THEN t ELSE active) /\ Still

Next == \/ \E l \in Lists : List(l)
        \/ \E t \in Range(strip) : Choose(t)
        \/ \E i, j \in 1..Cardinality(Boards) : Move(i, j)
        \/ \E t \in Ais : Arrive(t) \/ Leave(t)
Spec == Init /\ [][Next]_vars

OneOfEach == Cardinality(Range(strip)) = Len(strip)
ShowsOne == IF strip = <<>> THEN active = None ELSE active \in Range(strip)
SeenOpen == IF strip = <<>> THEN seen = <<>> ELSE Last(seen) = active /\ Range(seen) \subseteq Range(strip) /\ Cardinality(Range(seen)) = Len(seen)
AsAsked == Range(BoardsOf(strip)) = Range(asked)
BoardsFirst == strip = BoardsOf(strip) \o AisOf(strip)
\* Only the one that left, if any, is gone.
AisStay == /\ AisOf(strip) = SelectSeq(AisOf(before.strip), LAMBDA t : t \in Range(strip))
           /\ Cardinality(Range(AisOf(before.strip)) \ Range(strip)) <= (IF BoardsOf(strip) = BoardsOf(before.strip) THEN 1 ELSE 0)
\* The person's order of the dashboards that stay is kept, and what shows changes only when its tab goes: back to
\* the last that showed of those that stay; with none, to the one that stood after it, or the last before; to the first
\* of the list when no tab stayed.
Both(s, o) == SelectSeq(BoardsOf(s), LAMBDA t : t \in Range(o))
OrderKept == Both(strip, before.strip) = Both(before.strip, strip)
ChoiceKept == before.active \in Range(strip) => active = before.active
GoesBack == before.active \notin Range(strip) /\ before.strip # <<>> /\ strip # <<>> =>
    LET stay == SelectSeq(before.strip, LAMBDA t : t \in Range(strip))
        left == Cardinality({i \in 1..(Place(before.strip, before.active) - 1) : before.strip[i] \in Range(strip)})
        back == {i \in DOMAIN before.seen : before.seen[i] \in Range(strip)}
    IN IF back # {} THEN active = before.seen[CHOOSE i \in back : \A j \in back : j <= i]
       ELSE IF stay = <<>> THEN active = strip[1] ELSE active = stay[Min(left + 1, Len(stay))]
=============================================================================
