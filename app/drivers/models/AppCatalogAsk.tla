----------------------------- MODULE AppCatalogAsk -----------------------------
(* The models Codex offers, asked for page by page (app/drivers/                *)
(* model_catalog.cpp ask_catalog, catalog_answered). A driver that starts asks  *)
(* for the first page under an id of its own; each answer to the open question   *)
(* gives a page and the cursor of the next, asked for under a new id. Any other *)
(* answer is not taken: a doubled one, or a late one. An error ends the         *)
(* question, and so does a cursor asked for already: what was known stays. The  *)
(* catalog changes only when the last page is in, to all the pages of that      *)
(* driver. Each driver may be of a newer Codex, with a list of its own.         *)
EXTENDS Naturals, Sequences

CONSTANTS Pages, MaxDrivers,
          Fault    \* "none"; "anyid": any answer is taken for the open question's; "keep": a driver that starts keeps
                   \* the pages and cursors of the one before; "round": a cursor asked for already is asked for again

VARIABLES
    gen,        \* the drivers started
    up,
    round,      \* this driver's harness has a list that goes round
    open,       \* the id of the open question, 0 without one
    asks,       \* the questions asked so far: the last id
    seen,       \* the pages whose cursor this question has asked for
    rows,       \* the pages in so far
    inbox,      \* the questions the harness has not answered: a sequence of [id, page]
    told,       \* its last answer, which it may say again: a sequence of none or one
    wire,       \* what it wrote and nexus has not read: [id, page (0: an error)]
    erred,      \* this driver's question ended in an error
    known       \* the catalog kept: a sequence of <<driver, page>>

vars == <<gen, up, round, open, asks, seen, rows, inbox, told, wire, erred, known>>

All(g) == [p \in 1..Pages |-> <<g, p>>]
\* The page whose cursor an answer gives, 0 for none.
NextOf(p) == IF p < Pages THEN p + 1 ELSE IF round THEN 2 ELSE 0

Init == /\ gen = 0 /\ up = FALSE /\ round = FALSE /\ open = 0 /\ asks = 0 /\ seen = {} /\ rows = <<>>
        /\ inbox = <<>> /\ told = <<>> /\ wire = <<>> /\ erred = FALSE /\ known = <<>>

Start(r) ==
    /\ ~up /\ up' = TRUE /\ gen' = gen + 1 /\ round' = r /\ erred' = FALSE
    /\ asks' = asks + 1 /\ open' = asks + 1 /\ inbox' = <<[id |-> asks + 1, page |-> 1]>>
    /\ rows' = (IF Fault = "keep" THEN rows ELSE <<>>) /\ seen' = (IF Fault = "keep" THEN seen ELSE {})
    /\ told' = <<>> /\ wire' = <<>> /\ UNCHANGED known

\* The harness answers its oldest question: with the page, or with an error.
Answer(ok) ==
    /\ up /\ inbox # <<>>
    /\ LET a == [id |-> Head(inbox).id, page |-> IF ok THEN Head(inbox).page ELSE 0]
       IN /\ wire' = Append(wire, a) /\ told' = <<a>>
    /\ inbox' = Tail(inbox)
    /\ UNCHANGED <<gen, up, round, open, asks, seen, rows, erred, known>>

\* It says its last answer again.
Again == /\ up /\ told # <<>> /\ wire' = wire \o told /\ told' = <<>>
         /\ UNCHANGED <<gen, up, round, open, asks, seen, rows, inbox, erred, known>>

Read ==
    /\ up /\ wire # <<>> /\ wire' = Tail(wire)
    /\ LET m == Head(wire)
           mine == open # 0 /\ (m.id = open \/ Fault = "anyid")
           next == NextOf(m.page)
           asksOn == mine /\ m.page # 0 /\ next # 0 /\ (next \notin seen \/ Fault = "round")
           whole == mine /\ m.page # 0 /\ next = 0
       IN /\ erred' = (erred \/ (mine /\ m.page = 0))
          /\ known' = IF whole THEN Append(rows, <<gen, m.page>>) ELSE known
          /\ rows' = IF asksOn THEN Append(rows, <<gen, m.page>>) ELSE IF mine THEN <<>> ELSE rows
          /\ seen' = IF asksOn THEN seen \cup {next} ELSE IF mine THEN {} ELSE seen
          /\ asks' = IF asksOn THEN asks + 1 ELSE asks
          /\ open' = IF asksOn THEN asks + 1 ELSE IF mine THEN 0 ELSE open
          /\ inbox' = IF asksOn THEN Append(inbox, [id |-> asks + 1, page |-> next]) ELSE inbox
    /\ UNCHANGED <<gen, up, round, told>>

\* The driver goes away, whatever was on its way with it.
Die == /\ up /\ up' = FALSE /\ inbox' = <<>> /\ told' = <<>> /\ wire' = <<>>
       /\ UNCHANGED <<gen, round, open, asks, seen, rows, erred, known>>

Next == \/ (gen < MaxDrivers /\ \E r \in BOOLEAN : Start(r))
        \/ (\E ok \in BOOLEAN : Answer(ok)) \/ Again \/ Read \/ Die
Spec == Init /\ [][Next]_vars
\* For Fault "round", whose questions have no end.
Bounded == asks <= MaxDrivers * (Pages + 2)

TypeOK == /\ gen \in 0..MaxDrivers /\ open \in 0..asks /\ Len(inbox) <= 1 /\ Len(told) <= 1 /\ Len(rows) < Pages + 1
\* What is kept is one driver's whole list, in order: never a part, and never two lists mixed.
KnownWhole == known = <<>> \/ \E g \in 1..gen : known = All(g)
\* A driver whose harness answers all it is asked, and has a list that ends, has given its own list.
Learned == (up /\ open = 0 /\ ~erred /\ ~round) => known = All(gen)
\* No harness makes a driver ask without end: once a page, and once more to find the list goes round.
AsksEnd == asks <= gen * Pages
=============================================================================
