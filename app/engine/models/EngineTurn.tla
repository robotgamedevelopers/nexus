----------------------------- MODULE EngineTurn -----------------------------
EXTENDS Integers, Sequences, FiniteSets
CONSTANTS Bound, Fault

\* One live driver. Each input ends in tick_bus. A peer on duty can steer,
\* while an available seat takes mail only between turns. At most one deferred
\* message here so dispatch never batches. Bound limits exploration only.
\* Not here: a person's prompt during an open turn, neither the steer that takes a peer's turn over nor one queued
\* behind it. The person prompts between turns only, so this model says nothing of a turn changing its owner.
VARIABLES active, owners, replies, waiting, delivered, steers
vars == <<active, owners, replies, waiting, delivered, steers>>
Init == /\ active = 0 /\ owners = <<>> /\ replies = <<>>
        /\ waiting = FALSE /\ delivered = <<>> /\ steers = <<>>

Start(who) ==
    /\ active' = Len(owners) + 1
    /\ owners' = Append(owners, who)

Person ==
    /\ active = 0 /\ Start("person")
    /\ UNCHANGED <<replies, waiting, delivered, steers>>

Mail ==
    /\ ~waiting
    /\ UNCHANGED <<replies, waiting>>
    /\ IF active = 0 THEN
          /\ Start("peer")
          /\ UNCHANGED steers
       ELSE
          /\ UNCHANGED <<active, owners>>
          /\ steers' = IF Fault = "drop" THEN steers ELSE Append(steers, active)
    /\ delivered' = Append(delivered, active')

Defer ==
    /\ active # 0 /\ ~waiting
    /\ waiting' = TRUE
    /\ UNCHANGED <<active, owners, replies, delivered, steers>>

Finish ==
    /\ active # 0
    /\ replies' = Append(replies, owners[active])
    /\ waiting' = FALSE
    /\ UNCHANGED steers
    /\ IF waiting THEN
          /\ Start("peer")
          /\ delivered' = Append(delivered, IF Fault = "stale" THEN active ELSE active')
       ELSE
          /\ active' = 0
          /\ UNCHANGED <<owners, delivered>>

Step(op) ==
    CASE op = "person" -> Person
      [] op = "mail" -> Mail
      [] op = "defer" -> Defer
      [] op = "done" -> Finish
      [] op = "tick" -> UNCHANGED vars
      [] OTHER -> FALSE

Next == /\ \E op \in {"person","mail","defer","done","tick"} : Step(op)
        /\ Len(owners') <= Bound /\ Len(delivered') <= Bound
Spec == Init /\ [][Next]_vars

OneTurn == /\ active = IF Len(owners) = Len(replies) THEN 0 ELSE Len(replies) + 1
           /\ active # 0 => active = Len(owners)
           /\ waiting => active # 0
           /\ replies = SubSeq(owners, 1, Len(replies))
\* Every peer message opens exactly one peer turn or reaches one live turn as a steer.
Accounted == Len(delivered) = Len(steers) +
                 Cardinality({i \in DOMAIN owners : owners[i] = "peer"})
RightTurn == \A i \in DOMAIN owners : owners[i] = "peer" =>
                 \E j \in DOMAIN delivered : delivered[j] = i
=============================================================================
