----------------------------- MODULE AppBusPrune -----------------------------
(***************************************************************************)
(* Swap row 3.1, part 3: what the bus forgets (app/bus/prune.h).           *)
(*                                                                         *)
(* Two AIs, "a" and "b", each own half of Sess. Mail goes between them;    *)
(* closing a session archives it, and its waiting mail moves to the AI's   *)
(* continuing session while mail already taken stays. Each wake is a       *)
(* one-shot an AI sets for itself; a tick finds every set wake due (the     *)
(* walk moves the clock a full five minutes before each tick).             *)
(*                                                                         *)
(* A tick, as BusEngine::tick: a wake whose occurrence was given is swept;  *)
(* then the prune: a finished message (delivered) goes once its recipient  *)
(* session is archived and its sender session is too (or was none), and a  *)
(* fired mark goes once its wake is gone; then every wake without a mark   *)
(* fires. Waiting and taken mail are never pruned (NeverPruneUndelivered), *)
(* and a wake fires once (FiresOnce): its mark stays while it waits.       *)
(*                                                                         *)
(* Reversed witnesses: Mode "prunelive" also prunes the taken mail of an   *)
(* archived session; Mode "prunecurrent" also drops the mark a waiting     *)
(* wake holds, so it fires again.                                          *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Sess, MaxMsgs, Wakes, Mode

Modes == {"ok", "prunelive", "prunecurrent"}
ASSUME Mode \in Modes
ASSUME Sess = 1..Cardinality(Sess) /\ Cardinality(Sess) >= 4
ASSUME MaxMsgs \in Nat

Owner(s) == IF 2 * s <= Cardinality(Sess) THEN "a" ELSE "b"
Msgs == 1..MaxMsgs
Stages == {"unused", "queued", "pending", "delivered", "pruned"}
WakeStates == {"none", "set", "waiting", "pending", "given", "gone"}

VARIABLES
    arch,        \* [Sess -> BOOLEAN]: SessionEndpoint.archived
    msgCount,    \* 0..MaxMsgs
    msgTo,       \* [Msgs -> Sess \cup {0}]: to_session
    msgFrom,     \* [Msgs -> Sess \cup {0}]: from_session (0: nexus or a bridge)
    stage,       \* [Msgs -> Stages]: "pruned" once the store no longer holds it
    wake,        \* [Wakes -> WakeStates]: its occurrence's stage while the wake is stored
    mark,        \* [Wakes -> BOOLEAN]: its "<id>@<due>" is in fired_occurrences
    fires,       \* ghost [Wakes -> 0..2]: how many times it fired
    lastFired,   \* how many wakes the last step fired (BusEngine::tick's answer)
    prunedLive   \* ghost: a prune took mail that was not finished

vars == <<arch, msgCount, msgTo, msgFrom, stage, wake, mark, fires, lastFired, prunedLive>>

TypeOK ==
    /\ arch \in [Sess -> BOOLEAN]
    /\ msgCount \in 0..MaxMsgs
    /\ msgTo \in [Msgs -> Sess \cup {0}]
    /\ msgFrom \in [Msgs -> Sess \cup {0}]
    /\ stage \in [Msgs -> Stages]
    /\ wake \in [Wakes -> WakeStates]
    /\ mark \in [Wakes -> BOOLEAN]
    /\ fires \in [Wakes -> 0..2]
    /\ lastFired \in Nat
    /\ prunedLive \in BOOLEAN

Init ==
    /\ arch = [s \in Sess |-> FALSE]
    /\ msgCount = 0
    /\ msgTo = [m \in Msgs |-> 0]
    /\ msgFrom = [m \in Msgs |-> 0]
    /\ stage = [m \in Msgs |-> "unused"]
    /\ wake = [w \in Wakes |-> "none"]
    /\ mark = [w \in Wakes |-> FALSE]
    /\ fires = [w \in Wakes |-> 0]
    /\ lastFired = 0
    /\ prunedLive = FALSE

\* send: from a live session to the other AI's live continuing session.
Send(f, t) ==
    /\ msgCount < MaxMsgs
    /\ ~arch[f] /\ ~arch[t] /\ Owner(f) # Owner(t)
    /\ LET m == msgCount + 1
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = t]
          /\ msgFrom' = [msgFrom EXCEPT ![m] = f]
          /\ stage' = [stage EXCEPT ![m] = "queued"]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, wake, mark, fires, prunedLive>>

\* dispatch: a batch is taken (TakenPending) from live sessions; a wake's occurrence is taken with it.
Take(M, W) ==
    /\ M \cup W # {}
    /\ \A m \in M : m <= msgCount /\ stage[m] = "queued" /\ ~arch[msgTo[m]]
    /\ \A w \in W : wake[w] = "waiting"
    /\ stage' = [m \in Msgs |-> IF m \in M THEN "pending" ELSE stage[m]]
    /\ wake' = [w \in Wakes |-> IF w \in W THEN "pending" ELSE wake[w]]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, mark, fires, prunedLive>>

\* confirm_vendor_turn: the taken batch is delivered, whether or not its session was archived since.
Deliver(M, W) ==
    /\ M \cup W # {}
    /\ \A m \in M : m <= msgCount /\ stage[m] = "pending"
    /\ \A w \in W : wake[w] = "pending"
    /\ stage' = [m \in Msgs |-> IF m \in M THEN "delivered" ELSE stage[m]]
    /\ wake' = [w \in Wakes |-> IF w \in W THEN "given" ELSE wake[w]]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, mark, fires, prunedLive>>

\* archive_session: one way; queued mail moves to the AI's continuing session c, taken mail stays.
Archive(s, c) ==
    /\ ~arch[s] /\ ~arch[c] /\ c # s /\ Owner(c) = Owner(s)
    /\ arch' = [arch EXCEPT ![s] = TRUE]
    /\ msgTo' = [m \in Msgs |-> IF msgTo[m] = s /\ stage[m] = "queued" THEN c ELSE msgTo[m]]
    /\ lastFired' = 0
    /\ UNCHANGED <<msgCount, msgFrom, stage, wake, mark, fires, prunedLive>>

\* schedule: a one-shot wake an AI sets for itself.
Schedule(w) ==
    /\ wake[w] = "none"
    /\ wake' = [wake EXCEPT ![w] = "set"]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, mark, fires, prunedLive>>

Finished(m) == stage[m] = "delivered"
Prunable(m) == Finished(m) /\ msgTo[m] # 0 /\ arch[msgTo[m]] /\ (msgFrom[m] = 0 \/ arch[msgFrom[m]])
PrunedNow(m) ==
    \/ Prunable(m)
    \/ Mode = "prunelive" /\ stage[m] \in {"queued", "pending"} /\ msgTo[m] # 0 /\ arch[msgTo[m]]

\* tick: sweep given wakes, prune, then fire every set wake that holds no mark.
Tick ==
    LET swept == [w \in Wakes |-> IF wake[w] = "given" THEN "gone" ELSE wake[w]]
        kept  == [w \in Wakes |-> mark[w] /\ swept[w] # "gone" /\ Mode # "prunecurrent"]
        due   == {w \in Wakes : swept[w] \notin {"none", "gone"} /\ ~kept[w]}
    IN /\ stage' = [m \in Msgs |-> IF PrunedNow(m) THEN "pruned" ELSE stage[m]]
       /\ prunedLive' = (prunedLive \/ \E m \in Msgs : PrunedNow(m) /\ ~Finished(m))
       /\ wake' = [w \in Wakes |-> IF w \in due THEN "waiting" ELSE swept[w]]
       /\ mark' = [w \in Wakes |-> kept[w] \/ w \in due]
       /\ fires' = [w \in Wakes |-> IF w \in due THEN IF fires[w] < 2 THEN fires[w] + 1 ELSE 2 ELSE fires[w]]
       /\ lastFired' = Cardinality(due)
       /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom>>

\* A step that changes nothing the model holds (a dispatch that took nothing, a refused send): it fired nothing.
Idle ==
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, wake, mark, fires, prunedLive>>

Next ==
    \/ \E f, t \in Sess : Send(f, t)
    \/ \E M \in SUBSET Msgs, W \in SUBSET Wakes : Take(M, W) \/ Deliver(M, W)
    \/ \E s, c \in Sess : Archive(s, c)
    \/ \E w \in Wakes : Schedule(w)
    \/ Tick
    \/ Idle

Spec == Init /\ [][Next]_vars

NeverPruneUndelivered == ~prunedLive
FiresOnce == \A w \in Wakes : fires[w] <= 1
\* Nothing pruned comes back, and nothing still waiting is ever gone.
WaitingStays == \A m \in Msgs : (m <= msgCount) => stage[m] # "unused"

=============================================================================
