---------------------------- MODULE EnrollJournal ----------------------------
(***************************************************************************)
(* The enrollment helper's journal (drivers/rpc/nexus_rpc/enroll.py:       *)
(* prepare, recover, sweep_stages, staging_directory, Login.commit), the   *)
(* part of an abandoned or interrupted sign-in of Codex, Antigravity, Grok *)
(* or Muse that lives on the account's disk. One helper runs at a time per *)
(* account (enrollment_lock). It first finishes or abandons what a helper  *)
(* before it left (recover), then signs in into a staging directory of its *)
(* own, never into the account's login. Once the vendor's login is there,  *)
(* it writes a journal record (_publish: the login before, the new one and *)
(* the stage), moves the new login over the account's (promote) only while *)
(* the account's is still the one before, writes the receipt and drops the *)
(* record (store_receipt), and removes the stage. A helper that ends       *)
(* without a login (the person never finished, cancelled, closed the page, *)
(* the deadline, the runner's SIGTERM) removes its stage on its way out.   *)
(* One that is killed (SIGKILL after the runner's grace, a crash, a power  *)
(* loss) runs nothing more: what it left is the next helper's to settle.   *)
(*                                                                         *)
(* The account's own login can change under a helper: the vendor's CLI     *)
(* renews it in a chat (Renew), or the person signs out (SignOut).         *)
(*                                                                         *)
(* State (as it lies on the disk, plus the one helper's place):            *)
(*   home     the account's login: 0 none, else the grant's number         *)
(*   receipt  the enrollment receipt is there                              *)
(*   pending  the journal record, or NoPending                             *)
(*   stage    each staging directory: Absent, 0 (made, no login yet), or   *)
(*            the grant the vendor wrote into it                           *)
(*   pc, at, cur, prior, rm   the helper: where it is, which recover call  *)
(*            (at a start or in its commit), its stage, the login before,  *)
(*            the stage it is about to remove                              *)
(*   next, made   the next grant's number and the next stage's             *)
(*   op       the last step's name (the trace binds it)                    *)
(*                                                                         *)
(* Properties (docs/secrets.md "Sign-in"; an abandoned flow leaves the     *)
(* account's login as it was, and a later sign-in works):                  *)
(*   NoStageLeak       a login starts with no stage left by an earlier     *)
(*                     helper but the one the journal names                *)
(*   PendingResolved   a login starts with no journal record, so its own   *)
(*                     _publish can never be refused by a stale one        *)
(*   NeverOverwriteNewer  a login is moved over the account's only while   *)
(*                     the account's is the one the record says was there  *)
(*   ReceiptTruthful   the receipt is written only over a login            *)
(*                                                                         *)
(* Fault names a reversed witness (models/witnesses/WEnroll*.cfg):         *)
(*   "no-sweep"      the helper before 2026-12-01: nothing removes a stage *)
(*                   a killed helper left; NoStageLeak must fail           *)
(*   "keep-pending"  an abandon that leaves the record; PendingResolved    *)
(*                   must fail                                             *)
(*   "unchecked"     a promote that does not compare the account's login   *)
(*                   with the record's; NeverOverwriteNewer must fail      *)
(*                                                                         *)
(* EnrollJournalTrace.tla binds the code: drivers/rpc/enroll_walk.py walks *)
(* the real helper's functions over a real directory.                      *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS MaxGrant, MaxStage, Fault

Stages == 1..MaxStage
Grants == 1..MaxGrant
Absent == -1
NoPending == [prior |-> 0, stamp |-> 0, stage |-> 0]
Places == {"off", "rec", "rm-done", "rm-ab", "true", "false", "fresh", "vendor", "granted", "unstage", "end"}

VARIABLES home, receipt, pending, stage, pc, at, cur, prior, rm, next, made, op
vars == <<home, receipt, pending, stage, pc, at, cur, prior, rm, next, made, op>>

Init ==
    /\ home = 0 /\ receipt = FALSE /\ pending = NoPending /\ stage = [s \in Stages |-> Absent]
    /\ pc = "off" /\ at = "start" /\ cur = 0 /\ prior = 0 /\ rm = 0 /\ next = 1 /\ made = 0 /\ op = "init"

Staged(p) == p.stage # 0 /\ stage[p.stage] # Absent
\* recover's abandon: the record cannot be finished (enroll.py recover, `abandon`)
Abandon(p) == home # p.stamp /\ (~Staged(p) \/ home # p.prior \/ stage[p.stage] # p.stamp)
\* a stage no journal record names
Stale(s) == stage[s] # Absent /\ (pending = NoPending \/ s # pending.stage)

\* A helper starts (the runner started it for a flow a window claimed) and takes the account's lock.
Begin ==
    /\ pc = "off" /\ pc' = "rec" /\ at' = "start" /\ op' = "begin"
    /\ UNCHANGED <<home, receipt, pending, stage, cur, prior, rm, next, made>>

\* recover: the record's login moved over the account's (a rename: the stage is left without it).
Promote ==
    /\ pc = "rec" /\ pending # NoPending /\ home # pending.stamp /\ Staged(pending)
    /\ (home = pending.prior \/ Fault = "unchecked") /\ stage[pending.stage] = pending.stamp
    /\ home' = pending.stamp /\ stage' = [stage EXCEPT ![pending.stage] = 0] /\ op' = "promote"
    /\ UNCHANGED <<receipt, pending, pc, at, cur, prior, rm, next, made>>

\* recover: the account holds the record's login: the receipt, and the record dropped.
Receipt ==
    /\ pc = "rec" /\ pending # NoPending /\ home = pending.stamp
    /\ receipt' = TRUE /\ pending' = NoPending /\ rm' = pending.stage
    /\ pc' = (IF Staged(pending) THEN "rm-done" ELSE "true") /\ op' = "receipt"
    /\ UNCHANGED <<home, stage, at, cur, prior, next, made>>

\* recover: the record cannot be finished: it is dropped (_forget), its stage after it.
Forget ==
    /\ pc = "rec" /\ pending # NoPending /\ Abandon(pending)
    /\ pending' = (IF Fault = "keep-pending" THEN pending ELSE NoPending) /\ rm' = pending.stage
    /\ pc' = (IF Staged(pending) THEN "rm-ab" ELSE "false") /\ op' = "forget"
    /\ UNCHANGED <<home, receipt, stage, at, cur, prior, next, made>>

\* A stage removed: the finished record's, the abandoned record's, this helper's own on its way out, or a stale one
\* before a login (sweep_stages).
RmStage ==
    \/ /\ pc \in {"rm-done", "rm-ab"} /\ stage' = [stage EXCEPT ![rm] = Absent]
       /\ pc' = (IF pc = "rm-done" THEN "true" ELSE "false") /\ rm' = 0
       /\ UNCHANGED <<home, receipt, pending, at, cur, prior, next, made>>
    \/ /\ pc = "unstage" /\ stage[cur] # Absent /\ (pending = NoPending \/ pending.stage # cur)
       /\ stage' = [stage EXCEPT ![cur] = Absent] /\ pc' = "end"
       /\ UNCHANGED <<home, receipt, pending, at, cur, prior, rm, next, made>>
    \/ /\ pc = "fresh" /\ Fault # "no-sweep" /\ \E s \in Stages : Stale(s) /\ stage' = [stage EXCEPT ![s] = Absent]
       /\ UNCHANGED <<home, receipt, pending, pc, at, cur, prior, rm, next, made>>

RmStep == RmStage /\ op' = "rmstage"

\* recover returns: True (finished) or False. At a start: an account enrolled already is done; else a login follows.
\* In a commit: the helper ends either way, its stage cleaned up on its way out.
Recovered ==
    /\ \/ pc \in {"true", "false"}
       \/ pc = "rec" /\ pending = NoPending
    /\ pc' = IF at = "commit" THEN "unstage"
             ELSE IF pc = "true" \/ receipt THEN "off" ELSE "fresh"
    /\ op' = "recovered"
    /\ UNCHANGED <<home, receipt, pending, stage, at, cur, prior, rm, next, made>>

\* staged_login: a new stage. The helper sweeps every stale one first (sweep_stages): only none left may it make one.
MakeStage ==
    /\ pc = "fresh" /\ made < MaxStage
    /\ (Fault = "no-sweep" \/ \A s \in Stages : ~Stale(s))
    /\ made' = made + 1 /\ cur' = made + 1 /\ stage' = [stage EXCEPT ![made + 1] = 0] /\ prior' = home
    /\ pc' = "vendor" /\ op' = "stage"
    /\ UNCHANGED <<home, receipt, pending, at, rm, next>>

\* The vendor's CLI wrote its login into the stage, and ended well.
Grant ==
    /\ pc = "vendor" /\ next <= MaxGrant
    /\ stage' = [stage EXCEPT ![cur] = next] /\ next' = next + 1 /\ pc' = "granted" /\ op' = "grant"
    /\ UNCHANGED <<home, receipt, pending, at, cur, prior, rm, made>>

\* The login ends with nothing to commit: the person never finished, declined, cancelled, closed the page or window;
\* the deadline; the runner's SIGTERM (enroll.py terminate). The helper unwinds: its stage goes unless journalled.
Cancel ==
    /\ pc \in {"vendor", "granted"} /\ pc' = "unstage" /\ op' = "cancel"
    /\ UNCHANGED <<home, receipt, pending, stage, at, cur, prior, rm, next, made>>

\* Login.commit: the record written (_publish), then recover on it.
Publish ==
    /\ pc = "granted" /\ pending = NoPending
    /\ pending' = [prior |-> prior, stamp |-> stage[cur], stage |-> cur] /\ pc' = "rec" /\ at' = "commit"
    /\ op' = "publish"
    /\ UNCHANGED <<home, receipt, stage, cur, prior, rm, next, made>>

\* _publish refused: another record is pending. The login fails; the helper unwinds.
Refused ==
    /\ pc = "granted" /\ pending # NoPending /\ pc' = "unstage" /\ op' = "refused"
    /\ UNCHANGED <<home, receipt, pending, stage, at, cur, prior, rm, next, made>>

\* The helper has ended.
End ==
    /\ \/ pc = "end"
       \/ pc = "unstage" /\ ~(stage[cur] # Absent /\ (pending = NoPending \/ pending.stage # cur))
    /\ pc' = "off" /\ cur' = 0 /\ op' = "end"
    /\ UNCHANGED <<home, receipt, pending, stage, at, prior, rm, next, made>>

\* The helper is killed: nothing of its own runs after (SIGKILL, a crash, a power loss).
Crash ==
    /\ pc # "off" /\ pc' = "off" /\ cur' = 0 /\ rm' = 0 /\ op' = "crash"
    /\ UNCHANGED <<home, receipt, pending, stage, at, prior, next, made>>

\* The vendor's CLI renews the account's own login in a chat: a new grant in place of the one there.
Renew ==
    /\ home # 0 /\ next <= MaxGrant /\ home' = next /\ next' = next + 1 /\ op' = "renew"
    /\ UNCHANGED <<receipt, pending, stage, pc, at, cur, prior, rm, made>>

\* The person signs the account out while no helper runs: its login and its receipt go.
SignOut ==
    /\ pc = "off" /\ receipt /\ home' = 0 /\ receipt' = FALSE /\ op' = "signout"
    /\ UNCHANGED <<pending, stage, pc, at, cur, prior, rm, next, made>>

\* A chat refuses the login (account_runtime.remove_receipt_if_current): the receipt goes, and any record with it, so
\* that a crashed recovery never brings the refused login back. The login itself stays where it is.
Revoke ==
    /\ receipt /\ receipt' = FALSE /\ pending' = NoPending /\ op' = "revoke"
    /\ UNCHANGED <<home, stage, pc, at, cur, prior, rm, next, made>>

Next == Begin \/ Promote \/ Receipt \/ Forget \/ RmStep \/ Recovered \/ MakeStage \/ Grant \/ Cancel \/ Publish
        \/ Refused \/ End \/ Crash \/ Renew \/ SignOut \/ Revoke

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ home \in 0..MaxGrant /\ receipt \in BOOLEAN
    /\ pending \in [prior : 0..MaxGrant, stamp : 0..MaxGrant, stage : 0..MaxStage]
    /\ stage \in [Stages -> {Absent} \cup 0..MaxGrant] /\ pc \in Places /\ at \in {"start", "commit"}
    /\ cur \in 0..MaxStage /\ prior \in 0..MaxGrant /\ rm \in 0..MaxStage /\ next \in 1..MaxGrant + 1
    /\ made \in 0..MaxStage

NoStageLeak == pc = "vendor" => \A s \in Stages : stage[s] # Absent => s = cur \/ ~Stale(s)
PendingResolved == pc = "vendor" => pending = NoPending
ReceiptTruthful == receipt => home # 0
NeverOverwriteNewer == [][op' = "promote" => home = pending.prior]_vars
=============================================================================
