------------------------- MODULE AppTranscriptItems -------------------------
(***************************************************************************)
(* The transcript's items (app/window/transcript_items.h; v1.0.80          *)
(* src/view.cpp itemsOf, cutItem, uncutItem, declareItems): entries arrive *)
(* at the end and are grouped into items as they come. When one comes      *)
(* between them, or before them all (a page of history), all are grouped   *)
(* again from the start (clear_for, then group), and a reply that was cut  *)
(* may get its pieces back, unless text goes on it now (take_back).        *)
(* The items in sight are declared each frame, a long reply                *)
(* among them cut into pieces first, and the next frame knows the ones the *)
(* last declared by their places. So every step that takes an item away or *)
(* puts pieces in moves the places held, and the properties say that no    *)
(* entry is lost or shown twice, that no two status bubbles stack, and     *)
(* that a place held still names the item it was taken for.                *)
(*                                                                         *)
(* An entry is its kind: "ai", "aic" (it goes on the AI's block before     *)
(* it), "long" (an AI's, laid out by pieces), "tool", "bus" or "switch".   *)
(* Hide mode leaves out tool lines and bus messages. Places count from 0,  *)
(* as the code's do.                                                       *)
(*                                                                         *)
(* Fault names a planted bug (none for the spec):                          *)
(*   stack    a switch after a switch stands beside it (NoStack)           *)
(*   noshift  pieces put in leave the places after them as they were       *)
(*            (HeldNames)                                                  *)
(*   nouncut  text joins the last piece of a cut reply (PiecesWhole)       *)
(*   notrim   an item taken away leaves its place held (HeldNames)         *)
(*   regive   a reply gets its pieces back though text joined it           *)
(*            (PiecesWhole)                                                *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS MaxEntries, Hide, Fault

VARIABLES log,        \* the entries, by kind
          items,      \* the items: first entry, how many it takes, which piece of how many (0: not cut yet), its gap
          held,       \* the places the last frame declared
          declared,   \* and this one
          names       \* the first entry of each item held or declared, as it was when declared

vars == <<log, items, held, declared, names>>

Kinds == {"ai", "aic", "long", "tool", "bus", "switch"}
AI(k) == k \in {"ai", "aic", "long"}
Shown(k) == ~(Hide /\ k \in {"tool", "bus"})
Kind(n) == log[n + 1]

Item(first, pieces, gap) == [first |-> first, count |-> 1, piece |-> 0, pieces |-> pieces, gap |-> gap]
Last(s) == s[Len(s)]
Front(s) == SubSeq(s, 1, Len(s) - 1)

Uncut(s) == LET n == IF Last(s).pieces > 1 THEN Len(s) - Last(s).piece ELSE Len(s)
            IN Append(SubSeq(s, 1, n - 1), [s[n] EXCEPT !.piece = 0, !.pieces = 1])

\* The places left once the items from `size` on were taken away.
Trim(places, size) == IF Fault = "notrim" THEN places ELSE {p \in places : p < size}

\* Entry `n` of `lg`, of kind `k`, grouped after the items `its`: the items, and how many of those before it stand.
Grouped(lg, its, k, n) ==
    LET K(m) == lg[m + 1]
        after == its # <<>> /\ AI(K(Last(its).first))
    IN CASE ~Shown(k) -> [items |-> its, kept |-> Len(its)]
         [] Shown(k) /\ k = "aic" /\ after ->
              LET joined == IF Fault = "nouncut" THEN its ELSE Uncut(its)
              IN [items |-> Append(Front(joined), [Last(joined) EXCEPT !.count = n + 1 - Last(joined).first]),
                  kept |-> Len(joined)]
         [] Shown(k) /\ k = "tool" /\ n > 0 /\ its # <<>> /\ K(n - 1) = "tool"
                 /\ Last(its).first + Last(its).count = n ->
              [items |-> Append(Front(its), [Last(its) EXCEPT !.count = @ + 1]), kept |-> Len(its)]
         [] OTHER ->
              LET run == /\ k = "switch" /\ its # <<>> /\ Last(its).count = 1 /\ K(Last(its).first) = "switch"
                         /\ Fault # "stack"
                  base == IF run THEN Front(its) ELSE its
              IN [items |-> Append(base, Item(n, IF k = "long" THEN 0 ELSE 1, IF AI(k) /\ after THEN "reply" ELSE "entry")),
                  kept |-> Len(base)]

\* The first `n` entries of `lg`, grouped from the start.
RECURSIVE GroupedAll(_, _)
GroupedAll(lg, n) == IF n = 0 THEN <<>> ELSE Grouped(lg, GroupedAll(lg, n - 1), lg[n], n - 1).items

Init == log = <<>> /\ items = <<>> /\ held = {} /\ declared = {} /\ names = [held |-> {}, declared |-> {}]

Arrive(k) ==
    /\ Len(log) < MaxEntries
    /\ log' = Append(log, k)
    /\ LET g == Grouped(log, items, k, Len(log))
       IN /\ items' = g.items
          /\ held' = Trim(held, g.kept)
          /\ declared' = Trim(declared, g.kept)
    /\ UNCHANGED names

\* /clear: another conversation.
Clear == log # <<>> /\ log' = <<>> /\ items' = <<>> /\ held' = {} /\ declared' = {} /\ names' = [held |-> {}, declared |-> {}]

UncutPlaces == {p \in 0..(Len(items) - 1) : items[p + 1].pieces = 0}

\* The items with those at `places` cut in two.
RECURSIVE Cut(_, _)
Cut(s, places) ==
    IF s = <<>> THEN <<>>
    ELSE LET p == Len(s) - 1
         IN IF p \in places
            THEN Cut(Front(s), places) \o <<[Last(s) EXCEPT !.pieces = 2],
                                            [Last(s) EXCEPT !.piece = 1, !.pieces = 2, !.gap = "paragraph"]>>
            ELSE Append(Cut(Front(s), places), Last(s))
Moved(p, places) == IF Fault = "noshift" THEN p ELSE p + Cardinality({c \in places : c < p})

\* An entry of kind `k` comes before entry `at`, and all are grouped again. `back`: the replies, by their new numbers, that
\* get their pieces back; one whose pieces were never laid out does not, and is cut again when it comes into sight.
Regroup(k, at, back) ==
    /\ Len(log) < MaxEntries /\ at \in 0..Len(log)
    /\ LET lg == SubSeq(log, 1, at) \o <<k>> \o SubSeq(log, at + 1, Len(log))
           fresh == GroupedAll(lg, Len(lg))
           cut == {IF items[i].first < at THEN items[i].first ELSE items[i].first + 1 :
                      i \in {j \in 1..Len(items) : items[j].pieces > 1}}
           whole == {fresh[i].first : i \in {j \in 1..Len(fresh) : fresh[j].pieces = 0 \/ Fault = "regive"}}
       IN /\ back \subseteq (cut \cap whole)
          /\ log' = lg
          /\ items' = Cut(fresh, {p \in 0..(Len(fresh) - 1) : fresh[p + 1].first \in back})
    /\ held' = {} /\ declared' = {} /\ names' = [held |-> {}, declared |-> {}]

\* The replies at `cuts`, cut in the other mode, are cut the same here (mirror): the places after them move.
Mirror(cuts) ==
    /\ cuts # {} /\ cuts \subseteq UncutPlaces
    /\ items' = Cut(items, cuts)
    /\ held' = {Moved(p, cuts) : p \in held}
    /\ declared' = {Moved(p, cuts) : p \in declared}
    /\ UNCHANGED <<log, names>>

\* A frame: what the last one declared is held, the long replies the view takes in are cut, and the items from `first` up
\* to `end` are declared. `next`: it is the frame after the one that declared last.
Look(cuts, first, end, next) ==
    /\ items # <<>> /\ cuts \subseteq UncutPlaces
    /\ items' = Cut(items, cuts)
    /\ first < end /\ end <= Len(items')
    /\ \A p \in first..(end - 1) : items'[p + 1].pieces # 0
    /\ LET was == IF next THEN declared ELSE {}
       IN /\ held' = {Moved(p, cuts) : p \in was}
          /\ declared' = first..(end - 1)
          /\ names' = [held |-> {items[p + 1].first : p \in {q \in was : q < Len(items)}},
                       declared |-> {items'[p + 1].first : p \in first..(end - 1)}]
    /\ UNCHANGED log

Next == \/ \E k \in Kinds : Arrive(k)
        \/ Clear
        \/ \E k \in Kinds, at \in 0..Len(log), back \in SUBSET (0..Len(log)) : Regroup(k, at, back)
        \/ \E cuts \in SUBSET UncutPlaces : Mirror(cuts)
        \/ \E cuts \in SUBSET UncutPlaces, first \in 0..(2 * Len(items)), end \in 1..(2 * Len(items)), next \in BOOLEAN :
              Look(cuts, first, end, next)

Spec == Init /\ [][Next]_vars

(* ---- the properties ---- *)

Takes(i) == items[i].first..(items[i].first + items[i].count - 1)
TypeOK == \A i \in 1..Len(items) : items[i].count >= 1 /\ Takes(i) \subseteq 0..(Len(log) - 1)

\* In order, and no entry in two items, but for the pieces of one.
Ordered == \A i \in 1..(Len(items) - 1) :
    \/ items[i].first + items[i].count <= items[i + 1].first
    \/ items[i].first = items[i + 1].first /\ items[i + 1].piece = items[i].piece + 1

\* Every entry that shows is in an item, but a switch that the next shown entry, another, stands for.
Covered == \A n \in 0..(Len(log) - 1) :
    Shown(Kind(n)) =>
        \/ \E i \in 1..Len(items) : n \in Takes(i)
        \/ /\ Kind(n) = "switch"
           /\ \E m \in (n + 1)..(Len(log) - 1) :
                Kind(m) = "switch" /\ \A x \in (n + 1)..(m - 1) : ~Shown(Kind(x))

NoStack == \A i \in 1..(Len(items) - 1) :
    ~(Kind(items[i].first) = "switch" /\ Kind(items[i + 1].first) = "switch")

\* A cut reply has all its pieces, each of its one entry.
PiecesWhole == \A i \in 1..Len(items) :
    items[i].pieces > 1 =>
        /\ items[i].count = 1
        /\ \A p \in 0..(items[i].pieces - 1) :
             LET j == i - items[i].piece + p
             IN j \in 1..Len(items) /\ items[j].first = items[i].first /\ items[j].piece = p

\* An AI's text after an AI's stands a paragraph's gap under it, in either mode, and nothing else does.
Gaps == \A i \in 1..Len(items) :
    items[i].piece = 0 =>
        (items[i].gap = "reply" <=> i > 1 /\ AI(Kind(items[i].first)) /\ AI(Kind(items[i - 1].first)))

HeldNames ==
    /\ held \cup declared \subseteq 0..(Len(items) - 1)
    /\ \A p \in held : items[p + 1].first \in names.held
    /\ \A p \in declared : items[p + 1].first \in names.declared
=============================================================================
