---------------------------- MODULE SignInNotice ----------------------------
(***************************************************************************)
(* The window's sign-in notice, per session: app/signin/sign_in_notices.h,  *)
(* as src/frame_host.cpp writes it where a sign-in or account switch step *)
(* answers, ends it on the person's next key in that session's tab        *)
(* (FrameHost::event) or a switch (setAccount), and sweeps the progress    *)
(* notices each frame (pollBackground, signInRunning).                     *)
(*                                                                         *)
(* the owner, 2026-12-01: "the notice about sign-in is stuck on my screen. DO  *)
(* NOT DO THIS". Every notice has an end: the person's next action in its *)
(* tab ends any; a progress notice also ends once the sign-in or switch   *)
(* it describes is no longer running; a lost link ends them all.          *)
(*                                                                         *)
(* State:                                                                  *)
(*   notice   each session's notice: None, "progress" or "outcome"         *)
(*   running  each session's sign-in or switch is running in this window   *)
(*            (a pending login, claim, selection or offer)                  *)
(*   acted    a ghost: the person has acted in the session's tab since its *)
(*            notice was written                                           *)
(*                                                                         *)
(* Properties:                                                             *)
(*   EndsOnAct          no notice outlives the person's next action in its *)
(*                      tab                                                *)
(*   ProgressWhileRunning  a progress notice shows only while its flow runs *)
(*                                                                         *)
(* Reversed witnesses (models/witnesses): WSignInNoticeStuck, main before  *)
(* the fix (an action ends nothing; a flow dropped silently leaves its     *)
(* "Signing in ..." up), is rejected by EndsOnAct and, with its other     *)
(* spec, by ProgressWhileRunning.                                          *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Sessions

None == "none"
Kinds == {None, "progress", "outcome"}

VARIABLES notice, running, acted

vars == <<notice, running, acted>>

TypeOK ==
    /\ notice \in [Sessions -> Kinds]
    /\ running \in [Sessions -> BOOLEAN]
    /\ acted \in [Sessions -> BOOLEAN]

Init ==
    /\ notice = [s \in Sessions |-> None]
    /\ running = [s \in Sessions |-> FALSE]
    /\ acted = [s \in Sessions |-> FALSE]

\* The sweep (SignInNotices::sweep) that ends each frame: a progress notice whose flow is not running ends.
Swept(n, r) == [s \in Sessions |-> IF n[s] = "progress" /\ ~r[s] THEN None ELSE n[s]]

\* A sign-in or switch of s starts (startLogin, activateSignIn's claim, setAccount): it runs, and says so.
Start(s) ==
    /\ running' = [running EXCEPT ![s] = TRUE]
    /\ notice' = [notice EXCEPT ![s] = "progress"]
    /\ acted' = [acted EXCEPT ![s] = FALSE]

\* While s's flow runs, a step says where it is (reopen, "Waiting for the server ...").
Progress(s) ==
    /\ running[s]
    /\ notice' = [notice EXCEPT ![s] = "progress"]
    /\ acted' = [acted EXCEPT ![s] = FALSE]
    /\ UNCHANGED running

\* A step answers with what happened or why nothing did ("did not finish", "Finish the pending ...", "Reconnect ...").
Outcome(s) ==
    /\ notice' = [notice EXCEPT ![s] = "outcome"]
    /\ acted' = [acted EXCEPT ![s] = FALSE]
    /\ UNCHANGED running

\* The flow of s ends however it ends (verified, failed, refused, dropped with its session or its link to the AI); the
\* code's step may write an outcome, end the notice, or say nothing, and the frame's sweep follows.
EndWith(S(_, _), s, k) ==
    /\ running[s]
    /\ running' = [running EXCEPT ![s] = FALSE]
    /\ notice' = S([notice EXCEPT ![s] = IF k = "keep" THEN notice[s] ELSE k], running')
    /\ acted' = IF k = "keep" THEN acted ELSE [acted EXCEPT ![s] = FALSE]
End(s, k) == EndWith(Swept, s, k)

\* The person's next key in s's tab, or a switch of its account: the notice ends before the key's own action, which may
\* write a fresh one (Start, Progress or Outcome after it).
ActWith(A(_, _), s) ==
    /\ notice' = A(notice, s)
    /\ acted' = [acted EXCEPT ![s] = TRUE]
    /\ UNCHANGED running
Act(s) == ActWith(LAMBDA n, t : [n EXCEPT ![t] = None], s)

\* The link is lost: every flow and notice ends (pollLink's else branch).
Lost ==
    /\ notice' = [s \in Sessions |-> None]
    /\ running' = [s \in Sessions |-> FALSE]
    /\ acted' = [s \in Sessions |-> FALSE]

NextWith(E(_, _), A(_)) ==
    \/ \E s \in Sessions : Start(s) \/ Progress(s) \/ Outcome(s) \/ A(s)
    \/ \E s \in Sessions, k \in {"keep", None, "outcome"} : E(s, k)
    \/ Lost

Next == NextWith(End, Act)

Spec == Init /\ [][Next]_vars

EndsOnAct == \A s \in Sessions : acted[s] => notice[s] = None
ProgressWhileRunning == \A s \in Sessions : notice[s] = "progress" => running[s]

=============================================================================
