----------------------------- MODULE UsageBook -----------------------------
(***************************************************************************)
(* Usage per account, kept in memory and in the store                     *)
(* (app/drivers/usage_book.h; swap row 2.11). One account's quota windows *)
(* and fallback credits, and one session's own token count on it, as      *)
(* v1.0.80 kept them in memory (src/sync/hub.cpp Hub::reportQuota,        *)
(* setVerifiedQuota, reportAnswered, the friends line's credits left;     *)
(* src/server/supervisor.cpp sessionUsage_), and the store's copy v2      *)
(* writes so that they survive a restart.                                 *)
(*                                                                         *)
(* Windows: 0 is the usage-limit mark; 1 the weekly window, 2 the weekly  *)
(* Fable window, 3 the short window, 4 another Fable window. The code's   *)
(* bound is 16 windows an account; the model's is Cap (3), with the same *)
(* arithmetic: a window kept is always updated, a new one only below Cap. *)
(* An account billed by API key keeps no window (ReportApi).              *)
(*                                                                         *)
(* Each step is one driver event: memory changes, then one flush, which   *)
(* commits only when a number changed (wrote). A reading that repeats a   *)
(* percentage moves only its time, kept in memory (stale) and written     *)
(* with the next real change. The store therefore holds memory's numbers  *)
(* after every step; a restart reads them back.                           *)
(*                                                                         *)
(* Bug names a broken variant, each refused by an invariant (witnesses/): *)
(*   "keepmark"    a reading under 100% leaves the mark   MarkGoesOnRelief *)
(*   "nocap"       windows past the bound                 CapRespected     *)
(*   "restartwipe" a restart forgets the book (v1)        Durable          *)
(*   "doublecount" a done adds to reported totals         NoDoubleCount    *)
(*   "writetime"   a reading's time alone commits         CommitOnlyOnChange *)
(*   "apiwindows"  an API-billed account keeps windows    NoApiWindows     *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS Cap, Pcts, Toks, MaxTok, MaxRestarts, Bug

None == 1000           \* no reading kept for the window
Mark == 0
Windows == 0..4
Fable == {2, 4}        \* the windows for one model ("Fable"); the others are for every model
Queries == {"fable", "other"}

VARIABLES win, fb, tok, saw, total, stale, restarts, last

vars == <<win, fb, tok, saw, total, stale, restarts, last>>

NoWindows == [w \in Windows |-> None]
Held(w2) == {w \in Windows : w2[w] # None}

\* Hub::reportQuota: a reading under 100% of a real window takes the mark away; a window kept is updated, a new one
\* only while fewer than Cap are kept.
Relieved(w2, w, p) == IF w # Mark /\ p < 100 /\ Bug # "keepmark" THEN [w2 EXCEPT ![Mark] = None] ELSE w2
Fits(w2, w, p) == LET c == Relieved(w2, w, p) IN c[w] # None \/ Cardinality(Held(c)) < Cap
Put(w2, w, p) == LET c == Relieved(w2, w, p) IN
                 IF c[w] # None \/ Cardinality(Held(c)) < Cap \/ Bug = "nocap" THEN [c EXCEPT ![w] = p] ELSE c
Drop(w2, w) == [w2 EXCEPT ![w] = None]
\* Hub::setVerifiedQuota's window(): a reading is put, none drops the window.
SetOrDrop(w2, w, v) == IF v = None THEN Drop(w2, w) ELSE Put(w2, w, v)

Quiet == [op |-> "", w |-> 0, p |-> 0, fit |-> TRUE, before |-> NoWindows, wrote |-> FALSE, changed |-> FALSE]

Min(S) == CHOOSE x \in S : \A y \in S : x <= y
\* The friends line's credits left for a model (src/sync/hub.cpp:1357-1369), as usage_least_left; None for none.
Left(w2, f, q) ==
    LET apply == {w \in Held(w2) \ {Mark} : w \notin Fable \/ q = "fable"}
    IN IF f THEN None
       ELSE IF w2[Mark] # None THEN 0
       ELSE IF apply = {} THEN None
       ELSE Min({100 - (IF w2[w] > 100 THEN 100 ELSE w2[w]) : w \in apply})

\* One driver event: memory becomes the new numbers, then the flush. `again`: a reading repeated a kept percentage.
Commit(l, nwin, nfb, ntok, nsaw, ntotal, again) ==
    LET changed == <<nwin, nfb, ntok, nsaw>> # <<win, fb, tok, saw>>
        wrote == changed \/ (Bug = "writetime" /\ (stale \/ again))
    IN /\ win' = nwin /\ fb' = nfb /\ tok' = ntok /\ saw' = nsaw /\ total' = ntotal
       /\ stale' = IF wrote THEN FALSE ELSE (stale \/ again)
       /\ last' = [l EXCEPT !.wrote = wrote, !.changed = changed]
       /\ UNCHANGED restarts

TypeOK ==
    /\ win \in [Windows -> Pcts \cup {None}]
    /\ fb \in BOOLEAN
    /\ tok \in 0..MaxTok
    /\ saw \in BOOLEAN
    /\ total \in 0..MaxTok
    /\ stale \in BOOLEAN
    /\ restarts \in 0..MaxRestarts

Init ==
    /\ win = NoWindows /\ fb = FALSE /\ tok = 0 /\ saw = FALSE /\ total = 0 /\ stale = FALSE
    /\ restarts = 0
    /\ last = Quiet

\* A reading of a subscription's window.
Report(w, p) ==
    /\ w \in Windows \ {Mark}
    /\ Commit([Quiet EXCEPT !.op = "report", !.w = w, !.p = p, !.fit = Fits(win, w, p)],
              Put(win, w, p), fb, tok, saw, total, win[w] = p)

\* The same reading of an API-billed account: no included usage, nothing kept (v1 hub.cpp:3853).
ReportApi(w, p) ==
    /\ w \in Windows
    /\ Commit([Quiet EXCEPT !.op = "api", !.w = w, !.p = p, !.before = win],
              IF Bug = "apiwindows" THEN Put(win, w, p) ELSE win, fb, tok, saw, total, FALSE)

\* A usage-limit stop: the mark at 100%.
Limit == Commit([Quiet EXCEPT !.op = "limit"], Put(win, Mark, 100), fb, tok, saw, total, win[Mark] = 100)

\* Hub::reportAnswered: a turn answered with no error takes the mark away.
Answered == Commit([Quiet EXCEPT !.op = "answered"], Drop(win, Mark), fb, tok, saw, total, FALSE)

\* Hub::setVerifiedQuota: weekly, Fable and short, in that order, and the fallback credits.
Verified(a, b, c, f) ==
    Commit([Quiet EXCEPT !.op = "verified"], SetOrDrop(SetOrDrop(SetOrDrop(win, 1, a), 2, b), 3, c), f, tok, saw,
           total, (a # None /\ win[1] = a) \/ (b # None /\ win[2] = b) \/ (c # None /\ win[3] = c))

\* The account's login went.
Forget == Commit([Quiet EXCEPT !.op = "forget"], NoWindows, FALSE, tok, saw, total, FALSE)

\* The harness reports the session's own totals: they replace the count.
SessUsage(n) == Commit([Quiet EXCEPT !.op = "usage"], win, fb, n, TRUE, n, FALSE)

\* A turn's done (or one prompt's count): added only while the harness never reported totals.
Done(n) ==
    /\ tok + n <= MaxTok
    /\ Commit([Quiet EXCEPT !.op = "done"], win, fb, IF saw /\ Bug # "doublecount" THEN tok ELSE tok + n, saw, total,
              FALSE)

\* /clear: the session's usage starts again.
Clear == Commit([Quiet EXCEPT !.op = "clear"], win, fb, 0, FALSE, 0, FALSE)

\* The server stops and opens again on the same store: memory is what the store holds, every time read again.
Restart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ IF Bug = "restartwipe"
          THEN win' = NoWindows /\ fb' = FALSE /\ tok' = 0 /\ saw' = FALSE /\ total' = 0
          ELSE UNCHANGED <<win, fb, tok, saw, total>>
    /\ stale' = FALSE
    /\ last' = [Quiet EXCEPT !.op = "restart", !.before = win]

Next ==
    \/ \E w \in Windows \ {Mark}, p \in Pcts : Report(w, p)
    \/ \E w \in Windows, p \in Pcts : ReportApi(w, p)
    \/ Limit
    \/ Answered
    \/ \E a, b, c \in Pcts \cup {None}, f \in BOOLEAN : Verified(a, b, c, f)
    \/ Forget
    \/ \E n \in Toks : SessUsage(n)
    \/ \E n \in Toks : Done(n)
    \/ Clear
    \/ Restart

Spec == Init /\ [][Next]_vars

\* ---- Invariants ----

\* Never more windows than the bound.
CapRespected == Cardinality(Held(win)) <= Cap

\* A reading under 100% of a real window leaves no usage-limit mark (v1: "it showed 0% left forever").
MarkGoesOnRelief == (last.op = "report" /\ last.p < 100) => win[Mark] = None

\* A reading that fits is kept as read.
ReportKept == (last.op = "report" /\ last.fit) => win[last.w] = last.p

\* An API-billed account keeps nothing of a reading.
NoApiWindows == last.op = "api" => win = last.before

\* A restart keeps the book.
Durable == last.op = "restart" => win = last.before

\* Reported totals are never added to.
NoDoubleCount == saw => tok = total

\* A driver event commits exactly when a number changed: never for a reading's time alone, never misses a change.
CommitOnlyOnChange == last.wrote = last.changed
=============================================================================
