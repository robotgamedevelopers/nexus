----------------------------- MODULE AppBusPrune -----------------------------
(***************************************************************************)
(* Swap row 3.1, part 3: what the bus forgets (app/bus/prune.h).           *)
(*                                                                         *)
(* Two AIs, "a" and "b", each own half of Sess. Mail goes between them,    *)
(* from a session or from none (nexus, a bridge: sender 0); closing a      *)
(* session archives it, and its waiting mail moves to the AI's continuing  *)
(* session while mail already taken stays. Mail the closed session's       *)
(* driver may or may not have had is unknown: it is never given again, and *)
(* moves too until an AI has been told of it, for nothing tells a closed   *)
(* session (told). Each wake in Wakes is a                                 *)
(* one-shot an AI sets for itself; each timer in Timers repeats every      *)
(* tick. A tick finds every set wake and every timer due (the walk moves   *)
(* the clock one period before each tick).                                 *)
(*                                                                         *)
(* A tick, as BusEngine::tick: a one-shot whose occurrence was given is    *)
(* swept; then the prune: a finished message (delivered) goes once its     *)
(* recipient session is archived and its sender session is too (or was    *)
(* none), and a fired mark goes unless it is the occurrence its wake now   *)
(* waits on; then every set wake without a mark fires, and every timer     *)
(* fires its current occurrence unless one of its occurrences still waits  *)
(* or that occurrence is marked, and moves on to its next occurrence.      *)
(*                                                                         *)
(* A wake's record may be set aside (one this build cannot read, moved to  *)
(* bus.quarantine) and come back with a build that can read it. Set aside, *)
(* it is not swept and does not fire; its occurrence already with a turn   *)
(* goes on; and its mark stays, or it would fire again when it came back.  *)
(* One-shots only: a timer's marks are kept by the same rule in the code.  *)
(*                                                                         *)
(* Checks: waiting and taken mail is never pruned (NeverPruneUndelivered); *)
(* only mail whose both ends are closed is gone (PrunedOnlyClosed); a      *)
(* one-shot fires once (FiresOnce); no timer occurrence is given twice     *)
(* (OccurrenceGivenOnce); mail whose reader cannot say it had it, and of   *)
(* which no AI was told yet, is at an open session (UnknownIsTold).        *)
(*                                                                         *)
(* Reversed witnesses: Mode "strandunknown" leaves unknown mail with the   *)
(* session that closes (UnknownIsTold); Mode "prunelive" also prunes the taken mail of an   *)
(* archived session (NeverPruneUndelivered, PrunedOnlyClosed); Mode        *)
(* "prunecurrent" also drops the mark a waiting wake holds, so it fires    *)
(* again (FiresOnce); Mode "pruneaside" drops the mark of a wake set       *)
(* aside, which fires again when it comes back (FiresOnce); Mode "backward" sends a timer back to its given      *)
(* occurrence, whose mark the prune already dropped, so that occurrence is *)
(* given again (OccurrenceGivenOnce): the prune is safe only because a     *)
(* timer's due time never moves backward.                                  *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Sess, MaxMsgs, Wakes, Timers, MaxTicks, Mode

Modes == {"ok", "prunelive", "prunecurrent", "pruneaside", "backward", "strandunknown"}
ASSUME Mode \in Modes
ASSUME Sess = 1..Cardinality(Sess) /\ Cardinality(Sess) >= 4
ASSUME MaxMsgs \in Nat /\ MaxTicks \in Nat

Owner(s) == IF 2 * s <= Cardinality(Sess) THEN "a" ELSE "b"
Msgs == 1..MaxMsgs
Occ == 1..(MaxTicks + 1)
Stages == {"unused", "queued", "pending", "delivered", "unknown", "pruned"}
WakeStates == {"none", "set", "waiting", "pending", "given", "gone"}
OutStates == {"none", "waiting", "pending"}

VARIABLES
    arch,        \* [Sess -> BOOLEAN]: SessionEndpoint.archived
    msgCount,    \* 0..MaxMsgs
    msgTo,       \* [Msgs -> Sess \cup {0}]: to_session
    msgFrom,     \* [Msgs -> Sess \cup {0}]: from_session (0: nexus or a bridge)
    stage,       \* [Msgs -> Stages]: "pruned" once the store no longer holds it
    told,        \* SUBSET Msgs: unknown, and an AI was told so (unknown_told_to_ai)
    wake,        \* [Wakes -> WakeStates]: its occurrence's stage while the wake is stored
    mark,        \* [Wakes -> BOOLEAN]: its "<id>@<due>" is in fired_occurrences
    fires,       \* ghost [Wakes -> 0..2]: how many times it fired
    aside,       \* SUBSET Wakes: its record is in bus.quarantine
    tset,        \* [Timers -> BOOLEAN]: the repeating timer is stored
    tdue,        \* [Timers -> Occ]: the occurrence it waits on (1 is its first due time)
    tout,        \* [Timers -> OutStates]: the stage of its last occurrence, while that still waits
    toutIdx,     \* [Timers -> 0..] : which occurrence that is (0: none yet)
    tmark,       \* [Timers -> SUBSET Occ]: its occurrences in fired_occurrences
    tgiven,      \* ghost [Timers -> SUBSET Occ]: its occurrences given to a turn
    givenTwice,  \* ghost: some timer occurrence was given to a turn twice
    ticks,       \* ghost: ticks so far (bounds the timers' occurrences)
    lastFired,   \* how many occurrences the last step fired (BusEngine::tick's answer)
    prunedLive,  \* ghost: a prune took mail that was not finished
    prunedOpen   \* ghost: a prune took mail with an end open

vars == <<arch, msgCount, msgTo, msgFrom, stage, told, wake, mark, fires, aside, tset, tdue, tout, toutIdx, tmark, tgiven,
          givenTwice, ticks, lastFired, prunedLive, prunedOpen>>
timerVars == <<tset, tdue, tout, toutIdx, tmark, tgiven, givenTwice>>

TypeOK ==
    /\ arch \in [Sess -> BOOLEAN]
    /\ msgCount \in 0..MaxMsgs
    /\ msgTo \in [Msgs -> Sess \cup {0}]
    /\ msgFrom \in [Msgs -> Sess \cup {0}]
    /\ stage \in [Msgs -> Stages]
    /\ told \subseteq Msgs /\ \A m \in told : stage[m] = "unknown"
    /\ wake \in [Wakes -> WakeStates]
    /\ mark \in [Wakes -> BOOLEAN]
    /\ fires \in [Wakes -> 0..2]
    /\ aside \subseteq Wakes
    /\ tset \in [Timers -> BOOLEAN]
    /\ tdue \in [Timers -> Occ]
    /\ tout \in [Timers -> OutStates]
    /\ toutIdx \in [Timers -> 0..(MaxTicks + 1)]
    /\ \A t \in Timers : tmark[t] \subseteq Occ /\ tgiven[t] \subseteq Occ
    /\ givenTwice \in BOOLEAN
    /\ ticks \in 0..MaxTicks
    /\ lastFired \in Nat
    /\ prunedLive \in BOOLEAN
    /\ prunedOpen \in BOOLEAN

Init ==
    /\ arch = [s \in Sess |-> FALSE]
    /\ msgCount = 0
    /\ msgTo = [m \in Msgs |-> 0]
    /\ msgFrom = [m \in Msgs |-> 0]
    /\ stage = [m \in Msgs |-> "unused"]
    /\ told = {}
    /\ wake = [w \in Wakes |-> "none"]
    /\ mark = [w \in Wakes |-> FALSE]
    /\ fires = [w \in Wakes |-> 0]
    /\ aside = {}
    /\ tset = [t \in Timers |-> FALSE]
    /\ tdue = [t \in Timers |-> 1]
    /\ tout = [t \in Timers |-> "none"]
    /\ toutIdx = [t \in Timers |-> 0]
    /\ tmark = [t \in Timers |-> {}]
    /\ tgiven = [t \in Timers |-> {}]
    /\ givenTwice = FALSE
    /\ ticks = 0
    /\ lastFired = 0
    /\ prunedLive = FALSE
    /\ prunedOpen = FALSE

\* send: from a live session (f) or from none (f = 0: nexus, a bridge) to the other AI's live continuing session.
Send(f, t) ==
    /\ msgCount < MaxMsgs
    /\ ~arch[t]
    \* (IF, not \/: TLC explores both sides of a disjunction in an action, and arch[0] is not defined.)
    /\ IF f = 0 THEN TRUE ELSE ~arch[f] /\ Owner(f) # Owner(t)
    /\ LET m == msgCount + 1
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = t]
          /\ msgFrom' = [msgFrom EXCEPT ![m] = f]
          /\ stage' = [stage EXCEPT ![m] = "queued"]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, told, wake, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars

\* dispatch: a batch is taken (TakenPending) from live sessions; occurrences of wakes and timers with it. Before it, or
\* beside it, those sessions are told of the unknown mail T (tell_unknowns, dispatch_session).
Take(M, W, R, T) ==
    /\ M \cup W \cup T # {} \/ R # {}
    /\ \A m \in T : stage[m] = "unknown" /\ m \notin told /\ ~arch[msgTo[m]]
    /\ told' = told \cup T
    /\ \A m \in M : m <= msgCount /\ stage[m] = "queued" /\ ~arch[msgTo[m]]
    /\ \A w \in W : wake[w] = "waiting"
    /\ \A t \in R : tout[t] = "waiting"
    /\ stage' = [m \in Msgs |-> IF m \in M THEN "pending" ELSE stage[m]]
    /\ wake' = [w \in Wakes |-> IF w \in W THEN "pending" ELSE wake[w]]
    /\ tout' = [t \in Timers |-> IF t \in R THEN "pending" ELSE tout[t]]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED <<tset, tdue, toutIdx, tmark, tgiven, givenTwice>>

\* confirm_vendor_turn: the taken batch is delivered, whether or not its session was archived since.
Deliver(M, W, R) ==
    /\ M \cup W # {} \/ R # {}
    /\ \A m \in M : m <= msgCount /\ stage[m] = "pending"
    /\ \A w \in W : wake[w] = "pending"
    /\ \A t \in R : tout[t] = "pending"
    /\ stage' = [m \in Msgs |-> IF m \in M THEN "delivered" ELSE stage[m]]
    /\ wake' = [w \in Wakes |-> IF w \in W THEN "given" ELSE wake[w]]
    /\ tout' = [t \in Timers |-> IF t \in R THEN "none" ELSE tout[t]]
    /\ tgiven' = [t \in Timers |-> IF t \in R THEN tgiven[t] \cup {toutIdx[t]} ELSE tgiven[t]]
    /\ givenTwice' = (givenTwice \/ \E t \in R : toutIdx[t] \in tgiven[t])
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, told, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED <<tset, tdue, toutIdx, tmark>>

\* archive_session: queued mail moves to the AI's continuing session c, taken mail stays; of the taken, U is what its
\* driver may have had, unknown from now on. Unknown mail of which no AI was told moves too.
Archive(s, c, U) ==
    /\ \A m \in U : stage[m] = "pending" /\ msgTo[m] = s
    /\ ~arch[s] /\ ~arch[c] /\ c # s /\ Owner(c) = Owner(s)
    /\ arch' = [arch EXCEPT ![s] = TRUE]
    /\ stage' = [m \in Msgs |-> IF m \in U THEN "unknown" ELSE stage[m]]
    /\ msgTo' = [m \in Msgs |->
                    IF msgTo[m] = s /\ (stage[m] = "queued" \/ (stage'[m] = "unknown" /\ m \notin told /\ Mode # "strandunknown"))
                    THEN c ELSE msgTo[m]]
    /\ lastFired' = 0
    /\ UNCHANGED <<msgCount, msgFrom, told, wake, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars

\* restore_session, the person's load: open again under its own id; what the prune took stays gone.
Restore(s) ==
    /\ arch[s]
    /\ arch' = [arch EXCEPT ![s] = FALSE]
    /\ lastFired' = 0
    /\ UNCHANGED <<msgCount, msgTo, msgFrom, stage, told, wake, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars

\* schedule: a one-shot an AI sets for itself.
Schedule(w) ==
    /\ wake[w] = "none"
    /\ wake' = [wake EXCEPT ![w] = "set"]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, told, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars

\* schedule with every: a timer an AI sets for itself, first due one period ahead.
ScheduleTimer(t) ==
    /\ ~tset[t]
    /\ tset' = [tset EXCEPT ![t] = TRUE]
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, told, wake, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED <<tdue, tout, toutIdx, tmark, tgiven, givenTwice>>

\* The wake's record becomes one this build cannot read, and a commit moves it to bus.quarantine; and a build that
\* can read it brings it back (AppBus.tla SetAside and Revive, for messages).
SetAsideWake(w) ==
    /\ w \notin aside /\ wake[w] \notin {"none", "gone"}
    /\ aside' = aside \cup {w}
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, told, wake, mark, fires, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars
ReviveWake(w) ==
    /\ w \in aside
    /\ aside' = aside \ {w}
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, told, wake, mark, fires, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars

Finished(m) == stage[m] = "delivered"
Closed(m) == msgTo[m] # 0 /\ arch[msgTo[m]] /\ IF msgFrom[m] = 0 THEN TRUE ELSE arch[msgFrom[m]]
Prunable(m) == Finished(m) /\ Closed(m)
PrunedNow(m) ==
    \/ Prunable(m)
    \/ Mode = "prunelive" /\ stage[m] \in {"queued", "pending"} /\ msgTo[m] # 0 /\ arch[msgTo[m]]

\* tick: sweep given one-shots, prune, then fire every set wake without a mark and every due timer.
Tick ==
    /\ ticks < MaxTicks
    /\ LET swept == [w \in Wakes |-> IF wake[w] = "given" /\ w \notin aside THEN "gone" ELSE wake[w]]
           kept  == [w \in Wakes |-> mark[w] /\ swept[w] # "gone" /\ Mode # "prunecurrent"
                                      /\ (Mode = "pruneaside" => w \notin aside)]
           due   == {w \in Wakes \ aside : swept[w] \notin {"none", "gone"} /\ ~kept[w]}
           \* The occurrence a timer waits on; in Mode "backward" a timer whose last occurrence was given goes back
           \* to that occurrence (a due time moving backward).
           cur(t) == IF Mode = "backward" /\ tout[t] = "none" /\ toutIdx[t] # 0 THEN toutIdx[t] ELSE tdue[t]
           \* A timer keeps only the mark of the occurrence it now waits on.
           tkept == [t \in Timers |-> tmark[t] \cap {cur(t)}]
           tfire == {t \in Timers : tset[t] /\ tout[t] = "none" /\ cur(t) \notin tkept[t]}
       IN /\ stage' = [m \in Msgs |-> IF PrunedNow(m) THEN "pruned" ELSE stage[m]]
          /\ prunedLive' = (prunedLive \/ \E m \in Msgs : PrunedNow(m) /\ ~Finished(m))
          /\ prunedOpen' = (prunedOpen \/ \E m \in Msgs : PrunedNow(m) /\ ~Closed(m))
          /\ wake' = [w \in Wakes |-> IF w \in due THEN "waiting" ELSE swept[w]]
          /\ mark' = [w \in Wakes |-> kept[w] \/ w \in due]
          /\ fires' = [w \in Wakes |-> IF w \in due THEN IF fires[w] < 2 THEN fires[w] + 1 ELSE 2 ELSE fires[w]]
          /\ tmark' = [t \in Timers |-> IF t \in tfire THEN tkept[t] \cup {cur(t)} ELSE tkept[t]]
          /\ tout' = [t \in Timers |-> IF t \in tfire THEN "waiting" ELSE tout[t]]
          /\ toutIdx' = [t \in Timers |-> IF t \in tfire THEN cur(t) ELSE toutIdx[t]]
          /\ tdue' = [t \in Timers |-> IF tset[t] THEN cur(t) + 1 ELSE tdue[t]]
          /\ ticks' = ticks + 1
          /\ lastFired' = Cardinality(due) + Cardinality(tfire)
          /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, told, aside, tset, tgiven, givenTwice>>

\* A step that changes nothing the model holds (a dispatch that took nothing, a refused send): it fired nothing.
Idle ==
    /\ lastFired' = 0
    /\ UNCHANGED <<arch, msgCount, msgTo, msgFrom, stage, told, wake, mark, fires, aside, ticks, prunedLive, prunedOpen>>
    /\ UNCHANGED timerVars

Next ==
    \/ \E f \in Sess \cup {0}, t \in Sess : Send(f, t)
    \/ \E M \in SUBSET Msgs, W \in SUBSET Wakes, R \in SUBSET Timers :
        Deliver(M, W, R) \/ \E T \in SUBSET Msgs : Take(M, W, R, T)
    \/ \E s, c \in Sess, U \in SUBSET Msgs : Archive(s, c, U)
    \/ \E s \in Sess : Restore(s)
    \/ \E w \in Wakes : Schedule(w) \/ SetAsideWake(w) \/ ReviveWake(w)
    \/ \E t \in Timers : ScheduleTimer(t)
    \/ Tick
    \/ Idle

Spec == Init /\ [][Next]_vars

NeverPruneUndelivered == ~prunedLive
\* Only mail whose both ends were closed when it was pruned is ever gone; an end may be loaded again since.
PrunedOnlyClosed == ~prunedOpen
\* Unknown mail no AI was told of is where one will be: at an open session.
UnknownIsTold == \A m \in Msgs : (stage[m] = "unknown" /\ m \notin told) => ~arch[msgTo[m]]
FiresOnce == \A w \in Wakes : fires[w] <= 1
OccurrenceGivenOnce == ~givenTwice

=============================================================================
