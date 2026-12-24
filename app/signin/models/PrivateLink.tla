---------------------------- MODULE PrivateLink ----------------------------
(* The channel secrets and sign-ins ride on (app/signin/private_link.h): PrivateWindow at one end, PrivateServer at the
   other, one link at a time, first in first out each way.

   Every exchange has a number here, the count of the window's Opens (its nonce in the code). A frame sealed for an
   exchange opens only under that exchange's keys: that is the cipher's, taken as given.

   What is modelled is who may say what when: an exchange may be cut at any frame, by a server that starts anew with
   the link still up (ServerRestart: a new engine under the same window) or by the link itself (LinkLost: both ways
   emptied, a new server end), and an action may be altered on its way (Spoil). The window's actions are of two kinds: "secret" (an answer or a cancel, sent again after
   a new exchange until it is answered, taken once by the desk behind) and "flow" (a sign-in's, never sent again).

   Properties:
     FlowOnce         a sign-in's action is taken by the server at most once;
     FlowInItsOwn     and only in the exchange it was sent in: never by a server that has let its flow go;
     AnsweredIsTaken  an action the window was told was taken, was;
     NoneForgotten    an action is pending, answered, or answered link-lost: never silently gone;
     QuietIsAgreed    with nothing on the way, both ends hold the same exchange, whole: neither waits for the other;
     AllAnswered      (liveness) every action is answered in the end.

   Bug selects a broken variant the witnesses must refuse:
     "resend_flow"   a sign-in's action is sent again after a new exchange (FlowInItsOwn);
     "silent_start"  a server that starts says nothing (QuietIsAgreed);
     "silent_refusal" a server given a frame it has no key for drops it and says nothing (QuietIsAgreed). *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS MaxActions, MaxCuts, Bug

VARIABLES up, down, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts, dirty

vars == <<up, down, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts, dirty>>

Kinds == {"secret", "flow"}
Nums == 1..MaxActions

\* wphase: "open" (its Open sent), "keyed" (its Keyed sent), "live" (a state received).
\* sphase: "none" (no exchange), "offered" (its Key sent), "live" (Keyed received).
\* pend: the actions not answered, oldest first, each with whether it was sent in this exchange, and the one it was
\* made in. nums: the actions made so far. said[n]: what the window was told of action n. taken: each taking.
\* dirty: the windows' state changed and was not sent (PrivateServer::changed).

Frame(t) == [t |-> t, g |-> 0, n |-> 0, k |-> "-", m |-> 0]
Open(g) == [Frame("open") EXCEPT !.g = g]
Keyed(g) == [Frame("keyed") EXCEPT !.g = g]
Action(g, a) == [t |-> "action", g |-> g, n |-> a.n, k |-> a.k, m |-> a.m]
Hello == Frame("hello")
Key(g) == [Frame("key") EXCEPT !.g = g]
State(g) == [Frame("state") EXCEPT !.g = g]
Answer(g, n) == [Frame("answer") EXCEPT !.g = g, !.n = n]

Init ==
    /\ up = <<Open(1)>>
    /\ down = <<Hello>>
    /\ wgen = 1 /\ wphase = "open"
    /\ pend = <<>> /\ nums = 0
    /\ said = [n \in Nums |-> "none"]
    /\ sgen = 0 /\ sphase = "none"
    /\ taken = {}
    /\ cuts = 0
    /\ dirty = FALSE

\* ---- the window

SendAll(p) == [i \in DOMAIN p |-> [p[i] EXCEPT !.sent = TRUE]]

RECURSIVE Unsent(_, _)
Unsent(p, g) ==
    IF p = <<>> THEN <<>>
    ELSE (IF Head(p).sent THEN <<>> ELSE <<Action(g, Head(p))>>) \o Unsent(Tail(p), g)

\* PrivateWindow::send.
Act(k) ==
    /\ nums < MaxActions
    /\ nums' = nums + 1
    /\ LET a == [n |-> nums + 1, k |-> k, m |-> wgen, sent |-> wphase = "live"] IN
       /\ pend' = Append(pend, a)
       /\ up' = IF wphase = "live" THEN Append(up, Action(wgen, a)) ELSE up
    /\ UNCHANGED <<down, wgen, wphase, said, sgen, sphase, taken, cuts, dirty>>

Again(a) == a.k = "secret" \/ Bug = "resend_flow"

\* PrivateWindow::restart: what is kept for the next exchange, and what is answered link-lost.
Kept == [i \in DOMAIN SelectSeq(pend, Again) |-> [SelectSeq(pend, Again)[i] EXCEPT !.sent = FALSE]]
LostSaid == [n \in Nums |-> IF \E i \in DOMAIN pend : pend[i].n = n /\ ~Again(pend[i]) THEN "lost" ELSE said[n]]

WinHello ==
    /\ down # <<>> /\ Head(down).t = "hello"
    /\ down' = Tail(down)
    /\ wgen' = wgen + 1 /\ wphase' = "open"
    /\ pend' = Kept /\ said' = LostSaid
    /\ up' = Append(up, Open(wgen + 1))
    /\ UNCHANGED <<nums, sgen, sphase, taken, cuts, dirty>>

\* PrivateWindow::on_key: only the answer to the last Open.
WinKey ==
    /\ down # <<>> /\ Head(down).t = "key"
    /\ down' = Tail(down)
    /\ IF wphase = "open" /\ Head(down).g = wgen
       THEN wphase' = "keyed" /\ up' = Append(up, Keyed(wgen))
       ELSE UNCHANGED <<wphase, up>>
    /\ UNCHANGED <<wgen, pend, nums, said, sgen, sphase, taken, cuts, dirty>>

\* PrivateWindow::on_state, then send_pending.
WinState ==
    /\ down # <<>> /\ Head(down).t = "state"
    /\ down' = Tail(down)
    /\ IF wphase # "open" /\ Head(down).g = wgen
       THEN /\ wphase' = "live"
            /\ up' = up \o Unsent(pend, wgen)
            /\ pend' = SendAll(pend)
       ELSE UNCHANGED <<wphase, up, pend>>
    /\ UNCHANGED <<wgen, nums, said, sgen, sphase, taken, cuts, dirty>>

WinAnswer ==
    /\ down # <<>> /\ Head(down).t = "answer"
    /\ down' = Tail(down)
    /\ LET n == Head(down).n IN
       IF wphase # "open" /\ Head(down).g = wgen /\ \E i \in DOMAIN pend : pend[i].n = n
       THEN pend' = SelectSeq(pend, LAMBDA a : a.n # n) /\ said' = [said EXCEPT ![n] = "taken"]
       ELSE UNCHANGED <<pend, said>>
    /\ UNCHANGED <<up, wgen, wphase, nums, sgen, sphase, taken, cuts, dirty>>

WinReads == WinHello \/ WinKey \/ WinState \/ WinAnswer

\* ---- the server

SrvOpen ==
    /\ up # <<>> /\ Head(up).t = "open"
    /\ up' = Tail(up)
    /\ sgen' = Head(up).g /\ sphase' = "offered"
    /\ down' = Append(down, Key(Head(up).g))
    /\ UNCHANGED <<wgen, wphase, pend, nums, said, taken, cuts, dirty>>

\* PrivateServer::on_keyed, and the first state with it (tick).
SrvKeyed ==
    /\ up # <<>> /\ Head(up).t = "keyed"
    /\ up' = Tail(up)
    /\ IF sphase = "offered" /\ sgen = Head(up).g
       THEN sphase' = "live" /\ down' = Append(down, State(sgen)) /\ dirty' = FALSE
       ELSE UNCHANGED <<sphase, down, dirty>>
    /\ UNCHANGED <<wgen, wphase, pend, nums, said, sgen, taken, cuts>>

\* PrivateServer::on_action: taken and answered; or, sealed for no exchange this server has, all is begun again.
SrvAction ==
    /\ up # <<>> /\ Head(up).t = "action"
    /\ up' = Tail(up)
    /\ LET f == Head(up) IN
       IF sphase = "live" /\ sgen = f.g
       THEN /\ taken' = taken \cup {[n |-> f.n, k |-> f.k, g |-> f.g, m |-> f.m]}
            /\ down' = Append(down, Answer(sgen, f.n))
            /\ UNCHANGED <<sgen, sphase>>
       ELSE /\ sgen' = 0 /\ sphase' = "none"
            /\ down' = IF Bug = "silent_refusal" THEN down ELSE Append(down, Hello)
            /\ UNCHANGED taken
    /\ UNCHANGED <<wgen, wphase, pend, nums, said, cuts, dirty>>

\* What windows receive changed, and the server's next tick sends it.
Changed ==
    /\ ~dirty /\ sphase = "live" /\ Len(down) < 2
    /\ dirty' = TRUE
    /\ UNCHANGED <<up, down, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts>>

SrvState ==
    /\ dirty /\ sphase = "live"
    /\ dirty' = FALSE
    /\ down' = Append(down, State(sgen))
    /\ UNCHANGED <<up, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts>>

SrvReads == SrvOpen \/ SrvKeyed \/ SrvAction \/ SrvState

\* ---- what goes wrong

ServerRestart ==
    /\ cuts < MaxCuts /\ cuts' = cuts + 1
    /\ sgen' = 0 /\ sphase' = "none" /\ dirty' = FALSE
    /\ down' = IF Bug = "silent_start" THEN down ELSE Append(down, Hello)
    /\ UNCHANGED <<up, wgen, wphase, pend, nums, said, taken>>

LinkLost ==
    /\ cuts < MaxCuts /\ cuts' = cuts + 1
    /\ wgen' = wgen + 1 /\ wphase' = "open"
    /\ pend' = Kept /\ said' = LostSaid
    /\ sgen' = 0 /\ sphase' = "none" /\ dirty' = FALSE
    /\ up' = <<Open(wgen + 1)>>
    /\ down' = IF Bug = "silent_start" THEN <<>> ELSE <<Hello>>
    /\ UNCHANGED <<nums, taken>>

\* An action altered on the way: it opens under no exchange's key.
Spoil ==
    /\ cuts < MaxCuts /\ cuts' = cuts + 1
    /\ up # <<>> /\ Head(up).t = "action"
    /\ up' = <<[Head(up) EXCEPT !.g = 0]>> \o Tail(up)
    /\ UNCHANGED <<down, wgen, wphase, pend, nums, said, sgen, sphase, taken, dirty>>

Next == (\E k \in Kinds : Act(k)) \/ WinReads \/ SrvReads \/ Changed \/ ServerRestart \/ LinkLost \/ Spoil

\* PrivateServer::tick reads what came before it makes a state, so a state that never stops changing starves no action.
Spec == Init /\ [][Next]_vars /\ WF_vars(WinReads) /\ WF_vars(SrvOpen \/ SrvKeyed \/ SrvAction) /\ WF_vars(SrvState)

\* ---- properties

TypeOK ==
    /\ wphase \in {"open", "keyed", "live"} /\ sphase \in {"none", "offered", "live"}
    /\ nums \in 0..MaxActions /\ cuts \in 0..MaxCuts /\ dirty \in BOOLEAN
    /\ said \in [Nums -> {"none", "taken", "lost"}]

FlowOnce == \A n \in Nums : Cardinality({t \in taken : t.n = n /\ t.k = "flow"}) <= 1
\* m is the exchange an action was made in, sent at once or when that exchange is whole.
FlowInItsOwn == \A t \in taken : t.k = "flow" => t.g = t.m
AnsweredIsTaken == \A n \in Nums : said[n] = "taken" => \E t \in taken : t.n = n
NoneForgotten == \A n \in 1..nums : said[n] # "none" \/ \E i \in DOMAIN pend : pend[i].n = n
QuietIsAgreed == (up = <<>> /\ down = <<>>) => (wphase = "live" /\ sphase = "live" /\ sgen = wgen)

AllAnswered == \A n \in Nums : (nums >= n) ~> (said[n] # "none")
=============================================================================
