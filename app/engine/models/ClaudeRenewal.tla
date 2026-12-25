---------------------------- MODULE ClaudeRenewal ----------------------------
(***************************************************************************)
(* The renewal of a Claude account's verified sign-in: runs of             *)
(* app/engine/claude_renewer.cpp renew_claude_sign_in, claude_access and   *)
(* store_claude_sign_in, over the one record the vault holds. v1.0.80's    *)
(* models/Renewal.tla is the specification; what differs is the store: the *)
(* journal is a member of the record, so the grant and its journal change  *)
(* in one durable write, and there is no temporary file, no guard and no   *)
(* older helper.                                                           *)
(*                                                                         *)
(* One account. Grants are numbered in the order the provider mints them;  *)
(* grant g carries access token g and refresh token g. The provider        *)
(* rotates: a refresh with a live refresh token mints the next grant and   *)
(* ends the refresh token and the access token it replaces; one it already *)
(* took is reuse, which ends the whole login. Its answer can be lost.      *)
(*                                                                         *)
(* Procs are runs that may overlap: two jobs, or the old and the new       *)
(* server across an upgrade. A run holds the account's lock to its end; a  *)
(* cut ends the lock and the run's memory, and the record stays as it is.  *)
(*                                                                         *)
(* The stored access token's age is fresh, due (past half its life) or     *)
(* ended (in its last minute, or past it). turn is the grant whose access  *)
(* token running work holds; a run is told of it (busy) as it starts.      *)
(*                                                                         *)
(* Fault names a reversed witness (witnesses/WClaudeRenewal*.cfg):         *)
(*   send-first       the request sent before the journal is stored        *)
(*   third-send       a resend whose outcome is unknown sent once more     *)
(*   retry-lost       a lost answer taken for nothing sent                 *)
(*   refused-again    a refused resend taken for a first request           *)
(*   under-turn       a renewal while work runs on the token it ends       *)
(*   use-before-save  a start given the new grant before it is stored      *)
(*   no-lock          two servers renewing one grant at once               *)
(*   journal-first    an answer's save that ends the journal before the    *)
(*                    grant is stored (two writes for one)                 *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Procs,
    MaxGrant,
    Fault

None == "none"
Grants == 1 .. MaxGrant
Ages == {"fresh", "due", "ended"}
Phases == {"rest", "sending", "resending", "revoked"}
\* What a run read of the provider's answer: a grant, its refusal of a dead refresh token (Dead), or its refusal
\* that spent nothing (Busy: another 4xx, 429, 503). NoAnswer before one.
NoAnswer == 0
Dead == -1
Busy == -2
Answers == Busy .. MaxGrant
Outcomes == {None, "renewed", "not-due", "deferred", "interrupted", "revoked", "token", "wait", "sign-in", "crash"}
PCs == {"idle", "locked", "journaled", "sent", "replied", "half", "saved"}
Idle == [g |-> 0, phase |-> "rest", age |-> "fresh", answer |-> NoAnswer, busy |-> FALSE, forced |-> FALSE]

VARIABLES
    store,      \* the grant in the record
    phase,      \* the record's journal
    age,        \* the stored access token's age
    live,       \* the provider: the refresh tokens it would take
    minted,     \* the provider: the last grant it minted
    lock,       \* the runs holding the account's lock (at most one, but for no-lock)
    pc, mem,    \* each run's step, and what it holds in memory
    turn,       \* the grant whose access token running work holds (0: none)
    out,        \* the last run's outcome, or the last start's answer
    presented,  \* ghost: how many times each refresh token reached the provider
    again,      \* ghost: how many times each was sent after an outcome that was not known
    unsure,     \* ghost: the grants whose request was cut, or whose answer was lost, after the journal was stored
    gone,       \* ghost: the grants the provider ended of its own accord
    late,       \* ghost: a refresh token was sent after its successor was stored
    broken      \* ghost: work whose access token a renewal ended before that token's end

vars == <<store, phase, age, live, minted, lock, pc, mem, turn, out, presented, again, unsure, gone, late, broken>>
record == <<store, phase, age>>
provider == <<live, minted, presented, again, gone, late, broken>>

Init ==
    /\ store = 1 /\ phase = "rest" /\ age = "fresh" /\ live = {1} /\ minted = 1 /\ lock = {}
    /\ pc = [p \in Procs |-> "idle"] /\ mem = [p \in Procs |-> Idle] /\ turn = 0 /\ out = None
    /\ presented = [g \in Grants |-> 0] /\ again = [g \in Grants |-> 0] /\ unsure = {} /\ gone = {} /\ late = FALSE /\ broken = 0

Release(p, o) == lock' = lock \ {p} /\ pc' = [pc EXCEPT ![p] = "idle"] /\ mem' = [mem EXCEPT ![p] = Idle] /\ out' = o

\* ---- A run ----

\* Takes the lock and reads the record (step "lock"). busy is what the loop said as it asked: whether work runs.
Lock(p, forced) ==
    /\ pc[p] = "idle" /\ (lock = {} \/ Fault = "no-lock")
    /\ lock' = lock \cup {p} /\ pc' = [pc EXCEPT ![p] = "locked"] /\ out' = None
    /\ mem' = [mem EXCEPT ![p] = [Idle EXCEPT !.g = store, !.phase = phase, !.age = age, !.busy = (turn # 0),
                                                 !.forced = forced]]
    /\ UNCHANGED <<record, provider, turn, unsure>>

Resend(p) == mem[p].phase = "sending" \/ (Fault = "third-send" /\ mem[p].phase = "resending")

\* The journal says no more is to be sent.
Held(p) ==
    /\ pc[p] = "locked"
    /\ mem[p].phase = "revoked" \/ (mem[p].phase = "resending" /\ Fault # "third-send")
    /\ Release(p, IF mem[p].phase = "revoked" THEN "revoked" ELSE "interrupted")
    /\ UNCHANGED <<record, provider, turn, unsure>>

MaySend(p) == pc[p] = "locked" /\ (mem[p].phase = "rest" \/ Resend(p))
Due(p) == mem[p].age = "ended" \/ ((mem[p].age = "due" \/ mem[p].forced) /\ (~mem[p].busy \/ Fault = "under-turn"))

NotDue(p) == MaySend(p) /\ ~Due(p) /\ Release(p, "not-due") /\ UNCHANGED <<record, provider, turn, unsure>>

\* No connection, a failed handshake, a certificate or a key exchange refused, a cancel, or a journal that could not
\* be stored: no byte left. A journal write that failed and is on the disk all the same (its directory not synced) is
\* taken back; when that fails too, or the server ends first, it stays, and is what a later run goes by.
NeverLeft(p) ==
    /\ MaySend(p) /\ Due(p) /\ Release(p, "deferred")
    /\ phase' \in {phase, IF Resend(p) THEN "resending" ELSE "sending"}
    /\ unsure' = IF phase' = phase THEN unsure ELSE unsure \cup {mem[p].g}
    /\ UNCHANGED <<store, age, provider, turn>>

\* The journal, durably, after the connection is checked and before any byte (step "journal").
Journal(p) ==
    /\ MaySend(p) /\ Due(p) /\ Fault # "send-first"
    /\ phase' = IF Resend(p) THEN "resending" ELSE "sending"
    /\ pc' = [pc EXCEPT ![p] = "journaled"] /\ out' = None
    /\ UNCHANGED <<store, age, lock, mem, provider, turn, unsure>>

Sending(p) == pc[p] = "journaled" \/ (Fault = "send-first" /\ MaySend(p) /\ Due(p))
Counted(p) == again' = IF mem[p].g \in unsure THEN [again EXCEPT ![mem[p].g] = @ + 1] ELSE again

\* The provider takes the request: a live refresh token mints the next grant; a spent one ends the login.
Send(p) ==
    /\ Sending(p)
    /\ LET g == mem[p].g IN
       /\ IF g \in live
          THEN /\ minted < MaxGrant
               /\ live' = (live \ {g}) \cup {minted + 1} /\ minted' = minted + 1
               /\ mem' = [mem EXCEPT ![p].answer = minted + 1]
               /\ broken' = IF turn = g /\ age # "ended" THEN 1 ELSE broken
          ELSE /\ live' = {} /\ mem' = [mem EXCEPT ![p].answer = Dead] /\ UNCHANGED <<minted, broken>>
       /\ presented' = [presented EXCEPT ![g] = @ + 1]
       /\ late' = (late \/ g < store)
    /\ Counted(p)
    /\ pc' = [pc EXCEPT ![p] = "sent"] /\ out' = None
    /\ UNCHANGED <<record, lock, turn, unsure, gone>>

\* The provider answers that it will not take the refresh now: nothing is spent.
Refuse(p) ==
    /\ Sending(p) /\ Counted(p)
    /\ mem' = [mem EXCEPT ![p].answer = Busy] /\ pc' = [pc EXCEPT ![p] = "sent"] /\ out' = None
    /\ UNCHANGED <<record, live, minted, presented, gone, late, broken, lock, turn, unsure>>

\* The whole answer is read (step "reply").
Reply(p) ==
    /\ pc[p] = "sent" /\ pc' = [pc EXCEPT ![p] = "replied"] /\ out' = None
    /\ UNCHANGED <<record, provider, lock, mem, turn, unsure>>

Unknown(p) == IF mem[p].phase = "rest" THEN "deferred" ELSE "interrupted"

\* No whole answer (step "lost"), or one that cannot be used, or a grant that could not be stored: the journal stays.
Lost(p) ==
    /\ pc[p] = "sent" \/ (pc[p] = "replied" /\ mem[p].answer \in Grants)
    /\ phase' = IF Fault = "retry-lost" THEN "rest" ELSE phase
    /\ unsure' = unsure \cup {mem[p].g}
    /\ Release(p, Unknown(p))
    /\ UNCHANGED <<store, age, provider, turn>>

\* The grant stored, at rest, in one write (step "save"). journal-first: the journal ended by a write of its own.
Save(p) ==
    /\ mem[p].answer \in Grants
    /\ \/ pc[p] = "replied" /\ Fault = "journal-first" /\ phase' = "rest" /\ pc' = [pc EXCEPT ![p] = "half"]
          /\ UNCHANGED <<store, age>>
       \/ pc[p] = (IF Fault = "journal-first" THEN "half" ELSE "replied")
          /\ store' = mem[p].answer /\ phase' = "rest" /\ age' = "fresh" /\ pc' = [pc EXCEPT ![p] = "saved"]
    /\ out' = None
    /\ UNCHANGED <<provider, lock, mem, turn, unsure>>

Renewed(p) == pc[p] = "saved" /\ Release(p, "renewed") /\ UNCHANGED <<record, provider, turn, unsure>>

\* The refresh token refused as dead. A first request: the login has ended (step "revoke"); when that cannot be stored
\* the journal still says "sending". The resend: the first had spent it, and the journal stays.
Revoked(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer = Dead
    /\ phase' \in (IF mem[p].phase = "rest" THEN {"revoked", phase} ELSE {phase})
    /\ unsure' = IF phase' = "sending" THEN unsure \cup {mem[p].g} ELSE unsure
    /\ Release(p, IF mem[p].phase = "rest" THEN "revoked" ELSE "interrupted")
    /\ UNCHANGED <<store, age, provider, turn>>

\* Refused for now. A first request: at rest again (step "clear"), or, when that cannot be stored, still "sending" and
\* so owed only the resend. The resend: the last send all the same.
Refused(p) ==
    /\ pc[p] = "replied" /\ mem[p].answer = Busy
    /\ IF mem[p].phase = "rest"
       THEN /\ phase' \in {"rest", phase}
            /\ unsure' = IF phase' = "rest" THEN unsure ELSE unsure \cup {mem[p].g}
            /\ Release(p, "deferred")
       ELSE /\ phase' = IF Fault = "refused-again" THEN "sending" ELSE phase
            /\ unsure' = unsure
            /\ Release(p, IF Fault = "refused-again" THEN "deferred" ELSE "interrupted")
    /\ UNCHANGED <<store, age, provider, turn>>

\* The server ends at any step.
Crash(p) ==
    /\ pc[p] # "idle"
    /\ unsure' = IF pc[p] \in {"journaled", "sent", "replied", "half"} THEN unsure \cup {mem[p].g} ELSE unsure
    /\ Release(p, "crash")
    /\ UNCHANGED <<record, provider, turn>>

\* ---- Around it ----

Tick ==
    /\ age # "ended" /\ out' = None
    /\ age' = IF age = "fresh" THEN "due" ELSE "ended"
    /\ UNCHANGED <<store, phase, provider, lock, pc, mem, turn, unsure>>

\* What a start may have (claude_access), and the start with it. The engine asks only while no run of its own is on
\* the account (claude_renewals.h), so work never starts on a token a run is about to end.
Answer == IF age # "ended" THEN "token" ELSE IF phase \in {"revoked", "resending"} THEN "sign-in" ELSE "wait"
Start ==
    /\ turn = 0 /\ lock = {}
    /\ out' = Answer /\ turn' = IF Answer = "token" THEN store ELSE 0
    /\ UNCHANGED <<record, provider, lock, pc, mem, unsure>>

StartEarly(p) ==
    /\ Fault = "use-before-save" /\ turn = 0 /\ pc[p] = "replied" /\ mem[p].answer \in Grants
    /\ turn' = mem[p].answer /\ out' = "token"
    /\ UNCHANGED <<record, provider, lock, pc, mem, unsure>>

End == turn # 0 /\ turn' = 0 /\ out' = None /\ UNCHANGED <<record, provider, lock, pc, mem, unsure>>

\* The person signs in: a new login, stored at rest under the same lock.
SignIn ==
    /\ lock = {} /\ minted < MaxGrant
    /\ minted' = minted + 1 /\ live' = live \cup {minted + 1}
    /\ store' = minted + 1 /\ phase' = "rest" /\ age' = "fresh" /\ out' = None
    /\ UNCHANGED <<presented, again, gone, late, broken, lock, pc, mem, turn, unsure>>

\* The provider ends the login of its own accord (a password changed, a session closed on its site).
ProviderEnds ==
    /\ live # {} /\ live' = {} /\ gone' = gone \cup live /\ out' = None
    /\ UNCHANGED <<record, minted, presented, again, late, broken, lock, pc, mem, turn, unsure>>

Run(p) == (\E f \in BOOLEAN : Lock(p, f)) \/ Held(p) \/ NotDue(p) \/ NeverLeft(p) \/ Journal(p) \/ Send(p) \/ Refuse(p)
          \/ Reply(p) \/ Lost(p) \/ Save(p) \/ Renewed(p) \/ Revoked(p) \/ Refused(p) \/ Crash(p) \/ StartEarly(p)
Next == (\E p \in Procs : Run(p)) \/ Tick \/ Start \/ End \/ SignIn \/ ProviderEnds
Spec == Init /\ [][Next]_vars

\* ---- Properties ----

TypeOK ==
    /\ store \in Grants /\ phase \in Phases /\ age \in Ages /\ live \subseteq Grants /\ minted \in Grants
    /\ lock \subseteq Procs /\ pc \in [Procs -> PCs] /\ turn \in 0 .. MaxGrant /\ out \in Outcomes
    /\ mem \in [Procs -> [g : 0 .. MaxGrant, phase : Phases, age : Ages, answer : Answers, busy : BOOLEAN, forced : BOOLEAN]]
    /\ presented \in [Grants -> Nat] /\ again \in [Grants -> Nat] /\ unsure \subseteq Grants /\ gone \subseteq Grants
    /\ late \in BOOLEAN /\ broken \in 0 .. 1

\* A refresh token reaches the provider at most twice: its request, and the one resend.
PresentedAtMostTwice == \A g \in Grants : presented[g] <= 2
\* After an outcome that is not known it is sent once more, whatever answers, and never a third time.
OneSendAfterUnknown == \A g \in Grants : again[g] <= 1
NeverAfterSuccessor == ~late
\* A token in use was stored first.
StoredBeforeUse == turn <= store
\* No renewal ends an access token that running work holds before that token's end.
NoWorkBroken == broken = 0
OneRenewer == Cardinality(lock) <= 1
\* The record says the login ended only when the provider said so.
RevokedTrue == phase = "revoked" => store \notin live
\* An account is held for a request whose outcome is not known, and for nothing else: a cut anywhere but between the
\* journal and the save leaves it renewable.
HeldOnlyAfterTheWindow == phase \in {"sending", "resending"} /\ lock = {} => store \in unsure
\* Whatever the record holds at rest with no run on it, the provider still takes, unless the login ended elsewhere.
RestIsLive == phase = "rest" /\ lock = {} => store \in live \cup gone
StoreGrows == [][store' >= store]_store
=============================================================================
