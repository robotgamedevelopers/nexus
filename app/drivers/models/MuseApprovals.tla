---------------------------- MODULE MuseApprovals ----------------------------
\* Muse's approvals, as nexus decides them (app/drivers/agent_requests.h: MuseApprovals, driven by the Muse adapter;
\* ported from v1.0.80 drivers/rpc/nexus_rpc/driver.py Rpc.decide, Rpc.sweep, Rpc.read, #2092).
\*
\* Muse opens an approval when a tool call needs one (Open) and waits for an approval/decide naming one of its
\* choices. It may tell nexus with an approval/request (Ask), with the approval/requested view event (View), with both
\* or with neither: Muse 1.4.25 leaves the last approval/request of a burst unsent (Aurora, 2026-12-18), and the tool
\* call then waits for good unless nexus asks. So nexus also reads the pending approvals (approval/listPending, the
\* sweep) after QuietMs with no line from Muse and at least every SweepMs while it is busy (Tick: each poll of the
\* injected clock), and decides each row of the answer (AnswerListing). Each requirement is decided once (decided:
\* approval -> requirement); Muse may take a decide (Accept: the approval goes on to its next requirement, or closes
\* and is resolved later, Resolved) or refuse it (Refuse), and a refused one is forgotten so the next sweep decides it
\* again. The ledgers decided and deciding (decide id -> approval) keep at most Cap entries: while one is at its
\* capacity its oldest entry is dropped, and an approval still in decided keeps its place when its requirement
\* changes (v1's dict at MAX_DECIDED, 4096 in the code; 2 in the .cfg files and 3 in the walk, the same arithmetic).
\*
\* Outside the model: a refusal of a decide whose id deciding has already dropped (more than Cap decides outstanding:
\* 4096 in the code, as in v1). The code then keeps the approval decided; Refuse here is only of a decide it knows.
\*
\* Invariants: CapRespected (the ledgers' bound); NoRepeat (a requirement is decided again only after it was
\* forgotten: refused, resolved, or dropped at the capacity); BoundedWait (an approval Muse waits on is decided, or a
\* sweep sent since it began waiting will decide it, or it has waited at most SweepMs).
\*
\* Reversed witnesses (models/witnesses/WMuseApprovals*.cfg), each a Faults value the code's MuseApprovals::Faults
\* has: no_sweep (v1 before #2092): BoundedWait; no_forget (a refused decide kept): BoundedWait; no_dedupe:
\* NoRepeat; evict_late (dropping only past the capacity): CapRespected.
\*
\* Bound to the code by app/drivers/tests/muse_approvals_walk.cpp (MuseApprovalsTrace.tla).
EXTENDS Naturals, Integers, Sequences, FiniteSets

CONSTANTS
    Approvals,  \* the approvals Muse may open
    Order,      \* the order the pending rows come in (a sequence of Approvals)
    Stages,     \* the requirement stages an approval goes through: 0..k
    Cap,        \* the ledgers' capacity (MuseApprovals capacity_)
    QuietMs,    \* MuseApprovals::kQuietMs
    SweepMs,    \* MuseApprovals::kSweepMs
    MaxStep,    \* bounds the state space: the clock's longest step
    MaxTime,    \* bounds the state space: the clock's end
    MaxN,       \* bounds the state space: decides in all
    Faults      \* the code's faults (MuseApprovals::Faults); {} is the code as shipped

ASSUME Cap \in Nat \ {0} /\ QuietMs \in Nat \ {0} /\ SweepMs \in Nat \ {0} /\ MaxStep \in Nat \ {0}
ASSUME Faults \subseteq {"no_dedupe", "no_forget", "evict_late", "no_sweep"}
ASSUME Order \in Seq(Approvals) /\ \A a \in Approvals : \E k \in 1..Len(Order) : Order[k] = a

None == -1      \* no time yet; no stage
Closed == -2    \* the approval was taken and closed

VARIABLES
    w,          \* the code's ledger (decided, deciding, n, sweeps, lastSweep, lastLine) and what its decides did:
                \* inflight (decides Muse has not answered), sentFor (each approval's requirement last decided and
                \* not since forgotten), dupes (a requirement decided again while still decided: history)
    now,        \* the injected clock
    open,       \* each approval's current requirement stage, None before it opens, Closed after
    waitFrom,   \* when it began waiting on a decision: opened, went on a stage, or its decide was refused
    asked,      \* Muse sent its approval/request for the current stage
    viewed,     \* Muse sent its approval/requested event for the current stage
    listing,    \* sweeps Muse has not answered: [id, at]
    owed        \* closed approvals whose approval/resolved has not come

vars == <<w, now, open, waitFrom, asked, viewed, listing, owed>>

Max(a, b) == IF a >= b THEN a ELSE b
Aps(s) == {s[k].ap : k \in 1..Len(s)}
Pos(s, a) == IF a \in Aps(s) THEN CHOOSE k \in 1..Len(s) : s[k].ap = a ELSE 0

\* While the ledger is at its capacity (past it, with the fault), its oldest entry goes.
Full(s) == IF "evict_late" \in Faults THEN Len(s) > Cap ELSE Len(s) >= Cap
RECURSIVE Evict(_)
Evict(s) == IF Len(s) > 0 /\ Full(s) THEN Evict(Tail(s)) ELSE s

\* MuseApprovals::decide: approval a at requirement r.
Decide(x, a, r) ==
    LET at == Pos(x.decided, a)
    IN IF "no_dedupe" \notin Faults /\ at # 0 /\ x.decided[at].req = r
       THEN x
       ELSE LET d1 == Evict(x.decided)
                j == Pos(d1, a)
                d2 == IF j # 0 THEN [d1 EXCEPT ![j].req = r] ELSE Append(d1, [ap |-> a, req |-> r])
                dropped == Aps(x.decided) \ Aps(d1)
                k == x.n + 1
            IN [x EXCEPT !.decided = d2,
                         !.deciding = Append(Evict(x.deciding), [id |-> k, ap |-> a]),
                         !.n = k,
                         !.inflight = x.inflight \cup {[id |-> k, ap |-> a, req |-> r]},
                         !.dupes = x.dupes \/ x.sentFor[a] = r,
                         !.sentFor = [b \in Approvals |-> IF b = a THEN r
                                                          ELSE IF b \in dropped THEN None ELSE x.sentFor[b]]]

RECURSIVE DecideRows(_, _)
DecideRows(x, rows) == IF rows = <<>> THEN x ELSE DecideRows(Decide(x, Head(rows).ap, Head(rows).req), Tail(rows))

\* MuseApprovals::on_line's start: every line from Muse is a line; the first starts the sweep's clock.
Line(x) == [x EXCEPT !.lastLine = now, !.lastSweep = IF x.lastSweep = None THEN now ELSE x.lastSweep]

Forget(x, a) == [x EXCEPT !.decided = SelectSeq(x.decided, LAMBDA e : e.ap # a), !.sentFor[a] = None]

Init ==
    /\ w = [decided |-> <<>>, deciding |-> <<>>, n |-> 0, sweeps |-> 0, lastSweep |-> None, lastLine |-> 0,
            inflight |-> {}, sentFor |-> [a \in Approvals |-> None], dupes |-> FALSE]
    /\ now = 0
    /\ open = [a \in Approvals |-> None]
    /\ waitFrom = [a \in Approvals |-> 0]
    /\ asked = [a \in Approvals |-> FALSE]
    /\ viewed = [a \in Approvals |-> FALSE]
    /\ listing = {}
    /\ owed = {}

\* Muse opens an approval, once the session is read; nothing is said yet.
Open(a) ==
    /\ open[a] = None /\ w.lastSweep # None
    /\ open' = [open EXCEPT ![a] = 0]
    /\ waitFrom' = [waitFrom EXCEPT ![a] = now]
    /\ asked' = [asked EXCEPT ![a] = FALSE]
    /\ viewed' = [viewed EXCEPT ![a] = FALSE]
    /\ UNCHANGED <<w, now, listing, owed>>

Ask(a) ==
    /\ open[a] \in Stages /\ ~asked[a]
    /\ asked' = [asked EXCEPT ![a] = TRUE]
    /\ w' = Decide(Line(w), a, open[a])
    /\ UNCHANGED <<now, open, waitFrom, viewed, listing, owed>>

View(a) ==
    /\ open[a] \in Stages /\ ~viewed[a]
    /\ viewed' = [viewed EXCEPT ![a] = TRUE]
    /\ w' = Decide(Line(w), a, open[a])
    /\ UNCHANGED <<now, open, waitFrom, asked, listing, owed>>

\* Muse takes a decide: the approval goes on to its next requirement, or closes.
Accept(m) ==
    /\ m \in w.inflight
    /\ w' = [Line(w) EXCEPT !.deciding = SelectSeq(w.deciding, LAMBDA e : e.id # m.id),
                            !.inflight = w.inflight \ {m}]
    /\ IF open[m.ap] = m.req
       THEN IF m.req + 1 \in Stages
            THEN /\ open' = [open EXCEPT ![m.ap] = m.req + 1]
                 /\ waitFrom' = [waitFrom EXCEPT ![m.ap] = now]
                 /\ asked' = [asked EXCEPT ![m.ap] = FALSE]
                 /\ viewed' = [viewed EXCEPT ![m.ap] = FALSE]
                 /\ owed' = owed
            ELSE /\ open' = [open EXCEPT ![m.ap] = Closed]
                 /\ owed' = owed \cup {m.ap}
                 /\ UNCHANGED <<waitFrom, asked, viewed>>
       ELSE UNCHANGED <<open, waitFrom, asked, viewed, owed>>
    /\ UNCHANGED <<now, listing>>

\* Muse refuses a decide nexus still knows: the approval waits again, and (as shipped) is forgotten.
Refuse(m) ==
    /\ m \in w.inflight /\ m.id \in {w.deciding[k].id : k \in 1..Len(w.deciding)}
    /\ LET x == [Line(w) EXCEPT !.deciding = SelectSeq(w.deciding, LAMBDA e : e.id # m.id),
                                !.inflight = w.inflight \ {m}]
       IN w' = IF "no_forget" \in Faults THEN x ELSE Forget(x, m.ap)
    /\ waitFrom' = IF open[m.ap] = m.req THEN [waitFrom EXCEPT ![m.ap] = now] ELSE waitFrom
    /\ UNCHANGED <<now, open, asked, viewed, listing, owed>>

Resolved(a) ==
    /\ a \in owed
    /\ owed' = owed \ {a}
    /\ w' = Forget(Line(w), a)
    /\ UNCHANGED <<now, open, waitFrom, asked, viewed, listing>>

\* A poll at now + d: MuseApprovals::tick.
Tick(d) ==
    /\ d \in 1..MaxStep /\ now + d <= MaxTime
    /\ LET t == now + d
           due == t - w.lastSweep >= SweepMs \/ t - Max(w.lastSweep, w.lastLine) >= QuietMs
       IN /\ now' = t
          /\ IF w.lastSweep = None
             THEN w' = [w EXCEPT !.lastSweep = t] /\ listing' = listing
             ELSE IF due /\ "no_sweep" \notin Faults
                  THEN /\ w' = [w EXCEPT !.sweeps = w.sweeps + 1, !.lastSweep = t]
                       /\ listing' = listing \cup {[id |-> w.sweeps + 1, at |-> t]}
                  ELSE UNCHANGED <<w, listing>>
    /\ UNCHANGED <<open, waitFrom, asked, viewed, owed>>

\* Muse answers a sweep with its pending approvals, in Order; each is decided unless it is already.
Rows == SelectSeq([k \in 1..Len(Order) |-> [ap |-> Order[k], req |-> open[Order[k]]]], LAMBDA e : e.req \in Stages)

AnswerListing(l) ==
    /\ l \in listing
    /\ listing' = listing \ {l}
    /\ w' = DecideRows(Line(w), Rows)
    /\ UNCHANGED <<now, open, waitFrom, asked, viewed, owed>>

Next ==
    \/ \E a \in Approvals : Open(a) \/ Ask(a) \/ View(a) \/ Resolved(a)
    \/ \E m \in w.inflight : Accept(m) \/ Refuse(m)
    \/ \E l \in listing : AnswerListing(l)
    \/ \E d \in 1..MaxStep : Tick(d)

Spec == Init /\ [][Next]_vars

\* The pending rows' order in the .cfg files (a .cfg cannot write a sequence): Order <- ModelOrder2 or ModelOrder3.
ModelOrder2 == <<"a1", "a2">>
ModelOrder3 == <<"a1", "a2", "a3">>

\* Bounds the state space.
Bounded == w.n <= MaxN

TypeOK ==
    /\ now \in Nat
    /\ \A a \in Approvals : open[a] \in Stages \cup {None, Closed}
    /\ owed \subseteq Approvals
    /\ \A k \in 1..Len(w.decided) : w.decided[k].ap \in Approvals /\ w.decided[k].req \in Stages
    /\ Cardinality(Aps(w.decided)) = Len(w.decided)

CapRespected == Len(w.decided) <= Cap /\ Len(w.deciding) <= Cap

NoRepeat == ~w.dupes

Live(a) == \E m \in w.inflight : m.ap = a /\ m.req = open[a]
Listed(a) == \E l \in listing : l.at >= waitFrom[a]
BoundedWait == \A a \in Approvals : open[a] \in Stages => Live(a) \/ Listed(a) \/ now - waitFrom[a] <= SweepMs

=============================================================================
