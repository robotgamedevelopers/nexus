------------------------------- MODULE Folds -------------------------------
\* A bus message's fold across windows (src/sync/folds.h, docs/ui-configuration.md "Bus messages"). The server holds
\* the person's choice for each message (over: none, collapsed "c" or expanded "e"), at most MaxFolds of them, the
\* lowest index going back to none past it (FoldTable's arithmetic). Each window sends its choices as numbered
\* actions in order; the server applies each window's in order and counts them (applied); a window hears the server's
\* folds with the number of its next action the server will apply (seen). A window shows its own choice while the
\* server has not applied it (pending), else the server's fold, else its choice made with no server (local), else
\* Default.
\*
\* NoStaleFlip: until the server's state says it applied a window's latest choice, that window shows the choice: a
\* state from before it never flips the message back. Converge: once the choosing ends, every window shows the same
\* fold for every message (the server's).
\*
\* Fault names a broken window, for the reversed witnesses: "drop-early" drops its pending choices at any state from the
\* server (not only once applied), "local-only" keeps a choice to itself and sends nothing.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Windows, Entries, Default, MaxChoices, MaxFolds, Fault

None == "none"
\* A choice: whether there is one, what it is, and its action's number (0: sent to no server).
Choice == [has : BOOLEAN, c : BOOLEAN, num : Nat]
NoChoice == [has |-> FALSE, c |-> FALSE, num |-> 0]
FoldOf(c) == IF c THEN "c" ELSE "e"

VARIABLES over, applied, sent, seen, pending, local, last, choices
vars == <<over, applied, sent, seen, pending, local, last, choices>>

TypeOK == /\ over \in [Entries -> {None, "c", "e"}]
          /\ applied \in [Windows -> Nat]
          /\ sent \in [Windows -> Seq(Entries \X BOOLEAN)]
          /\ seen \in [Windows -> [over : [Entries -> {None, "c", "e"}], next : Nat]]
          /\ pending \in [Windows -> [Entries -> Choice]]
          /\ local \in [Windows -> [Entries -> {None, "c", "e"}]]
          /\ last \in [Windows -> [Entries -> Choice]]
          /\ choices \in 0..MaxChoices

Init == /\ over = [e \in Entries |-> None]
        /\ applied = [w \in Windows |-> 0]
        /\ sent = [w \in Windows |-> <<>>]
        /\ seen = [w \in Windows |-> [over |-> [e \in Entries |-> None], next |-> 1]]
        /\ pending = [w \in Windows |-> [e \in Entries |-> NoChoice]]
        /\ local = [w \in Windows |-> [e \in Entries |-> None]]
        /\ last = [w \in Windows |-> [e \in Entries |-> NoChoice]]
        /\ choices = 0

\* What window w shows for message e (FoldView::collapsed).
Shown(w, e) == IF pending[w][e].has THEN pending[w][e].c
               ELSE IF seen[w].over[e] # None THEN seen[w].over[e] = "c"
               ELSE IF local[w][e] # None THEN local[w][e] = "c"
               ELSE Default

\* The person in window w chooses c for message e: the opposite of what it shows (a click, or the fold key).
Choose(w, e) ==
    LET c == ~Shown(w, e)
        num == Len(sent[w]) + 1 IN
    /\ choices < MaxChoices
    /\ choices' = choices + 1
    /\ IF Fault = "local-only"
       THEN /\ local' = [local EXCEPT ![w][e] = FoldOf(c)]
            /\ last' = [last EXCEPT ![w][e] = [has |-> TRUE, c |-> c, num |-> 0]]
            /\ UNCHANGED <<sent, pending>>
       ELSE /\ sent' = [sent EXCEPT ![w] = Append(@, <<e, c>>)]
            /\ pending' = [pending EXCEPT ![w][e] = [has |-> TRUE, c |-> c, num |-> num]]
            /\ last' = [last EXCEPT ![w][e] = [has |-> TRUE, c |-> c, num |-> num]]
            /\ UNCHANGED local
    /\ UNCHANGED <<over, applied, seen>>

\* The lowest index holding a fold.
Lowest(f) == CHOOSE e \in {x \in Entries : f[x] # None} : \A x \in Entries : f[x] # None => e <= x

\* The server applies window w's next action (Hub, FoldTable::set): past MaxFolds the lowest index goes.
Apply(w) ==
    /\ applied[w] < Len(sent[w])
    /\ LET act == sent[w][applied[w] + 1]
           set == [over EXCEPT ![act[1]] = FoldOf(act[2])] IN
       over' = IF Cardinality({x \in Entries : set[x] # None}) > MaxFolds
               THEN [set EXCEPT ![Lowest(set)] = None] ELSE set
    /\ applied' = [applied EXCEPT ![w] = @ + 1]
    /\ UNCHANGED <<sent, seen, pending, local, last, choices>>

\* Window w hears the server's state (FoldView::server).
Deliver(w) ==
    LET next == applied[w] + 1 IN
    /\ seen' = [seen EXCEPT ![w] = [over |-> over, next |-> next]]
    /\ pending' = [pending EXCEPT ![w] = [e \in Entries |->
           IF pending[w][e].has /\ (Fault = "drop-early" \/ pending[w][e].num < next) THEN NoChoice
           ELSE pending[w][e]]]
    /\ UNCHANGED <<over, applied, sent, local, last, choices>>

Next == \/ \E w \in Windows, e \in Entries : Choose(w, e)
        \/ \E w \in Windows : Apply(w) \/ Deliver(w)

Spec == /\ Init /\ [][Next]_vars
        /\ \A w \in Windows : WF_vars(Apply(w)) /\ WF_vars(Deliver(w))

\* Until the server's state says it applied window w's latest choice for e, w shows that choice.
NoStaleFlip == \A w \in Windows, e \in Entries :
    (last[w][e].has /\ last[w][e].num >= seen[w].next) => Shown(w, e) = last[w][e].c

FoldsBound == Cardinality({e \in Entries : over[e] # None}) <= MaxFolds

\* Once the choosing ends, every window shows every message as the others do.
Converge == <>[](\A w, v \in Windows, e \in Entries : Shown(w, e) = Shown(v, e))
=============================================================================
