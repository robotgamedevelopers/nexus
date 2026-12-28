---------------------------- MODULE LoginJournal ----------------------------
(***************************************************************************)
(* An account's home while its vendor signs it in (app/signin/login_home.h *)
(* LoginHome), as it lies on the disk. v1.0.80's models/EnrollJournal.tla, *)
(* without its receipt (v2 keeps none) and with the vendor's word on a new *)
(* login (Muse's subscription) as a phase of the record.                   *)
(*                                                                         *)
(* One run at a time per home (open's lock). It first finishes or gives up *)
(* what a run before it left (settle), then signs in into a directory of   *)
(* its own, the stage. Once a login is there it writes the record: the     *)
(* login before, the new one and the stage (publish); asks the vendor, for *)
(* a vendor that can say (confirming, then approved); moves the new login  *)
(* over the old one (promote): in its own run over whatever is there, as   *)
(* the person signed in just now; by a later run only while the old one is *)
(* still the one the record names. Then it drops the record (forget) and   *)
(* removes the stage. A run                                                *)
(* that ends without a login removes its stage. A run that is killed does  *)
(* nothing more: what it left is the next one's to settle. The vendor's    *)
(* program in a chat may renew the account's own login at any time (Renew).*)
(*                                                                         *)
(* Every action but Begin, Granted, Asked, Unsure, End, Crash and Renew is *)
(* one change of the disk by the code. It looks at the old login and then  *)
(* renames over it: a renewal between the two is lost, as in v1; the model *)
(* takes the two as one step.                                              *)
(*                                                                         *)
(*   home    the login that is there: 0 none, else its number              *)
(*   rec     the record, or NoRec                                          *)
(*   stage   each stage: Absent, 0 (no login yet), or the login in it      *)
(*   pc, at  the run: where it is; settling a "start" or its own "commit"  *)
(*   cur, prior, rm   its stage, the login before, the stage being removed *)
(*   done    it ended with the account signed in                           *)
(*                                                                         *)
(* Fault names a reversed witness: "no-sweep" leaves a killed run's stage; *)
(* "keep-record" gives up without dropping the record; "unchecked" moves a *)
(* login over one that is newer; "unconfirmed" moves one the vendor has    *)
(* not confirmed.                                                          *)
(*                                                                         *)
(* LoginJournalTrace.tla binds the code: tests/login_journal_walk.cpp.     *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS MaxGrant, MaxStage, Confirms, Fault

Stages == 1..MaxStage
Absent == -1
NoRec == [prior |-> 0, stamp |-> 0, stage |-> 0, conf |-> FALSE]
Places == {"off", "settle", "drop", "sweep", "vendor", "unstage", "over"}

VARIABLES home, rec, stage, pc, at, cur, prior, rm, done, next, made, op
vars == <<home, rec, stage, pc, at, cur, prior, rm, done, next, made, op>>

Init ==
    /\ home = 0 /\ rec = NoRec /\ stage = [s \in Stages |-> Absent] /\ pc = "off" /\ at = "start"
    /\ cur = 0 /\ prior = 0 /\ rm = 0 /\ done = FALSE /\ next = 1 /\ made = 0 /\ op = "init"

Staged == rec.stage # 0 /\ stage[rec.stage] # Absent
\* what a killed run left gives way to a login that is newer; in its own run, the person signed in just now
Newer == at = "start" /\ home # rec.prior
\* the record cannot be finished: its stage is gone, or a login is not the one it names
Lost == IF rec.conf THEN ~Staged \/ Newer \/ stage[rec.stage] = 0
        ELSE home # rec.stamp /\ (~Staged \/ Newer \/ stage[rec.stage] # rec.stamp)
Stale(s) == stage[s] # Absent /\ (rec = NoRec \/ s # rec.stage)
\* where a settled record leads: a start that finished one is over, any other goes on to sweep and sign in; a commit is over
After(d) == IF at = "commit" THEN "unstage" ELSE IF d THEN "over" ELSE "sweep"

Begin ==
    /\ pc = "off" /\ pc' = (IF rec = NoRec THEN "sweep" ELSE "settle") /\ at' = "start" /\ done' = FALSE /\ op' = "begin"
    /\ UNCHANGED <<home, rec, stage, cur, prior, rm, next, made>>

\* Asking the vendor about the login may renew it, in its stage: the record then names a login that is gone.
Asked ==
    /\ pc = "settle" /\ rec.conf /\ ~Lost /\ next <= MaxGrant
    /\ stage' = [stage EXCEPT ![rec.stage] = next] /\ next' = next + 1 /\ op' = "asked"
    /\ UNCHANGED <<home, rec, pc, at, cur, prior, rm, done, made>>

\* The vendor says the login is good. The record is written again, approved, for the login that is in the stage now.
Approve ==
    /\ pc = "settle" /\ rec.conf /\ ~Lost
    /\ rec' = [rec EXCEPT !.conf = FALSE, !.stamp = stage[rec.stage]]
    /\ op' = "publish" /\ UNCHANGED <<home, stage, pc, at, cur, prior, rm, done, next, made>>

Promote ==
    /\ pc = "settle" /\ rec # NoRec /\ (~rec.conf \/ Fault = "unconfirmed") /\ home # rec.stamp /\ Staged
    /\ (~Newer \/ Fault = "unchecked") /\ stage[rec.stage] = rec.stamp
    /\ home' = rec.stamp /\ stage' = [stage EXCEPT ![rec.stage] = 0] /\ rec' = [rec EXCEPT !.conf = FALSE] /\ op' = "promote"
    /\ UNCHANGED <<pc, at, cur, prior, rm, done, next, made>>

\* The record is dropped: finished, for the account holds its login; or given up, for it cannot be, the vendor said no,
\* or, at a start, could not be asked again.
Forget ==
    /\ pc = "settle" /\ rec # NoRec
    /\ LET finished == ~rec.conf /\ home = rec.stamp IN
       /\ finished \/ Lost \/ rec.conf
       /\ rec' = (IF ~finished /\ Fault = "keep-record" THEN rec ELSE NoRec)
       /\ done' = finished /\ rm' = (IF Staged THEN rec.stage ELSE 0)
       /\ pc' = (IF Staged THEN "drop" ELSE After(finished))
    /\ op' = "forget" /\ UNCHANGED <<home, stage, at, cur, prior, next, made>>

RmStage ==
    /\ \/ pc = "drop" /\ stage' = [stage EXCEPT ![rm] = Absent] /\ pc' = After(done) /\ rm' = 0
       \/ pc = "sweep" /\ Fault # "no-sweep" /\ UNCHANGED <<pc, rm>>
          /\ \E s \in Stages : Stale(s) /\ stage' = [stage EXCEPT ![s] = Absent]
       \/ pc = "unstage" /\ Stale(cur) /\ stage' = [stage EXCEPT ![cur] = Absent] /\ pc' = "over" /\ UNCHANGED rm
    /\ op' = "rmstage" /\ UNCHANGED <<home, rec, at, cur, prior, done, next, made>>

MakeStage ==
    /\ pc = "sweep" /\ made < MaxStage /\ (Fault = "no-sweep" \/ \A s \in Stages : ~Stale(s))
    /\ made' = made + 1 /\ cur' = made + 1 /\ stage' = [stage EXCEPT ![made + 1] = 0] /\ prior' = home
    /\ pc' = "vendor" /\ op' = "stage" /\ UNCHANGED <<home, rec, at, rm, done, next>>

\* The vendor's program wrote its login into the stage.
Granted ==
    /\ pc = "vendor" /\ next <= MaxGrant /\ stage[cur] = 0
    /\ stage' = [stage EXCEPT ![cur] = next] /\ next' = next + 1 /\ op' = "granted"
    /\ UNCHANGED <<home, rec, pc, at, cur, prior, rm, done, made>>

Publish ==
    /\ pc = "vendor" /\ rec = NoRec /\ stage[cur] > 0
    /\ rec' = [prior |-> home, stamp |-> stage[cur], stage |-> cur, conf |-> Confirms]
    /\ pc' = "settle" /\ at' = "commit" /\ op' = "publish"
    /\ UNCHANGED <<home, stage, cur, prior, rm, done, next, made>>

\* The vendor could not be asked: the record and its stage stay, for the next run.
Unsure ==
    /\ pc = "settle" /\ at = "commit" /\ rec.conf /\ ~Lost /\ pc' = "over" /\ op' = "unsure"
    /\ UNCHANGED <<home, rec, stage, at, cur, prior, rm, done, next, made>>

\* The run is over and lets go of the home: at any place where nothing of its own is left to remove.
End ==
    /\ \/ pc = "over"
       \/ pc \in {"vendor", "unstage"} /\ ~Stale(cur)
       \/ pc = "sweep"
    /\ pc' = "off" /\ cur' = 0 /\ op' = "end" /\ UNCHANGED <<home, rec, stage, at, prior, rm, done, next, made>>

\* The person never finished, or cancelled, or the vendor refused: the run unwinds.
Cancel ==
    /\ pc = "vendor" /\ stage' = [stage EXCEPT ![cur] = Absent] /\ pc' = "over" /\ op' = "rmstage"
    /\ UNCHANGED <<home, rec, at, cur, prior, rm, done, next, made>>

Crash ==
    /\ pc # "off" /\ pc' = "off" /\ cur' = 0 /\ rm' = 0 /\ done' = FALSE /\ op' = "crash"
    /\ UNCHANGED <<home, rec, stage, at, prior, next, made>>

Renew ==
    /\ home # 0 /\ next <= MaxGrant /\ home' = next /\ next' = next + 1 /\ op' = "renew"
    /\ UNCHANGED <<rec, stage, pc, at, cur, prior, rm, done, made>>

Next == Begin \/ Asked \/ Approve \/ Promote \/ Forget \/ RmStage \/ MakeStage \/ Granted \/ Publish \/ Unsure \/ End \/ Cancel
        \/ Crash \/ Renew

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ home \in 0..MaxGrant /\ pc \in Places /\ at \in {"start", "commit"} /\ done \in BOOLEAN
    /\ rec \in [prior : 0..MaxGrant, stamp : 0..MaxGrant, stage : 0..MaxStage, conf : BOOLEAN]
    /\ stage \in [Stages -> {Absent} \cup 0..MaxGrant] /\ cur \in 0..MaxStage /\ prior \in 0..MaxGrant
    /\ rm \in 0..MaxStage /\ next \in 1..MaxGrant + 1 /\ made \in 0..MaxStage

\* A vendor's program starts with nothing of an earlier run beside it.
NoStageLeft == pc = "vendor" => \A s \in Stages : stage[s] # Absent => s = cur
NoRecordLeft == pc = "vendor" => rec = NoRec
\* An account said to be signed in has a login.
DoneIsThere == done => home # 0
\* A login that a killed run left takes another's place only while that one is still the one its record was made over;
\* and none does before it is approved.
NeverOverNewer == [][op' = "promote" /\ at = "start" => home = rec.prior]_vars
NeverUnapproved == [][op' = "promote" => ~rec.conf]_vars
\* Nothing but the move, and the vendor's own renewal, ever changes the login that is there.
OldLoginKept == [][home' # home => op' \in {"promote", "renew"}]_vars
=============================================================================
