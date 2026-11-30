------------------------------ MODULE Attention ------------------------------
(***************************************************************************)
(* Attention marks (src/sync/attention.h): whether each session wants the  *)
(* person, per session, owned by the server and cleared by any window that *)
(* views it, so that reading a tab on one machine clears its badge on every *)
(* window.                                                                  *)
(*                                                                          *)
(* The server holds `mark` (each session's level) and `viewer` (what it     *)
(* holds each window to view; 0: none). A window holds only what it views   *)
(* (`want`: its selected tab while it is shown and has the keyboard) and    *)
(* what it last applied of the server's state (`shown`, a copy). It reports *)
(* `want` by View actions, in order, through `inbox` (its actions the       *)
(* server has not applied; kept across a link that drops, as the link       *)
(* resends them). An AI's reply marks Unread, a question, a finished long   *)
(* turn or an error NeedsYou, unless a window views the session; a NeedsYou *)
(* is never lowered. A window's link that ends, or a server restart, ends   *)
(* the server's record of what it views; the window mends it on its next    *)
(* link (AttentionReporter: once, when what it sent was applied and the     *)
(* server believes otherwise).                                              *)
(*                                                                          *)
(* Fault names a reversed witness, a broken variant TLC must reject:        *)
(*   "local"      a window clears its own badge when it views a session,    *)
(*                and tells the server nothing (client-local state)         *)
(*   "postviewed" an event marks a session a window is viewing              *)
(*   "nomend"     a window does not report again on a new link              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Windows, Sessions, MaxEvents, MaxDrops, MaxMsgs, Fault

Levels == {"none", "unread", "needs"}
View == Sessions \cup {0}

VARIABLES mark, viewer, want, asked, inbox, shown, linked, events, drops

vars == <<mark, viewer, want, asked, inbox, shown, linked, events, drops>>

None == [s \in Sessions |-> "none"]

Init ==
    /\ mark = None
    /\ viewer = [w \in Windows |-> 0]
    /\ want = [w \in Windows |-> 0]
    /\ asked = [w \in Windows |-> 0]
    /\ inbox = [w \in Windows |-> <<>>]
    /\ shown = [w \in Windows |-> None]
    /\ linked = [w \in Windows |-> TRUE]
    /\ events = 0
    /\ drops = 0

\* `asked`: the window's own record of the last View it sent (AttentionReporter::lastSent).

Viewed(s) == \E w \in Windows : viewer[w] = s

\* The person selects a tab, shows or hides the window: a View when linked and it differs from the last one sent.
Select(w, v) ==
    /\ v # want[w]
    /\ want' = [want EXCEPT ![w] = v]
    /\ IF Fault = "local"
       THEN /\ shown' = IF v # 0 THEN [shown EXCEPT ![w][v] = "none"] ELSE shown
            /\ UNCHANGED <<inbox, asked>>
       ELSE /\ linked[w] /\ asked[w] # v => Len(inbox[w]) < MaxMsgs
            /\ IF linked[w] /\ asked[w] # v
               THEN /\ inbox' = [inbox EXCEPT ![w] = Append(@, v)]
                    /\ asked' = [asked EXCEPT ![w] = v]
               ELSE UNCHANGED <<inbox, asked>>
            /\ UNCHANGED shown
    /\ UNCHANGED <<mark, viewer, linked, events, drops>>

\* The server applies the window's oldest View: what it views, and that session's mark cleared.
Deliver(w) ==
    /\ linked[w] /\ inbox[w] # <<>>
    /\ LET v == Head(inbox[w]) IN
       /\ viewer' = [viewer EXCEPT ![w] = v]
       /\ mark' = IF v # 0 THEN [mark EXCEPT ![v] = "none"] ELSE mark
    /\ inbox' = [inbox EXCEPT ![w] = Tail(@)]
    /\ UNCHANGED <<want, asked, shown, linked, events, drops>>

\* An event in session s: a reply (unread), or a question, a finished long turn, an error (needs).
Event(s, lv) ==
    /\ events < MaxEvents
    /\ events' = events + 1
    /\ mark' = IF Viewed(s) /\ Fault # "postviewed" THEN mark
               ELSE [mark EXCEPT ![s] = IF @ = "needs" THEN "needs" ELSE lv]
    /\ UNCHANGED <<viewer, want, asked, inbox, shown, linked, drops>>

\* A window applies the server's newest state: its badges are a copy of the server's marks.
Sync(w) ==
    /\ linked[w]
    /\ shown' = [shown EXCEPT ![w] = mark]
    /\ UNCHANGED <<mark, viewer, want, asked, inbox, linked, events, drops>>

\* A window's link ends: the server forgets what it viewed. Its unapplied actions stay, to be sent again.
Drop(w) ==
    /\ linked[w] /\ drops < MaxDrops
    /\ drops' = drops + 1
    /\ linked' = [linked EXCEPT ![w] = FALSE]
    /\ viewer' = [viewer EXCEPT ![w] = 0]
    /\ UNCHANGED <<mark, want, asked, inbox, shown, events>>

\* A new link: the window says what it views if that changed while it was away, or, when everything it sent was
\* applied and the server (having forgotten it) holds otherwise, once more (the mend).
Relink(w) ==
    /\ ~linked[w]
    /\ linked' = [linked EXCEPT ![w] = TRUE]
    /\ LET send == asked[w] # want[w] \/ (Fault # "nomend" /\ inbox[w] = <<>> /\ viewer[w] # want[w]) IN
       /\ send => Len(inbox[w]) < MaxMsgs
       /\ inbox' = IF send THEN [inbox EXCEPT ![w] = Append(@, want[w])] ELSE inbox
       /\ asked' = [asked EXCEPT ![w] = want[w]]
    /\ UNCHANGED <<mark, viewer, want, shown, events, drops>>

\* The server restarts: no marks, no viewers, every link ended (in memory only).
Restart ==
    /\ drops < MaxDrops
    /\ drops' = drops + 1
    /\ mark' = None
    /\ viewer' = [w \in Windows |-> 0]
    /\ linked' = [w \in Windows |-> FALSE]
    /\ UNCHANGED <<want, asked, inbox, shown, events>>

Next ==
    \/ \E w \in Windows, v \in View : Select(w, v)
    \/ \E w \in Windows : Deliver(w) \/ Sync(w) \/ Drop(w) \/ Relink(w)
    \/ \E s \in Sessions, lv \in {"unread", "needs"} : Event(s, lv)
    \/ Restart

Fairness == \A w \in Windows : WF_vars(Deliver(w)) /\ WF_vars(Sync(w))

Spec == Init /\ [][Next]_vars /\ Fairness

----------------------------------------------------------------------------
TypeOK ==
    /\ mark \in [Sessions -> Levels]
    /\ viewer \in [Windows -> View]
    /\ want \in [Windows -> View]
    /\ asked \in [Windows -> View]
    /\ \A w \in Windows : inbox[w] \in Seq(View) /\ Len(inbox[w]) <= MaxMsgs
    /\ shown \in [Windows -> [Sessions -> Levels]]
    /\ linked \in [Windows -> BOOLEAN]

\* A session a window views is never marked: the mark is cleared when the view arrives, and nothing marks it after.
ViewedNeverMarked == \A w \in Windows : viewer[w] # 0 => mark[viewer[w]] = "none"

\* A window gone views nothing on the server.
GoneViewsNothing == \A w \in Windows : ~linked[w] => viewer[w] = 0

\* Once a linked window's reports are all applied, the server holds exactly what it views.
Agreed == \A w \in Windows : linked[w] /\ inbox[w] = <<>> => viewer[w] = want[w]

Invariants == TypeOK /\ ViewedNeverMarked /\ GoneViewsNothing /\ Agreed

\* Reading clears everywhere: a session a linked window keeps viewing is cleared on the server, and every linked
\* window then shows it clear.
ReadClears ==
    \A w \in Windows, s \in Sessions :
        (linked[w] /\ want[w] = s) ~> (~linked[w] \/ want[w] # s \/ \A x \in Windows : linked[x] => shown[x][s] = "none")
=============================================================================
