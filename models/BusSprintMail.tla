---------------------------- MODULE BusSprintMail ----------------------------
(***************************************************************************)
(* Mail on the message bus for one AI of this server, as the server takes  *)
(* it (src/server/bus_inbox.cpp BusInbox::receive, src/server/bus_sprint.h *)
(* busAdmit and SprintDesk; docs/accounts.md, "Mail from the sprint"). The *)
(* AI's hook gives the server one message at a time, the oldest first, and *)
(* gives it again until the server acknowledges it. Each message is from   *)
(* the sprint (nova-sprint's run, on the bus as sprint), from an AI the    *)
(* roster lists (peer), from anyone else (stranger), or from a name that   *)
(* holds '/' (slashed). The sprint's lines are deals (DEAL), nags (NUDGE   *)
(* and MERGING) and other notices (note); anyone else's are notes.         *)
(*                                                                         *)
(*   Pass         the server's pass over the oldest message: filtered      *)
(*                (retained, never shown); a roster AI's shown; the        *)
(*                sprint's shown without its nags, quiet when it held      *)
(*                nothing else, and when it holds a deal, its take started *)
(*                first (one at a time) and the message shown only once    *)
(*                that take has ended: TAKEN's receipt, nova-sprint's      *)
(*                refusal and then the deal, or the deal and why it was    *)
(*                not taken. Its nags are counted once (counted).          *)
(*   Flush        an admitted message acknowledged: gone from the bus      *)
(*   TakeEnds     the sprint helper's wake ends: it took the deal, the     *)
(*                sprint refused it, or the helper failed (timed out,      *)
(*                killed, not started, no time left in wake: taken or not) *)
(*   Restart      the server ends and another starts (a crash, a stop, a   *)
(*                swap): its memory goes; the store and the retained files *)
(*                stay, and what was not acknowledged is given again. A    *)
(*                take that ran on may have taken its deal.                *)
(*                                                                         *)
(* OnlyRosterOrSprintShown: only a roster AI's mail and the sprint's are   *)
(* ever shown; no other unlisted sender's, no name with '/'.               *)
(* NagsNeverShownOrKept: a nag is never shown or written to the store, and *)
(* a message of nags alone is never kept at all.                          *)
(* DealShownAfterTake: a deal is shown only once its take has ended, never *)
(* as it came with nothing said; a receipt only for a deal the sprint took. *)
(* AckedIsHandled: a message acknowledged was shown, or retained, or was   *)
(* nags alone: never dropped.                                              *)
(* NeverLost: every message is acknowledged in the end.                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS N, MaxRestarts

Msgs == 1..N
None == 0
Senders == {"sprint", "peer", "stranger", "slashed"}
Lines == {"deal", "nag", "note"}
\* What the AI is shown of a message: a notice; a nag or a deal as it came (neither ever is); TAKEN's receipt, from a
\* take that took the deal; nova-sprint's refusal and then the deal; the deal and why it was not taken.
Shows == {"note", "nag", "deal", "receipt", "refused", "reason"}
Outs == {"none", "taken", "refused", "failed"}
NoDesk == [id |-> None, run |-> "idle", out |-> "none"]

VARIABLES mail, queue, ready, acked, store, shown, retained, desk, took, nags, counted, restarts

vars == <<mail, queue, ready, acked, store, shown, retained, desk, took, nags, counted, restarts>>

Mails == [from : Senders, lines : (SUBSET Lines) \ {{}}]

TypeOK ==
    /\ mail \in [Msgs -> Mails]
    /\ queue \in Seq(Msgs)
    /\ ready \subseteq Msgs /\ acked \subseteq Msgs /\ store \subseteq Msgs /\ retained \subseteq Msgs
    /\ shown \in [Msgs -> SUBSET Shows]
    /\ desk \in [id : Msgs \cup {None}, run : {"idle", "running", "ended"}, out : Outs]
    /\ took \subseteq Msgs
    /\ nags \in 0..N * (MaxRestarts + 1)
    /\ counted \in Msgs \cup {None}
    /\ restarts \in 0..MaxRestarts

Init ==
    /\ mail \in [Msgs -> Mails]
    /\ \A m \in Msgs : mail[m].from # "sprint" => mail[m].lines = {"note"}
    /\ queue = [i \in 1..N |-> i]
    /\ ready = {} /\ acked = {} /\ store = {} /\ retained = {}
    /\ shown = [m \in Msgs |-> {}]
    /\ desk = NoDesk /\ took = {} /\ nags = 0 /\ counted = None /\ restarts = 0

\* Filtered: retained before, whoever sent it now; a name with '/'; a sender the roster does not list (BusAdmit).
Filtered(m) == m \in retained \/ mail[m].from \in {"stranger", "slashed"}
\* What of a message from the sprint the AI may be shown: its lines but its nags.
Kept(m) == mail[m].lines \ {"nag"}

\* Its nags counted, once a message (SprintDesk::count; its memory of the message counted last goes with the server).
Count(m) ==
    IF "nag" \in mail[m].lines /\ counted # m
    THEN nags' = nags + 1 /\ counted' = m
    ELSE UNCHANGED <<nags, counted>>

\* Shown: written to the store as the AI's turn (Hub::receiveBus), and admitted.
Show(m, what) ==
    /\ store' = store \cup {m}
    /\ shown' = [shown EXCEPT ![m] = what]
    /\ ready' = ready \cup {m}
    /\ UNCHANGED retained

\* What the AI is shown of the sprint's message once its take has ended (sprintTaken).
Taken(m, out) ==
    (IF "note" \in Kept(m) THEN {"note"} ELSE {}) \cup
    {CASE out = "taken" -> "receipt" [] out = "refused" -> "refused" [] OTHER -> "reason"}

FilterPass(m) ==
    /\ Filtered(m)
    /\ retained' = retained \cup {m}
    /\ ready' = ready \cup {m}
    /\ UNCHANGED <<store, shown, desk, took, nags, counted>>

PeerPass(m) ==
    /\ ~Filtered(m) /\ mail[m].from = "peer"
    /\ IF m \in store THEN ready' = ready \cup {m} /\ UNCHANGED <<store, shown, retained>>
                      ELSE Show(m, {"note"})
    /\ UNCHANGED <<desk, took, nags, counted>>

\* The sprint's, already in the store (a delivery whose acknowledgement was lost): admitted, nothing run again.
StoredPass(m) ==
    /\ ~Filtered(m) /\ mail[m].from = "sprint" /\ m \in store
    /\ ready' = ready \cup {m}
    /\ UNCHANGED <<store, shown, retained, desk, took, nags, counted>>

SprintPass(m) ==
    /\ ~Filtered(m) /\ mail[m].from = "sprint" /\ m \notin store
    /\ Count(m)
    /\ \/ /\ Kept(m) = {}
          /\ ready' = ready \cup {m}
          /\ UNCHANGED <<store, shown, retained, desk, took>>
       \/ /\ Kept(m) # {} /\ "deal" \notin Kept(m)
          /\ Show(m, {"note"})
          /\ UNCHANGED <<desk, took>>
       \/ /\ "deal" \in Kept(m) /\ desk.id # m /\ desk.run # "running"
          /\ desk' = [id |-> m, run |-> "running", out |-> "none"]
          /\ UNCHANGED <<ready, store, shown, retained, took>>
       \/ /\ "deal" \in Kept(m) /\ desk.id # m /\ desk.run = "running"
          /\ UNCHANGED <<ready, store, shown, retained, desk, took>>
       \/ /\ "deal" \in Kept(m) /\ desk.id = m /\ desk.run = "ended"
          /\ Show(m, Taken(m, desk.out))
          /\ UNCHANGED <<desk, took>>

Pass ==
    /\ queue # <<>>
    /\ Head(queue) \notin ready
    /\ LET m == Head(queue) IN FilterPass(m) \/ PeerPass(m) \/ StoredPass(m) \/ SprintPass(m)
    /\ UNCHANGED <<mail, queue, acked, restarts>>

Flush ==
    /\ queue # <<>>
    /\ Head(queue) \in ready
    /\ acked' = acked \cup {Head(queue)}
    /\ queue' = Tail(queue)
    /\ ready' = ready \ {Head(queue)}
    /\ UNCHANGED <<mail, store, shown, retained, desk, took, nags, counted, restarts>>

TakeEnds ==
    /\ desk.run = "running"
    /\ \E out \in {"taken", "refused", "failed"} :
        /\ desk' = [desk EXCEPT !.run = "ended", !.out = out]
        /\ took' \in (CASE out = "taken" -> {took \cup {desk.id}}
                        [] out = "refused" -> {took}
                        [] OTHER -> {took, took \cup {desk.id}})
    /\ UNCHANGED <<mail, queue, ready, acked, store, shown, retained, nags, counted, restarts>>

Restart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ desk' = NoDesk
    /\ ready' = {}
    /\ counted' = None
    /\ took' \in IF desk.run = "running" THEN {took, took \cup {desk.id}} ELSE {took}
    /\ UNCHANGED <<mail, queue, acked, store, shown, retained, nags>>

Next == Pass \/ Flush \/ TakeEnds \/ Restart

Spec == Init /\ [][Next]_vars /\ WF_vars(Pass) /\ WF_vars(Flush) /\ WF_vars(TakeEnds)

OnlyRosterOrSprintShown == \A m \in store : mail[m].from \in {"sprint", "peer"}

NagsNeverShownOrKept ==
    /\ \A m \in store : "nag" \notin shown[m]
    /\ \A m \in store \cup retained : mail[m].from = "sprint" => Kept(m) # {}

DealShownAfterTake ==
    \A m \in store : mail[m].from = "sprint" /\ "deal" \in Kept(m) =>
        /\ "deal" \notin shown[m]
        /\ shown[m] \cap {"receipt", "refused", "reason"} # {}
        /\ "receipt" \in shown[m] => m \in took

AckedIsHandled ==
    \A m \in acked : m \in store \/ m \in retained \/ (mail[m].from = "sprint" /\ Kept(m) = {})

NeverLost == \A m \in Msgs : <>(m \in acked)
=============================================================================
