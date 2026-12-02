------------------------------- MODULE Renewal -------------------------------
(***************************************************************************)
(* The renewal of a verified Claude login (src/server/nexus-claude-auth,   *)
(* renew and access; docs/secrets.md "Renewing a Claude login"), at the    *)
(* level of its files: the store verified-claude.json, its temporary file  *)
(* .verified-claude.write (and the grant written in it), and the journal   *)
(* .verified-claude-renew: none, a directory with no record (partial), or  *)
(* a record of a grant in a phase: guard (at rest: it holds no grant, so   *)
(* an older helper reading it as its stage refuses), sending (a first      *)
(* request, its outcome unknown), resending (the one resend), revoked, or  *)
(* legacy (an older helper's stage, which holds the grant itself, or the   *)
(* grant its Claude CLI wrote back: got).                                  *)
(*                                                                         *)
(* One account. Grants are numbered in the order the provider mints them;  *)
(* grant g carries access token g and refresh token g. The provider        *)
(* rotates: a refresh with a live refresh token g mints the next grant,    *)
(* ends refresh token g and access token g; a refresh token it already     *)
(* took is reuse, which ends the whole login (every refresh token of it).  *)
(* Its answer can be lost on the way back.                                 *)
(*                                                                         *)
(* Renewers are runs of the server's renewer (two: the old and the new     *)
(* server across a swap, or after a restart). A run takes the account's    *)
(* lock for the whole renewal, reads the store and the journal, and if     *)
(* due connects, commits the journal, sends the refresh, reads the         *)
(* answer, saves the new grant (the temporary file, then the rename) and   *)
(* makes the journal the new grant's guard. A first request whose outcome  *)
(* is unknown (no answer read, or none saved) is sent once more by a later *)
(* run, journalled again first: the first may never have reached the       *)
(* provider, and giving up loses the login for certain. A resend is the    *)
(* last whatever its answer, but a grant (interrupted): after an unknown   *)
(* outcome a refresh token is sent once more and never a third time. A     *)
(* first request the provider refuses without spending it (429) is tried   *)
(* again as a first request. A run can be cut at every step: its lock goes *)
(* with it (flock), its memory too, and the files stay as they lie.        *)
(*                                                                         *)
(* An older helper (LegacyRun) is the helper of a build from before the    *)
(* server owned renewal, run by a driver adopted across a swap: on a       *)
(* driver's access to a grant near its end it renewed through the Claude   *)
(* CLI in the journal's directory, its stage, unless that stage is of the  *)
(* stored grant and holds no grant (it then refuses). Its CLI could spend  *)
(* the refresh token and never write the answer back (2026-12-01, 09:10).  *)
(* The behaviour starts at the renewer's first look (an account in use is  *)
(* looked at within a minute of the server starting), or before it, at an  *)
(* upgrade, with an older helper's stage left by a cut: untouched, spent   *)
(* with its answer lost, or spent with its answer written back. An older   *)
(* helper runs only after the first look (looked): before it, the old      *)
(* system is as it was, and nothing of the journal's can guard it.         *)
(*                                                                         *)
(* Drivers never renew: a turn starts on the stored access token (access,  *)
(* read-only, under the lock). The stored grant's age is fresh, due (past  *)
(* half its life) or ended (in its last minute, or past it). Time passes   *)
(* (Tick) only while the journal is the stored grant's: the renewer looks  *)
(* at each account in use every minute and repairs a stale journal, or an  *)
(* older helper's stage, long before half a token's life has passed; an  *)
(* older helper runs only on an account in use (it is a driver's).        *)
(*                                                                         *)
(* Fault names a reversed witness (models/witnesses/WRenewal*.cfg):        *)
(*   double-use       the helper before the journal: a run that finds its  *)
(*                    own unfinished renewal sends again, without end;     *)
(*                    rejected by PresentedAtMostTwice                     *)
(*   third-send       a resend whose outcome is unknown sent once more:    *)
(*                    rejected by PresentedAtMostTwice                     *)
(*   after-save       a run that resends the refresh token it read after   *)
(*                    it saved that token's successor: rejected by         *)
(*                    NeverAfterSuccessor                                  *)
(*   retry-lost       a lost answer taken as nothing sent: the journal     *)
(*                    made a guard, the refresh tried again without end;   *)
(*                    rejected by PresentedAtMostTwice                     *)
(*   under-turn       a renewal while a turn runs on the access token it   *)
(*                    ends (2026-11-30, #409): rejected by NoTurnBroken    *)
(*   use-before-save  a driver given the new grant before it is saved: a   *)
(*                    cut leaves the store older than the token in use;    *)
(*                    rejected by SavedNotOlder                            *)
(*   send-first       the journal written after the refresh is sent: a cut *)
(*                    between leaves none, without end; rejected by        *)
(*                    PresentedAtMostTwice                                 *)
(*   no-guard         the journal removed at rest (before the guard): an   *)
(*                    older helper renews beside the renewer, and its lost *)
(*                    answers are sent again; rejected by                  *)
(*                    PresentedAtMostTwice                                 *)
(*   refused-again    a resend refused for now (429) taken as nothing sent *)
(*                    (the journal back to a first request's), sent again  *)
(*                    without end: rejected by OneSendAfterUnknown         *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Procs,      \* the renewer runs that may overlap in time (each holds the lock in turn)
    MaxGrant,   \* how many grants the provider mints in a behaviour
    Fault       \* "none", or a reversed witness above

None == "none"
Grants == 1 .. MaxGrant
Ages == {"fresh", "due", "ended"}
Phases == {"guard", "sending", "resending", "revoked", "legacy"}
\* What a run's answer from the provider is, once read: a grant, the provider's refusal of a dead refresh token
\* (Dead), or its refusal that spent nothing (Busy: a 4xx, 429, 503); NoAnswer before one.
NoAnswer == 0
Dead == -1
Busy == -2
Answers == Busy .. MaxGrant
\* The journal: none, its directory with no record (partial), or its record (of a grant, in a phase).
J(st, of, phase) == [st |-> st, of |-> of, phase |-> phase, got |-> 0]
\* An older helper's stage of grant g whose Claude CLI wrote grant `got` back (0: none, or the grant itself).
JStage(g, got) == [st |-> "record", of |-> g, phase |-> "legacy", got |-> got]
JNone == J("none", 0, "none")
JPartial == J("partial", 0, "none")
Guard(g) == IF Fault = "no-guard" THEN JNone ELSE J("record", g, "guard")
Outcomes == {None, "renewed", "not-due", "deferred", "interrupted", "revoked", "token", "wait", "crash", "refused"}
PCs == {"idle", "locked", "journaling", "journaled", "sent", "replied", "written", "saved"}
Idle == [g |-> 0, answer |-> NoAnswer, forced |-> FALSE, re |-> FALSE]

VARIABLES
    store,      \* the grant in verified-claude.json
    age,        \* the stored grant's age
    tmp,        \* the grant in .verified-claude.write (0: none)
    journal,    \* JNone, JPartial, or J("record", grant, phase)
    live,       \* the provider: the refresh tokens it would take
    ended,      \* the provider: the access tokens it ended
    minted,     \* the provider: the last grant it minted
    presented,  \* ghost: each refresh token, how many times it reached the provider (or may have)
    again,      \* ghost: each refresh token, how many times it was sent (answered or not) after an unknown outcome
    late,       \* ghost: a refresh token was sent after its successor was saved
    looked,     \* ghost: the renewer has looked at the account (an older helper runs only after)
    lock,       \* the run holding the account's lock, or None
    pc,         \* each run's step
    mem,        \* each run's memory: the grant it read, the answer it read, asked now, a resend
    turn,       \* the grant whose access token a running turn holds (0: no turn)
    broken,     \* ghost: turns whose access token a renewal ended before its end
    cut,        \* ghost: the grants whose renewal was cut, or lost its answer, after its journal was committed
    out         \* the last run's outcome, or the last access's answer

vars == <<store, age, tmp, journal, live, ended, minted, presented, again, late, looked, lock, pc, mem, turn, broken,
          cut, out>>

\* At the start the journal is the stored grant's guard (the renewer has looked), or, at an upgrade, an older helper's
\* stage of it left by a cut: untouched (its CLI never reached the provider), spent with its answer lost, or spent
\* with its answer written back into the stage.
Init ==
    /\ store = 1 /\ age = "fresh" /\ tmp = 0 /\ late = FALSE
    /\ lock = None /\ pc = [p \in Procs |-> "idle"] /\ mem = [p \in Procs |-> Idle]
    /\ turn = 0 /\ broken = 0 /\ out = None /\ again = [g \in Grants |-> 0]
    /\ \/ /\ journal = Guard(1) /\ looked = TRUE /\ cut = {}
          /\ live = {1} /\ ended = {} /\ minted = 1 /\ presented = [g \in Grants |-> 0]
       \/ /\ journal = JStage(1, 0) /\ looked = FALSE /\ cut = {1}
          /\ live = {1} /\ ended = {} /\ minted = 1 /\ presented = [g \in Grants |-> 0]
       \/ /\ MaxGrant >= 2 /\ looked = FALSE /\ live = {2} /\ ended = {1} /\ minted = 2
          /\ presented = [g \in Grants |-> IF g = 1 THEN 1 ELSE 0]
          /\ \/ journal = JStage(1, 0) /\ cut = {1}
             \/ journal = JStage(1, 2) /\ cut = {}

Record(j) == j.st = "record"
Mine(j) == Record(j) /\ j.of = store
Stale == journal = JPartial \/ (Record(journal) /\ journal.of # store)
\* The temporary file holds a grant other than the stored one, and the journal says a request of the stored grant
\* was sent: the answer is on disk (a run cut after writing it), so the outcome is known.
Adoptable ==
    /\ Mine(journal)
    /\ \/ journal.phase \in {"sending", "resending", "legacy"} /\ tmp \notin {0, store}
       \/ journal.phase = "legacy" /\ journal.got \notin {0, store}
\* Due as `due` decides it: ended, whatever runs; due, or asked now (--now: a driver's token was refused while the
\* store holds a login), with no turn on the account (the server's --busy).
Due(p) == age = "ended" \/ ((age = "due" \/ mem[p].forced) /\ (turn = 0 \/ Fault = "under-turn"))

Release(p, o) == lock' = None /\ pc' = [pc EXCEPT ![p] = "idle"] /\ mem' = [mem EXCEPT ![p] = Idle] /\ out' = o
Provider == <<live, ended, minted, presented, again, late>>
Env == <<age, turn, broken, looked>>

\* ---- A run ----

\* Takes the lock and reads the store and the journal (step "lock"), asked to renew now or not; with no journal, it
\* first writes the stored grant's guard.
Lock(p) ==
    /\ lock = None /\ pc[p] = "idle"
    /\ lock' = p /\ pc' = [pc EXCEPT ![p] = "locked"]
    /\ \E f \in BOOLEAN : mem' = [mem EXCEPT ![p] = [Idle EXCEPT !.g = store, !.forced = f]]
    /\ journal' = IF journal = JNone THEN Guard(store) ELSE journal
    /\ out' = None /\ looked' = TRUE
    /\ UNCHANGED <<store, tmp, cut, age, turn, broken>> /\ UNCHANGED Provider

\* A journal of no grant now (cut before its record, or of a grant since replaced) becomes the stored grant's guard
\* (step "clear").
ClearStale(p) ==
    /\ pc[p] = "locked" /\ Stale
    /\ journal' = Guard(store) /\ out' = None
    /\ UNCHANGED <<store, tmp, lock, pc, mem, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The journal says the provider refused this grant's refresh token, or its one resend ended without a saved answer:
\* the run ends, sending nothing (done).
Held(p) ==
    /\ pc[p] = "locked" /\ Mine(journal) /\ ~Adoptable
    /\ \/ journal.phase = "revoked" /\ Fault # "double-use"
       \/ journal.phase = "resending" /\ Fault \notin {"double-use", "third-send"}
    /\ Release(p, IF journal.phase = "revoked" THEN "revoked" ELSE "interrupted")
    /\ UNCHANGED <<store, tmp, journal, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The answer of a cut run on disk (its temporary file), or the grant an older helper's Claude CLI wrote back into its
\* stage: kept, as a run's own answer (its save follows; step "store-written").
Adopt(p) ==
    /\ pc[p] = "locked" /\ Adoptable
    /\ LET a == IF tmp \notin {0, store} THEN tmp ELSE journal.got
       IN mem' = [mem EXCEPT ![p].answer = a] /\ tmp' = a       \* the save writes its temporary file first
    /\ pc' = [pc EXCEPT ![p] = "written"] /\ out' = None
    /\ UNCHANGED <<store, journal, lock, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* An older helper's stage of the stored grant, its outcome unknown: made this helper's journal of a first request,
\* its grant emptied, so that the older helper refuses (step "poison"; done, deferred: the resend is owed).
Poison(p) ==
    /\ pc[p] = "locked" /\ Mine(journal) /\ journal.phase = "legacy" /\ ~Adoptable
    /\ journal' = J("record", store, "sending")
    /\ Release(p, "deferred")
    /\ UNCHANGED <<store, tmp, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The run may send: the journal is the stored grant's guard (a first request), or of the stored grant's first request
\* whose outcome is unknown (the one resend).
First(p) == Mine(journal) /\ journal.phase = "guard"
Again(p) == Mine(journal) /\ ~Adoptable /\
            (journal.phase = "sending" \/ (Fault \in {"double-use", "third-send"} /\ journal.phase = "resending"))
CanSend(p) == journal = JNone \/ First(p) \/ Again(p)

NotDue(p) ==
    /\ pc[p] = "locked" /\ CanSend(p) /\ ~Due(p)
    /\ Release(p, "not-due")
    /\ UNCHANGED <<store, tmp, journal, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The connection is refused, a name does not resolve, TLS fails: no byte left (done, deferred).
NeverLeft(p) ==
    /\ pc[p] = "locked" /\ CanSend(p) /\ Due(p)
    /\ Release(p, "deferred")
    /\ UNCHANGED <<store, tmp, journal, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* Makes the journal's directory (step "journal-dir"; only where there is none: no-guard): a cut here leaves a
\* journal with no record, which the next run clears (nothing was sent).
JournalDir(p) ==
    /\ pc[p] = "locked" /\ journal = JNone /\ Due(p) /\ Fault # "send-first"
    /\ journal' = JPartial /\ pc' = [pc EXCEPT ![p] = "journaling"] /\ out' = None
    /\ UNCHANGED <<store, tmp, lock, mem, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* Commits the journal's record, durably, before any byte of the refresh leaves (step "journal"): sending for a first
\* request, resending for the one resend.
Journal(p) ==
    /\ \/ pc[p] = "journaling"
       \/ pc[p] = "locked" /\ (First(p) \/ (Fault = "double-use" /\ Again(p))) /\ Due(p) /\ Fault # "send-first"
    /\ journal' = J("record", store, "sending")
    /\ pc' = [pc EXCEPT ![p] = "journaled"] /\ out' = None
    /\ UNCHANGED <<store, tmp, lock, mem, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

ReJournal(p) ==
    /\ pc[p] = "locked" /\ Again(p) /\ Due(p) /\ Fault \notin {"send-first", "double-use"}
    /\ journal' = J("record", store, "resending")
    /\ mem' = [mem EXCEPT ![p].re = TRUE]
    /\ pc' = [pc EXCEPT ![p] = "journaled"] /\ out' = None
    /\ UNCHANGED <<store, tmp, lock, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The provider takes the refresh (step "send"): a live refresh token is spent and the next grant minted; the access
\* token it replaces ends (a turn running on it is broken, if that token had not ended already); a spent one is
\* reuse, and ends the login. Its answer is in flight.
Send(p) ==
    /\ \/ pc[p] = "journaled"
       \/ Fault = "send-first" /\ pc[p] = "locked" /\ CanSend(p) /\ Due(p)
    /\ LET g == mem[p].g IN
       /\ IF g \in live
          THEN /\ minted < MaxGrant
               /\ live' = (live \ {g}) \cup {minted + 1} /\ minted' = minted + 1 /\ ended' = ended \cup {g}
               /\ mem' = [mem EXCEPT ![p].answer = minted + 1]
               /\ broken' = IF turn = g /\ age # "ended" THEN broken + 1 ELSE broken
          ELSE /\ live' = {} /\ ended' = ended \cup (1 .. minted) /\ minted' = minted
               /\ mem' = [mem EXCEPT ![p].answer = Dead]
               /\ broken' = broken
       /\ presented' = [presented EXCEPT ![g] = @ + 1]
       /\ again' = IF g \in cut THEN [again EXCEPT ![g] = @ + 1] ELSE again
       /\ late' = (late \/ g < store)
    /\ pc' = [pc EXCEPT ![p] = "sent"] /\ out' = None
    /\ UNCHANGED <<store, age, tmp, journal, lock, turn, cut, looked>>

\* The provider answers, without spending it, that it will not take the refresh now (a 4xx, 429 or 503; step
\* "send", then "reply").
Refuse(p) ==
    /\ pc[p] = "journaled"
    /\ mem' = [mem EXCEPT ![p].answer = Busy]
    /\ again' = IF mem[p].g \in cut THEN [again EXCEPT ![mem[p].g] = @ + 1] ELSE again
    /\ pc' = [pc EXCEPT ![p] = "sent"] /\ out' = None
    /\ UNCHANGED <<store, age, tmp, journal, lock, turn, broken, cut, looked>>
    /\ UNCHANGED <<live, ended, minted, presented, late>>

\* The answer is read (step "reply").
Reply(p) ==
    /\ pc[p] = "sent"
    /\ pc' = [pc EXCEPT ![p] = "replied"] /\ out' = None
    /\ UNCHANGED <<store, tmp, journal, lock, mem, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* What an unknown outcome leaves: a first request, the resend owed (deferred); the resend, the end (interrupted).
Unknown(p) == IF mem[p].re THEN "interrupted" ELSE "deferred"

\* No whole answer is read: a timeout, a reset (step "lost"). The journal stays.
Lost(p) ==
    /\ pc[p] = "sent"
    /\ journal' = IF Fault = "retry-lost" THEN Guard(store) ELSE journal
    /\ cut' = cut \cup {mem[p].g}
    /\ Release(p, IF Fault = "retry-lost" THEN "deferred" ELSE Unknown(p))
    /\ UNCHANGED <<store, tmp>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* A grant: its temporary file written and synced (step "store-written"), then renamed over the store (step "save").
Write(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer \in Grants
    /\ tmp' = mem[p].answer /\ pc' = [pc EXCEPT ![p] = "written"] /\ out' = None
    /\ UNCHANGED <<store, journal, lock, mem, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* A reply whose refresh token is usable is saved, fresh: a reply short of a life or an access token is given a
\* short one (renewed again soon; never saved as ended, which an older helper would renew from while the journal is
\* still the old grant's).
Save(p) ==
    /\ pc[p] = "written"
    /\ store' = mem[p].answer /\ age' = "fresh" /\ tmp' = 0
    /\ pc' = [pc EXCEPT ![p] = "saved"] /\ out' = None
    /\ UNCHANGED <<journal, lock, mem, turn, broken, cut, looked>> /\ UNCHANGED Provider

\* Then the journal becomes the new grant's guard (step "clear"; done, renewed).
Renewed(p) ==
    /\ pc[p] = "saved" /\ Fault # "after-save"
    /\ journal' = Guard(store)
    /\ Release(p, "renewed")
    /\ UNCHANGED <<store, tmp, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* after-save: the run, its answer saved, sends the refresh token it read once more.
SendAfterSave(p) ==
    /\ Fault = "after-save" /\ pc[p] = "saved"
    /\ pc' = [pc EXCEPT ![p] = "journaled"] /\ out' = None
    /\ UNCHANGED <<store, tmp, journal, lock, mem, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* An answer that is not a usable grant (a 5xx but 503, a 200 with no usable refresh token): as a lost one, the
\* journal stays (done).
Unusable(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer \in Grants
    /\ cut' = cut \cup {mem[p].g}
    /\ Release(p, Unknown(p))
    /\ UNCHANGED <<store, tmp, journal>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The provider refused the refresh token as dead (invalid_grant; step "revoke"). A first request: the login ended,
\* the journal says so (revoked). The resend: the first had spent it; the journal stays (resending; interrupted).
Revoked(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer = Dead
    /\ journal' = IF mem[p].re THEN journal ELSE J("record", mem[p].g, "revoked")
    /\ Release(p, IF mem[p].re THEN "interrupted" ELSE "revoked")
    /\ UNCHANGED <<store, tmp, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* A first request the provider refused, spending nothing: the journal goes back to the guard (step "clear"; done,
\* deferred). refused-again: a refused resend taken so too, its journal back to a first request's.
Deferred(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer = Busy /\ (~mem[p].re \/ Fault = "refused-again")
    /\ journal' = IF mem[p].re THEN J("record", store, "sending") ELSE Guard(store)
    /\ Release(p, "deferred")
    /\ UNCHANGED <<store, tmp, cut>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The resend refused for now: the last send all the same; the journal stays (resending; done, interrupted).
RefusedResend(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer = Busy /\ mem[p].re /\ Fault # "refused-again"
    /\ cut' = cut \cup {mem[p].g}
    /\ Release(p, "interrupted")
    /\ UNCHANGED <<store, tmp, journal>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* The run is cut: its lock and memory go; the files stay as they lie. Cut after its answer was written, the answer
\* is on disk (Adopt), so it is no unknown outcome.
Crash(p) ==
    /\ pc[p] # "idle"
    /\ cut' = IF pc[p] \in {"journaled", "sent", "replied"} THEN cut \cup {mem[p].g} ELSE cut
    /\ Release(p, "crash")
    /\ UNCHANGED <<store, tmp, journal>> /\ UNCHANGED Provider /\ UNCHANGED Env

\* ---- Around it ----

\* The stored grant ages (time passes), while the journal is the stored grant's and not an older helper's stage (the
\* renewer's minute repairs either; see above).
Tick ==
    /\ age # "ended" /\ ~Stale /\ ~(Mine(journal) /\ journal.phase = "legacy")
    /\ age' = IF age = "fresh" THEN "due" ELSE "ended"
    /\ out' = None
    /\ UNCHANGED <<store, tmp, journal, lock, pc, mem, turn, broken, cut, looked>> /\ UNCHANGED Provider

\* A driver asks for access (under the lock, reading only): the stored token while it has life left, else why not.
Access ==
    /\ lock = None
    /\ out' = IF age # "ended" THEN "token"
              ELSE IF Mine(journal) /\ journal.phase = "revoked" THEN "revoked"
              ELSE IF Mine(journal) /\ journal.phase = "resending" THEN "interrupted"
              ELSE "wait"
    /\ UNCHANGED <<store, age, tmp, journal, lock, pc, mem, turn, broken, cut, looked>> /\ UNCHANGED Provider

\* An older helper, on a driver's access to the stored grant near its end, with no turn running: refuses at the
\* stored grant's guard or journal (its stage holds no grant); else it stages the stored grant (clearing a stage of
\* another) and its Claude CLI sends the refresh: the answer saved (the stage removed), the answer never written
\* back (the stage removed, as it did on 2026-12-01), or the helper cut mid-run (the stage left, of the stored grant).
LegacyRun ==
    /\ lock = None /\ turn = 0 /\ age = "ended" /\ looked
    /\ IF Mine(journal) /\ journal.phase \in {"guard", "sending", "resending", "revoked"}
       THEN /\ out' = "refused"
            /\ UNCHANGED <<store, age, tmp, journal, live, ended, minted, presented, again, late, cut>>
       ELSE LET g == store IN
            /\ presented' = [presented EXCEPT ![g] = @ + 1] /\ late' = late
            /\ again' = IF g \in cut THEN [again EXCEPT ![g] = @ + 1] ELSE again
            /\ out' = None
            /\ IF g \in live
               THEN /\ minted < MaxGrant
                    /\ live' = (live \ {g}) \cup {minted + 1} /\ minted' = minted + 1 /\ ended' = ended \cup {g}
                    /\ \/ store' = minted + 1 /\ age' = "fresh" /\ journal' = JNone /\ cut' = cut
                       \/ store' = store /\ age' = age /\ journal' = JNone /\ cut' = cut \cup {g}
                       \/ store' = store /\ age' = age /\ journal' = JStage(g, 0) /\ cut' = cut \cup {g}
               ELSE /\ live' = {} /\ ended' = ended \cup (1 .. minted) /\ minted' = minted
                    /\ store' = store /\ age' = age /\ cut' = cut \cup {g}
                    /\ journal' \in {JNone, JStage(g, 0)}
            /\ tmp' = tmp
    /\ UNCHANGED <<lock, pc, mem, turn, broken, looked>>

\* A turn starts on the token access gave (the server marks the account busy first).
TurnStart ==
    /\ turn = 0 /\ lock = None /\ age # "ended"
    /\ turn' = store /\ out' = "token"
    /\ UNCHANGED <<store, age, tmp, journal, lock, pc, mem, broken, cut, looked>> /\ UNCHANGED Provider

\* use-before-save: a driver handed the answer a run holds, before it is saved.
TurnEarly(p) ==
    /\ Fault = "use-before-save" /\ turn = 0 /\ pc[p] \in {"replied", "written"} /\ mem[p].answer \in Grants
    /\ turn' = mem[p].answer /\ out' = "token"
    /\ UNCHANGED <<store, age, tmp, journal, lock, pc, mem, broken, cut, looked>> /\ UNCHANGED Provider

\* The person signs in again (enroll): a new login, saved, and the journal made its guard; the sign-in's save replaces
\* any temporary file a cut run left.
SignIn ==
    /\ lock = None /\ minted < MaxGrant
    /\ store' = minted + 1 /\ minted' = minted + 1 /\ live' = live \cup {minted + 1} /\ age' = "fresh"
    /\ journal' = Guard(minted + 1) /\ out' = None /\ tmp' = 0 /\ looked' = TRUE
    /\ UNCHANGED <<ended, presented, again, late, lock, pc, mem, turn, broken, cut>>

TurnEnd ==
    /\ turn # 0 /\ turn' = 0 /\ out' = None
    /\ UNCHANGED <<store, age, tmp, journal, lock, pc, mem, broken, cut, looked>> /\ UNCHANGED Provider

Run(p) == Lock(p) \/ ClearStale(p) \/ Held(p) \/ Adopt(p) \/ Poison(p) \/ NotDue(p) \/ NeverLeft(p)
          \/ JournalDir(p) \/ Journal(p) \/ ReJournal(p) \/ Send(p) \/ Refuse(p) \/ Reply(p) \/ Lost(p) \/ Write(p)
          \/ Save(p) \/ Renewed(p) \/ SendAfterSave(p) \/ Unusable(p) \/ Revoked(p) \/ Deferred(p)
          \/ RefusedResend(p) \/ Crash(p)
          \/ TurnEarly(p)

Next == (\E p \in Procs : Run(p)) \/ Tick \/ Access \/ LegacyRun \/ TurnStart \/ TurnEnd \/ SignIn

Spec == Init /\ [][Next]_vars

\* ---- Properties ----

TypeOK ==
    /\ store \in Grants /\ age \in Ages /\ tmp \in 0 .. MaxGrant
    /\ journal \in {JNone, JPartial} \cup {J("record", g, ph) : g \in Grants, ph \in Phases}
                   \cup {JStage(g, h) : g \in Grants, h \in 0 .. MaxGrant}
    /\ live \subseteq Grants /\ ended \subseteq Grants /\ minted \in Grants /\ presented \in [Grants -> Nat]
    /\ again \in [Grants -> Nat] /\ late \in BOOLEAN /\ looked \in BOOLEAN /\ lock \in Procs \cup {None} /\ pc \in [Procs -> PCs]
    /\ mem \in [Procs -> [g : 0 .. MaxGrant, answer : Answers, forced : BOOLEAN, re : BOOLEAN]]
    /\ turn \in 0 .. MaxGrant /\ broken \in Nat /\ cut \subseteq Grants /\ out \in Outcomes

\* A refresh token reaches the provider at most twice: its request, and the one resend after an unknown outcome.
PresentedAtMostTwice == \A g \in Grants : presented[g] <= 2

\* After an unknown outcome a refresh token is sent once more, whatever answers it, and never a third time.
OneSendAfterUnknown == \A g \in Grants : again[g] <= 1

\* No refresh token is sent after its successor was saved.
NeverAfterSuccessor == ~late

\* A token in use was saved first, and the store is never older than it.
SavedNotOlder == turn <= store

\* No renewal ends the access token a running turn holds before that token's end.
NoTurnBroken == broken = 0

\* Only the run holding the lock is past its lock step.
OneRenewer == \A p \in Procs : pc[p] # "idle" => lock = p

\* Revoked only by the provider's word: the stored refresh token is dead.
RevokedTrue == Mine(journal) /\ journal.phase = "revoked" => store \notin live

\* The account is held (interrupted) only for a grant whose request was cut, or lost its answer, after its journal
\* was committed: the one window in which nexus cannot know whether the refresh token was spent. A cut anywhere else
\* leaves the account renewable.
HeldOnlyAfterTheWindow ==
    Mine(journal) /\ journal.phase \in {"sending", "resending"} /\ lock = None /\ ~Adoptable => store \in cut

\* A renewal never moves the store back.
StoreGrows == [][store' >= store]_vars

=============================================================================
