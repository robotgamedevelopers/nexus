------------------------ MODULE EngineAttentionFacts ------------------------
(***************************************************************************)
(* What feeds and stores the attention marks (app/engine/attention_facts.h *)
(* AttentionFacts), around the desk whose own rules are                    *)
(* app/sync/models/AppAttention.tla's. The poll sees a session busy, idle  *)
(* or down; a turn that ends idle and asks marks it unless a window views  *)
(* it; what changed is owed to the store until a flush can write it.       *)
(*                                                                          *)
(* A mark is its number: 0 none, else the desk's rising seq, so that a new *)
(* event on a marked session is a change to store too.                     *)
(*                                                                          *)
(* Fault names a reversed witness:                                          *)
(*   "forget"  a flush that failed forgets what it owed                     *)
(*   "down"    a session that goes down is marked as one that finished      *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Windows, Sessions, MaxSeq, Fault

VARIABLES act, mark, seq, viewer, markStored, viewStored, marksOwed, viewsOwed, broken, byDown

vars == <<act, mark, seq, viewer, markStored, viewStored, marksOwed, viewsOwed, broken, byDown>>

Init ==
    /\ act = [s \in Sessions |-> "idle"]
    /\ mark = [s \in Sessions |-> 0]
    /\ seq = 0
    /\ viewer = [w \in Windows |-> 0]
    /\ markStored = [s \in Sessions |-> 0]
    /\ viewStored = [w \in Windows |-> 0]
    /\ marksOwed = {}
    /\ viewsOwed = {}
    /\ broken = FALSE
    /\ byDown = FALSE

Viewed(s) == \E w \in Windows : viewer[w] = s

Marks(s) ==
    /\ seq < MaxSeq
    /\ seq' = seq + 1
    /\ mark' = [mark EXCEPT ![s] = seq + 1]
    /\ marksOwed' = marksOwed \cup {s}
NoMark == UNCHANGED <<seq, mark, marksOwed>>

Busy(s) ==
    /\ act[s] # "busy"
    /\ act' = [act EXCEPT ![s] = "busy"]
    /\ NoMark
    /\ UNCHANGED <<viewer, markStored, viewStored, viewsOwed, broken, byDown>>

\* A turn ends idle, seen running before or opened and ended between two polls.
End(s, asks) ==
    /\ act' = [act EXCEPT ![s] = "idle"]
    /\ IF asks /\ ~Viewed(s) THEN Marks(s) ELSE NoMark
    /\ UNCHANGED <<viewer, markStored, viewStored, viewsOwed, broken, byDown>>

Down(s, asks) ==
    /\ act[s] # "down"
    /\ act' = [act EXCEPT ![s] = "down"]
    /\ IF Fault = "down" /\ asks /\ ~Viewed(s)
       THEN Marks(s) /\ byDown' = TRUE
       ELSE NoMark /\ UNCHANGED byDown
    /\ UNCHANGED <<viewer, markStored, viewStored, viewsOwed, broken>>

View(w, v) ==
    /\ viewer' = [viewer EXCEPT ![w] = v]
    /\ viewsOwed' = IF viewer[w] = v THEN viewsOwed ELSE viewsOwed \cup {w}
    /\ mark' = IF v = 0 THEN mark ELSE [mark EXCEPT ![v] = 0]
    /\ marksOwed' = IF v = 0 THEN marksOwed ELSE IF mark[v] = 0 THEN marksOwed ELSE marksOwed \cup {v}
    /\ UNCHANGED <<act, seq, markStored, viewStored, broken, byDown>>

LinkEnd ==
    /\ viewer' = [w \in Windows |-> 0]
    /\ viewsOwed' = viewsOwed \cup {w \in Windows : viewer[w] # 0}
    /\ UNCHANGED <<act, seq, mark, marksOwed, markStored, viewStored, broken, byDown>>

SetBroken(b) ==
    /\ broken # b
    /\ broken' = b
    /\ UNCHANGED <<act, seq, mark, marksOwed, viewer, markStored, viewStored, viewsOwed, byDown>>

Flush ==
    /\ IF broken
       THEN UNCHANGED <<markStored, viewStored>>
       ELSE /\ markStored' = [s \in Sessions |-> IF s \in marksOwed THEN mark[s] ELSE markStored[s]]
            /\ viewStored' = [w \in Windows |-> IF w \in viewsOwed THEN viewer[w] ELSE viewStored[w]]
    /\ IF broken /\ Fault # "forget"
       THEN UNCHANGED <<marksOwed, viewsOwed>>
       ELSE marksOwed' = {} /\ viewsOwed' = {}
    /\ UNCHANGED <<act, seq, mark, viewer, broken, byDown>>

Next ==
    \/ \E s \in Sessions : Busy(s)
    \/ \E s \in Sessions, q \in BOOLEAN : End(s, q) \/ Down(s, q)
    \/ \E w \in Windows, v \in Sessions \cup {0} : View(w, v)
    \/ LinkEnd
    \/ \E b \in BOOLEAN : SetBroken(b)
    \/ Flush

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
TypeOK ==
    /\ act \in [Sessions -> {"idle", "busy", "down"}]
    /\ seq \in 0..MaxSeq
    /\ mark \in [Sessions -> 0..MaxSeq] /\ markStored \in [Sessions -> 0..MaxSeq]
    /\ viewer \in [Windows -> Sessions \cup {0}] /\ viewStored \in [Windows -> Sessions \cup {0}]
    /\ marksOwed \subseteq Sessions /\ viewsOwed \subseteq Windows
    /\ broken \in BOOLEAN /\ byDown \in BOOLEAN

\* What the store says that the desk does not is owed: the next flush that can write leaves them equal.
NothingForgotten ==
    /\ \A s \in Sessions : markStored[s] # mark[s] => s \in marksOwed
    /\ \A w \in Windows : viewStored[w] # viewer[w] => w \in viewsOwed

DownIsNoFinish == ~byDown
=============================================================================
