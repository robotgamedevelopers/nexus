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
(* Logins (v1 Hub::take, hub.cpp:3757-3778 sameLogin): the engine hands   *)
(* the book accounts.json's login for the account (SetKnown, kept in      *)
(* memory as known, gone at a restart). Readings carry the login they     *)
(* were made under (login, 0 unknown), written with them; a SetKnown with *)
(* another login forgets them, an unknown one takes the new login.        *)
(*                                                                         *)
(* Grok's live counts (live, memory only): response_completed adds to     *)
(* them (Live); the turn's done replaces them with its summary, or, with  *)
(* none (n = 0), they stand as the turn's count (v1 commit_live_tokens,   *)
(* finalize_live_tokens).                                                 *)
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
(*   "ignorelogin" another login keeps the old readings   Durable          *)
(*   "summaryadds" a summary adds to the live counts      LiveReplaced     *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS Cap, Pcts, Toks, MaxTok, MaxRestarts, Logins, Bug

None == 1000           \* no reading kept for the window
Mark == 0
Windows == 0..4
Fable == {2, 4}        \* the windows for one model ("Fable"); the others are for every model
Queries == {"fable", "other"}

VARIABLES win, fb, tok, saw, total, stale, restarts, last, login, known, live

vars == <<win, fb, tok, saw, total, stale, restarts, last, login, known, live>>

NoLogin == 0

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

Quiet == [op |-> "", w |-> 0, p |-> 0, fit |-> TRUE, before |-> NoWindows, wrote |-> FALSE, changed |-> FALSE,
          l |-> NoLogin, blogin |-> NoLogin, n |-> 0, btok |-> 0, blive |-> 0]

\* What the store holds of the account: nothing for a record with no window and no credits (it is erased).
Kept(w2, f, lg) == IF w2 = NoWindows /\ ~f THEN <<NoWindows, FALSE, NoLogin>> ELSE <<w2, f, lg>>
\* The login an account step writes its record under: accounts.json's, once the engine has given it.
Under == IF known # NoLogin THEN known ELSE login

Min(S) == CHOOSE x \in S : \A y \in S : x <= y
\* The friends line's credits left for a model (src/sync/hub.cpp:1357-1369), as usage_least_left; None for none.
Left(w2, f, q) ==
    LET apply == {w \in Held(w2) \ {Mark} : w \notin Fable \/ q = "fable"}
    IN IF f THEN None
       ELSE IF w2[Mark] # None THEN 0
       ELSE IF apply = {} THEN None
       ELSE Min({100 - (IF w2[w] > 100 THEN 100 ELSE w2[w]) : w \in apply})

\* One driver event: memory becomes the new numbers, then the flush. `again`: a reading repeated a kept percentage.
CommitAll(l, nwin, nfb, ntok, nsaw, ntotal, again, nlogin, nknown, nlive) ==
    LET changed == <<Kept(nwin, nfb, nlogin), ntok, nsaw>> # <<Kept(win, fb, login), tok, saw>>
        wrote == changed \/ (Bug = "writetime" /\ (stale \/ again))
    IN /\ win' = nwin /\ fb' = nfb /\ tok' = ntok /\ saw' = nsaw /\ total' = ntotal
       /\ login' = nlogin /\ known' = nknown /\ live' = nlive
       /\ stale' = IF wrote THEN FALSE ELSE (stale \/ again)
       /\ last' = [l EXCEPT !.wrote = wrote, !.changed = changed, !.blogin = Kept(win, fb, login)[3], !.btok = tok,
                              !.blive = live]
       /\ UNCHANGED restarts
\* A step on the account: its record is made under accounts.json's login.
Commit(l, nwin, nfb, ntok, nsaw, ntotal, again) ==
    CommitAll(l, nwin, nfb, ntok, nsaw, ntotal, again, Under, known, live)
\* A step that leaves the account's login as it is.
CommitSame(l, nwin, nfb, ntok, nsaw, ntotal, again) ==
    CommitAll(l, nwin, nfb, ntok, nsaw, ntotal, again, login, known, live)

TypeOK ==
    /\ win \in [Windows -> Pcts \cup {None}]
    /\ fb \in BOOLEAN
    /\ tok \in 0..MaxTok
    /\ saw \in BOOLEAN
    /\ total \in 0..MaxTok
    /\ stale \in BOOLEAN
    /\ restarts \in 0..MaxRestarts
    /\ login \in Logins \cup {NoLogin}
    /\ known \in Logins \cup {NoLogin}
    /\ live \in 0..MaxTok

Init ==
    /\ win = NoWindows /\ fb = FALSE /\ tok = 0 /\ saw = FALSE /\ total = 0 /\ stale = FALSE
    /\ restarts = 0
    /\ last = Quiet
    /\ login = NoLogin /\ known = NoLogin /\ live = 0

\* A reading of a subscription's window.
Report(w, p) ==
    /\ w \in Windows \ {Mark}
    /\ Commit([Quiet EXCEPT !.op = "report", !.w = w, !.p = p, !.fit = Fits(win, w, p)],
              Put(win, w, p), fb, tok, saw, total, win[w] = p)

\* The same reading of an API-billed account: no included usage, nothing kept (v1 hub.cpp:3853).
ReportApi(w, p) ==
    /\ w \in Windows
    /\ CommitSame([Quiet EXCEPT !.op = "api", !.w = w, !.p = p, !.before = win],
                  IF Bug = "apiwindows" THEN Put(win, w, p) ELSE win, fb, tok, saw, total, FALSE)

\* A usage-limit stop: the mark at 100%.
Limit == Commit([Quiet EXCEPT !.op = "limit"], Put(win, Mark, 100), fb, tok, saw, total, win[Mark] = 100)

\* Hub::reportAnswered: a turn answered with no error takes the mark away.
Answered == CommitSame([Quiet EXCEPT !.op = "answered"], Drop(win, Mark), fb, tok, saw, total, FALSE)

\* Hub::setVerifiedQuota: weekly, Fable and short, in that order, and the fallback credits.
Verified(a, b, c, f) ==
    Commit([Quiet EXCEPT !.op = "verified"], SetOrDrop(SetOrDrop(SetOrDrop(win, 1, a), 2, b), 3, c), f, tok, saw,
           total, (a # None /\ win[1] = a) \/ (b # None /\ win[2] = b) \/ (c # None /\ win[3] = c))

\* The account's login went.
Forget == CommitAll([Quiet EXCEPT !.op = "forget"], NoWindows, FALSE, tok, saw, total, FALSE, NoLogin, known, live)

\* accounts.json names the account under login l: readings under another login go (sameLogin); unknown ones take it.
SetKnown(l) ==
    /\ l \in Logins
    /\ LET other == login # NoLogin /\ login # l /\ Bug # "ignorelogin"
       IN CommitAll([Quiet EXCEPT !.op = "setknown", !.l = l],
                    IF other THEN NoWindows ELSE win, IF other THEN FALSE ELSE fb, tok, saw, total, FALSE,
                    IF other THEN NoLogin ELSE l, l, live)

\* The harness reports the session's own totals: they replace the count.
SessUsage(n) == CommitSame([Quiet EXCEPT !.op = "usage"], win, fb, n, TRUE, n, FALSE)

\* Grok's response_completed: live counts, in memory only, until the turn's done.
Live(n) ==
    /\ live + n <= MaxTok
    /\ CommitAll([Quiet EXCEPT !.op = "live", !.n = n], win, fb, tok, saw, total, FALSE, login, known, live + n)

\* A turn's done (or one prompt's count) n, 0 for none: it replaces the live counts, or with none they stand; added
\* only while the harness never reported totals.
Counted(n) == IF n > 0 THEN (IF Bug = "summaryadds" THEN n + live ELSE n) ELSE live
Done(n) ==
    /\ tok + Counted(n) <= MaxTok
    /\ CommitAll([Quiet EXCEPT !.op = "done", !.n = n], win, fb,
                 IF saw /\ Bug # "doublecount" THEN tok ELSE tok + Counted(n), saw, total, FALSE, login, known, 0)

\* /clear: the session's usage starts again.
Clear == CommitAll([Quiet EXCEPT !.op = "clear"], win, fb, 0, FALSE, 0, FALSE, login, known, 0)

\* The server stops and opens again on the same store: memory is what the store holds, every time read again.
Restart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ IF Bug = "restartwipe"
          THEN win' = NoWindows /\ fb' = FALSE /\ tok' = 0 /\ saw' = FALSE /\ total' = 0
          ELSE UNCHANGED <<win, fb, tok, saw, total>>
    /\ stale' = FALSE
    /\ login' = IF Bug = "restartwipe" THEN NoLogin ELSE Kept(win, fb, login)[3]
    /\ known' = NoLogin
    /\ live' = 0
    /\ last' = [Quiet EXCEPT !.op = "restart", !.before = win, !.blogin = Kept(win, fb, login)[3]]

Next ==
    \/ \E w \in Windows \ {Mark}, p \in Pcts : Report(w, p)
    \/ \E w \in Windows, p \in Pcts : ReportApi(w, p)
    \/ Limit
    \/ Answered
    \/ \E a, b, c \in Pcts \cup {None}, f \in BOOLEAN : Verified(a, b, c, f)
    \/ Forget
    \/ \E l \in Logins : SetKnown(l)
    \/ \E n \in Toks : SessUsage(n)
    \/ \E n \in Toks : Live(n)
    \/ \E n \in Toks \cup {0} : Done(n)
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

\* A restart keeps the book, and readings are kept only under the login they were made under.
Durable ==
    /\ last.op = "restart" => win = last.before /\ Kept(win, fb, login)[3] = last.blogin
    /\ (last.op = "setknown" /\ last.blogin # NoLogin /\ last.blogin # last.l) => win = NoWindows /\ ~fb

\* The turn's summary replaces its live counts; with none, they are the turn's count.
LiveReplaced ==
    (last.op = "done" /\ ~saw) => tok = last.btok + (IF last.n > 0 THEN last.n ELSE last.blive)

\* Reported totals are never added to.
NoDoubleCount == saw => tok = total

\* A driver event commits exactly when a number changed: never for a reading's time alone, never misses a change.
CommitOnlyOnChange == last.wrote = last.changed
=============================================================================
