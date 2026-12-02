------------------------------ MODULE NoticeTray ------------------------------
(***************************************************************************)
(* The Windows notification's bookkeeping (src/notice_tray.h, driven by   *)
(* src/platform_win.cpp): a balloon on one notification-area icon stands   *)
(* for macOS's notification per session. `out` is the sessions with a     *)
(* notice posted and not withdrawn, oldest first; `balloon` the session    *)
(* whose balloon the shell shows (0: none); `icon` whether the shell holds *)
(* the icon, as the code's Changes told it. `last` is the operation just   *)
(* done and the session a click answered.                                  *)
(*                                                                         *)
(* Fault names a reversed witness, a broken variant TLC must reject:       *)
(*   "stale"     a withdrawal leaves that session's balloon up             *)
(*   "keepicon"  a withdrawal of the last notice leaves the icon           *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS Sessions, Fault

VARIABLES out, balloon, icon, last
vars == <<out, balloon, icon, last>>

Range(q) == {q[i] : i \in 1..Len(q)}
Without(q, s) == SelectSeq(q, LAMBDA x : x # s)
Newest == IF out = <<>> THEN 0 ELSE out[Len(out)]

Init == /\ out = <<>>
        /\ balloon = 0
        /\ icon = FALSE
        /\ last = [op |-> "init", s |-> 0, got |-> 0]

Post(s) == /\ out' = Append(Without(out, s), s)
           /\ balloon' = s
           /\ icon' = TRUE
           /\ last' = [op |-> "post", s |-> s, got |-> 0]

Withdraw(s) ==
    /\ last' = [op |-> "withdraw", s |-> s, got |-> 0]
    /\ IF s \notin Range(out)
       THEN UNCHANGED <<out, balloon, icon>>
       ELSE LET rest == Without(out, s)
                gone == rest = <<>> /\ Fault # "keepicon"
            IN /\ out' = rest
               /\ icon' = (icon /\ ~gone)
               /\ balloon' = IF gone \/ (balloon = s /\ Fault # "stale") THEN 0 ELSE balloon

\* The person clicks the balloon: its session, and the balloon leaves.
Click == /\ last' = [op |-> "click", s |-> 0, got |-> balloon]
         /\ balloon' = 0
         /\ UNCHANGED <<out, icon>>

\* The person clicks the icon: the newest outstanding session.
IconClick == /\ last' = [op |-> "iconclick", s |-> 0, got |-> Newest]
             /\ UNCHANGED <<out, balloon, icon>>

\* The shell's timeout, or the person dismissing the balloon.
Gone == /\ last' = [op |-> "gone", s |-> 0, got |-> 0]
        /\ balloon' = 0
        /\ UNCHANGED <<out, icon>>

Next == \/ \E s \in Sessions : Post(s) \/ Withdraw(s)
        \/ Click \/ IconClick \/ Gone

Spec == Init /\ [][Next]_vars

TypeOK == /\ out \in Seq(Sessions)
          /\ balloon \in Sessions \cup {0}
          /\ icon \in BOOLEAN
          /\ last.op \in {"init", "post", "withdraw", "click", "iconclick", "gone"}

\* Each session is outstanding once.
OutOnce == \A i, j \in 1..Len(out) : i # j => out[i] # out[j]
\* The icon stands exactly while a notice does: none lingers, none is missing.
IconWhileOutstanding == icon <=> out # <<>>
\* A balloon up is an outstanding session's: a withdrawn notice's balloon never stays.
BalloonOutstanding == balloon = 0 \/ balloon \in Range(out)
\* A click answers an outstanding session or none; the icon's, the newest.
ClickOutstanding == last.op \in {"click", "iconclick"} => last.got = 0 \/ last.got \in Range(out)
IconClickNewest == last.op = "iconclick" => last.got = Newest
\* A post's balloon is that session's.
PostShows == last.op = "post" => balloon = last.s /\ icon

=============================================================================
