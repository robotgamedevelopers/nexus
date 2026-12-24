--------------------------- MODULE ClaudeLoginWait ---------------------------
(***************************************************************************)
(* What the sessions of one Claude account do while its login is renewed:  *)
(* app/drivers/sign_in.cpp (waits_for_login, hold_for_renewal,             *)
(* login_renewed, login_free, start_waits)     and their places in       *)
(* sessions.cpp and restart.cpp, under the book's rule                     *)
(* (ClaudeRenewals::may_open). The book itself is ClaudeRenewals.tla's:    *)
(* here its three words are read as they are.                              *)
(*   w  a run is out, or asked for (waits): no turn opens on the account   *)
(*   o  a refusal is owed an answer: the refused sessions wait, but for    *)
(*      the person's prompt                                                *)
(*   b  a start that found the token ended is owed an answer: starts wait  *)
(* tok is the stored access token: with life left (live) or not (ended).   *)
(*                                                                         *)
(* Of a session: the turn open (none, the person's p, another AI's m, the  *)
(* go-on g), its queue, its driver (none, fresh, or stale: older than the  *)
(* last renewal, replaced at the next turn), ref (its driver was refused), *)
(* go (a cut turn is owed a go-on), so (a driver that was to start) and    *)
(* sp (stopped by the person, or restarted: what is not theirs waits for   *)
(* their prompt).                                                          *)
(* A login that is lost is AppDriversSignIn.tla's; here all begins again   *)
(* (Reset).                                                                *)
(*                                                                         *)
(* Fault names a reversed witness (witnesses/WClaudeLoginWait*.cfg):       *)
(*   open-while-out  a turn opens while a run is out                       *)
(*   hold-all        an answer owed to one session holds the others        *)
(*   no-drain        a run nobody was owed an answer of leaves what came   *)
(*   forget-start    a restart during a run starts no driver, ever         *)
(*   in-order        the person's prompt waits behind another AI's         *)
(***************************************************************************)
EXTENDS Integers, Sequences

CONSTANTS MaxQueue, Fault

Sessions == {"s1", "s2"}
Turns == {"none", "p", "m", "g"}

VARIABLES
    st,     \* the sessions and the book's words, one record: every step is a function of it
    up,     \* ghost: the sessions that have had a driver
    bad     \* ghost: a turn opened while a run was out
vars == <<st, up, bad>>

Fresh == [open |-> "none", q |-> <<>>, drv |-> "none", ref |-> FALSE, go |-> FALSE, so |-> FALSE,
          sp |-> FALSE]
Start0 == [s1 |-> Fresh, s2 |-> Fresh, w |-> FALSE, o |-> FALSE, b |-> FALSE, tok |-> "live"]
Init == st = Start0 /\ up = {} /\ bad = FALSE

Starting(x) == x.drv # "fresh" \/ x.ref
\* The book's rule for a turn of session s: whether it may open, and whether it found the token ended.
Allowed(z, s, person) ==
    /\ ~z.w \/ Fault = "open-while-out"
    /\ ~(z.o /\ ~person /\ (z[s].ref \/ z[s].go \/ Fault = "hold-all"))
    /\ Starting(z[s]) => ~z.b
May(z, s, person) == Allowed(z, s, person) /\ (Starting(z[s]) => z.tok = "live")
Finds(z, s, person) == Allowed(z, s, person) /\ Starting(z[s]) /\ z.tok = "ended"
Seen(z, s, person) == IF Finds(z, s, person) THEN [z EXCEPT !.b = TRUE, !.w = TRUE] ELSE z

Open(z, s, k, q) ==
    [z EXCEPT ![s] = [open |-> k, q |-> q, drv |-> "fresh", ref |-> FALSE, go |-> FALSE, so |-> FALSE, sp |-> @.sp]]
\* The queue's oldest goes, if it may; where it must wait and the person's prompt need not, theirs goes ahead of it
\* (drain_queue_internal).
Firsts(q) == {i \in 1 .. Len(q) : q[i] = "p"}
Drain(z, s) ==
    IF z[s].open # "none" \/ z[s].q = <<>> \/ z[s].sp THEN z
    ELSE LET q == z[s].q
             k == Head(q)
             z1 == Seen(z, s, k = "p")
         IN IF May(z, s, k = "p") THEN Open(z, s, k, Tail(q))
            ELSE IF Firsts(q) # {} /\ May(z1, s, TRUE) /\ Fault # "in-order"
            THEN LET i == CHOOSE i \in Firsts(q) : \A n \in Firsts(q) : i <= n
                 IN Open(z1, s, "p", SubSeq(q, 1, i - 1) \o SubSeq(q, i + 1, Len(q)))
            ELSE IF Firsts(q) = {} THEN z1 ELSE Seen(z1, s, TRUE)
\* A driver that was to start does (start_after_old_driver, at a poll: after every queue was tried).
Owed(z, s) ==
    IF ~z[s].so \/ z[s].open # "none" THEN z
    ELSE IF z[s].drv # "none" THEN [z EXCEPT ![s].so = FALSE]
    ELSE IF May(z, s, TRUE) THEN [z EXCEPT ![s].so = FALSE, ![s].drv = "fresh"]
    ELSE Seen(z, s, TRUE)

\* The step to z1; `out`: a run was out as its turns opened.
Set(z1, out) ==
    /\ st' = z1
    /\ up' = up \cup {s \in Sessions : z1[s].drv # "none"}
    /\ bad' = (bad \/ (out /\ \E s \in Sessions : st[s].open = "none" /\ z1[s].open # "none"))

\* The person's prompt, or another AI's (submit_prompt). The person's ends their stop, and goes first after it.
Submit(s, k) ==
    /\ Len(st[s].q) < MaxQueue
    /\ LET person == k = "p"
           first == person /\ st[s].sp
           x == IF person THEN [st EXCEPT ![s].sp = FALSE] ELSE st
           In(y) == [y EXCEPT ![s].q = IF first THEN <<k>> \o @ ELSE Append(@, k)]
       IN Set(IF st[s].open # "none" \/ x[s].sp THEN In(x)
              ELSE IF May(x, s, person) /\ (x[s].q = <<>> \/ first) THEN Open(x, s, k, x[s].q)
              ELSE Drain(In(Seen(x, s, person)), s), st.w)

\* The provider refuses the token of the session's driver, and a renewal answers it (apply_driver_message). A driver
\* older than the last renewal was refused on a token replaced since: nothing is asked.
Refused(s) ==
    /\ st[s].open # "none"
    /\ LET cut == [st EXCEPT ![s].open = "none", ![s].ref = TRUE, ![s].go = TRUE]
           z == IF st[s].drv = "stale" THEN cut ELSE [cut EXCEPT !.w = TRUE, !.o = TRUE]
       IN Set(Drain(z, s), z.w)

Done(s) == st[s].open # "none" /\ Set(Drain([st EXCEPT ![s].open = "none"], s), st.w)

\* The timed check of the go-on a cut turn is owed.
GoOn(s) ==
    /\ st[s].go /\ st[s].open = "none" /\ st[s].q = <<>> /\ ~st[s].sp
    /\ Set(IF May(st, s, FALSE) THEN Open(st, s, "g", <<>>) ELSE Seen(st, s, FALSE), st.w)

\* The person's /restart of an idle session (restart.cpp): their own waiting prompts are dropped, the driver ends and
\* another starts, now or, by a later poll, with the login's answer (start_after_old_driver, start_waits). Another AI's
\* mail waits for the person's next prompt.
Mail(q) == SelectSeq(q, LAMBDA k : k = "m")
Restart(s) ==
    /\ st[s].open = "none"
    /\ LET z == [st EXCEPT ![s].q = Mail(@), ![s].drv = "none", ![s].ref = FALSE, ![s].go = FALSE, ![s].sp = TRUE]
       IN Set(IF May(z, s, TRUE) THEN [z EXCEPT ![s].drv = "fresh"]
              ELSE [Seen(z, s, TRUE) EXCEPT ![s].so = (Fault # "forget-start")], st.w)

\* The minute's look, or a run that was asked for, starts.
Look == st' = [st EXCEPT !.w = TRUE] /\ UNCHANGED <<up, bad>>
TokenEnds == st.tok = "live" /\ st' = [st EXCEPT !.tok = "ended"] /\ UNCHANGED <<up, bad>>

Both(F(_, _), z) == F(F(z, "s1"), "s2")
\* A run ends. Renewed: the token is a new one, and drivers older than it are stale. Live: nothing was renewed, and what
\* was owed an answer has it. Free: no answer; the book says what is still owed (w1, o1, b1).
Book(z, w1, o1, b1) == [z EXCEPT !.w = w1, !.o = o1, !.b = b1]
Aged(x) == IF x.drv = "fresh" THEN [x EXCEPT !.drv = "stale"] ELSE x
Renewed ==
    /\ st.w
    /\ LET z == [Book(st, FALSE, FALSE, FALSE) EXCEPT !.tok = "live", !.s1 = Aged(@), !.s2 = Aged(@)]
       IN Set(Both(Owed, Both(Drain, z)), FALSE)
Live == st.w /\ Set(Both(Owed, Both(Drain, Book(st, FALSE, FALSE, FALSE))), FALSE)
Free(w1, o1, b1) ==
    /\ st.w /\ (o1 => st.o) /\ (b1 => st.b)
    /\ LET z == Book(st, w1, o1, b1)
       IN Set(IF Fault = "no-drain" THEN z ELSE Both(Owed, Both(Drain, z)), w1)
Reset == st' = Start0 /\ up' = {} /\ bad' = bad

Next ==
    \/ \E s \in Sessions : \/ \E k \in {"p", "m"} : Submit(s, k)
                           \/ Refused(s) \/ Done(s) \/ GoOn(s) \/ Restart(s)
    \/ Look \/ TokenEnds \/ Renewed \/ Live \/ Reset
    \/ \E w1, o1, b1 \in BOOLEAN : Free(w1, o1, b1)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ \A s \in Sessions : /\ st[s].open \in Turns /\ Len(st[s].q) <= MaxQueue /\ st[s].drv \in {"none", "fresh", "stale"}
                           /\ {st[s].ref, st[s].go, st[s].so, st[s].sp} \subseteq BOOLEAN
    /\ {st.w, st.o, st.b, bad} \subseteq BOOLEAN /\ st.tok \in {"live", "ended"} /\ up \subseteq Sessions
NeverWhileOut == ~bad
\* Once nothing is owed and the token has life left, nothing waits, and an AI that had a driver has one: another AI's
\* message finds it.
Quiet == ~st.w /\ ~st.o /\ ~st.b /\ st.tok = "live"
NothingLeft == \A s \in Sessions : Quiet /\ st[s].open = "none" => (st[s].q = <<>> \/ st[s].sp) /\ (s \in up => st[s].drv # "none")
\* A session whose own token was not refused goes on once no run is out, whatever another is owed.
OthersGoOn ==
    \A s \in Sessions : ~st.w /\ st[s].open = "none" /\ st[s].drv = "fresh" /\ ~st[s].ref /\ ~st[s].go /\ ~st[s].sp
                      => st[s].q = <<>>
\* The person's prompt never waits but for a run that is out, or a token that has ended.
PersonGoes ==
    \A s \in Sessions : ~st.w /\ ~st.b /\ st.tok = "live" /\ st[s].open = "none" /\ ~st[s].sp => Firsts(st[s].q) = {}
=============================================================================
