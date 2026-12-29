-------------------------- MODULE ClaudeLoginWait --------------------------
(***************************************************************************)
(* What two Claude sessions of one account do while the account's login is *)
(* renewed: app/drivers/sign_in.cpp (hold_for_renewal, end_refused_driver, *)
(* login_renewed) and the start gate (start_gate.cpp, login_answered),     *)
(* under the account's book (ClaudeRenewals::may_start, waits). The book   *)
(* itself is ClaudeRenewals.tla's: here it is three words, and its runs    *)
(* end as they like.                                                       *)
(*                                                                         *)
(* Nothing opens a turn on a token that may end any moment. A turn that is *)
(* to open while a run is out, or on a driver whose token was refused or   *)
(* replaced, opens on a fresh driver, and only starts wait: in the gate,   *)
(* until the run has ended. What waited then goes, in its order, and the   *)
(* person's prompt goes ahead of what a refused session was owed.          *)
(*                                                                         *)
(* A login that is lost is AppDriversSignIn.tla's; here all begins again   *)
(* (Reset).                                                                *)
(*                                                                         *)
(* Fault names a reversed witness (witnesses/WClaudeLoginWait*.cfg):       *)
(*   open-while-out  a turn opens while a run is out                       *)
(*   hold-all        an answer owed to one session holds the others        *)
(*   no-answer       a run's end lets no start go on                       *)
(*   forget-start    a restart during a run starts no driver, ever         *)
(*   newest-first    a cut turn's "go on" is owed though the person's prompt *)
(*                   waits, and one typed then goes ahead of that prompt   *)
(*   in-order        the person's prompt waits for a refused token's       *)
(*                   answer                                                *)
(***************************************************************************)
EXTENDS Integers, Sequences

CONSTANTS MaxQueue, Fault

Sessions == {"s1", "s2"}
Turns == {"none", "p", "q", "m", "g"}

VARIABLES
    st,     \* the sessions and the book's words, one record: every step is a function of it
    up,     \* ghost: the sessions that have had a driver
    bad     \* ghost: a turn opened while a run was out
vars == <<st, up, bad>>

\* A session: the turn open and what opened it, its queue, its driver (stale: older than the last renewal), whether that
\* one's token was refused, whether a cut turn is owed its "go on", whether its start waits in the gate, and whether the
\* person has stopped it or goes first after a restart. The book: a run is out or wanted (w), a refusal is owed its
\* answer (o), a start is (b); tok: the stored token.
Fresh == [open |-> "none", q |-> <<>>, drv |-> "none", ref |-> FALSE, go |-> FALSE, wait |-> FALSE,
          sp |-> FALSE]
Start0 == [s1 |-> Fresh, s2 |-> Fresh, w |-> FALSE, o |-> FALSE, b |-> FALSE, tok |-> "live"]
Init == st = Start0 /\ up = {} /\ bad = FALSE

Out(z) == z.w /\ Fault # "open-while-out"
\* The gate (may_start): whether a driver of s must wait.
Held(z, s) == Out(z) \/ z.b \/ (z.o /\ (z[s].go \/ Fault = "hold-all"))
\* A start: a driver, or the wait for the login. One that finds the stored token ended is owed an answer.
Begin(z, s) ==
    IF Held(z, s) THEN [z EXCEPT ![s].drv = "none", ![s].ref = FALSE, ![s].wait = TRUE]
    ELSE IF z.tok = "ended"
    THEN [z EXCEPT ![s].drv = "none", ![s].ref = FALSE, ![s].wait = TRUE, !.b = TRUE, !.w = TRUE]
    ELSE [z EXCEPT ![s].drv = "fresh", ![s].ref = FALSE, ![s].wait = FALSE]
\* Before a turn (end_refused_driver, start_for_turn): a driver it may open on, or none and the wait.
Ready(z, s) == IF z[s].drv # "fresh" \/ z[s].ref \/ Out(z) THEN Begin(z, s) ELSE z

Open(z, s, k, q) == [z EXCEPT ![s].open = k, ![s].q = q, ![s].go = FALSE]
\* Two prompts of the person's are told apart: "p" is the older of those that wait, "q" any later one. As the older one goes
\* the next is the older.
Older(q) == LET ps == {i \in 1 .. Len(q) : q[i] = "p"}
                qs == {i \in 1 .. Len(q) : q[i] = "q"}
            IN IF ps # {} \/ qs = {} THEN q
               ELSE [q EXCEPT ![CHOOSE i \in qs : \A j \in qs : i <= j] = "p"]
\* The queue's oldest goes, if a driver may (drain_queue_internal).
Drain(z, s) ==
    IF z[s].open # "none" \/ z[s].q = <<>> \/ z[s].sp THEN z
    ELSE LET z1 == Ready(z, s) IN IF z1[s].wait THEN z1 ELSE Open(z1, s, Head(z1[s].q), Older(Tail(z1[s].q)))
\* What a start waited for may be there (login_answered, start_arrived).
Arrive(z, s) ==
    IF ~z[s].wait THEN z ELSE LET z1 == Begin(z, s) IN IF z1[s].wait THEN z1 ELSE Drain(z1, s)

\* The step to z1; `out`: a run was out as its turns opened.
Set(z1, out) ==
    /\ st' = z1
    /\ up' = up \cup {s \in Sessions : z1[s].drv # "none"}
    /\ bad' = (bad \/ (out /\ \E s \in Sessions : st[s].open = "none" /\ z1[s].open # "none"))

Persons(q) == {i \in 1 .. Len(q) : q[i] \in {"p", "q"}}
\* The person's prompt, or another AI's (submit_prompt). The person's ends their stop, and what a refused token owed the
\* session, and goes first after either.
Submit(s, k) ==
    /\ Len(st[s].q) < MaxQueue
    /\ LET person == k = "p"
           word == IF person /\ Persons(st[s].q) # {} THEN "q" ELSE k
           ends == person /\ st[s].go /\ Fault # "in-order"
           x == [st EXCEPT ![s].sp = @ /\ ~person, ![s].go = @ /\ ~ends,
                           ![s].q = IF person /\ (st[s].sp \/ ends) THEN <<word>> \o @ ELSE Append(@, word)]
       IN Set(Drain(x, s), st.w)

\* The provider refuses the token of the session's driver, and a renewal answers it (hold_for_renewal). A driver
\* older than the last renewal was refused on a token replaced since: nothing is asked.
Refused(s) ==
    /\ st[s].open # "none"
    /\ LET cut == [st EXCEPT ![s].open = "none", ![s].ref = TRUE, ![s].go = (Persons(st[s].q) = {} \/ Fault = "newest-first")]
           z == IF st[s].drv = "stale" THEN cut ELSE [cut EXCEPT !.w = TRUE, !.o = TRUE]
       IN Set(Drain(z, s), z.w)

Done(s) == st[s].open # "none" /\ Set(Drain([st EXCEPT ![s].open = "none"], s), st.w)

\* The timed check of the go-on a cut turn is owed: its driver first, whose start may wait, and it stays owed.
GoOn(s) ==
    /\ st[s].go /\ st[s].open = "none" /\ st[s].q = <<>> /\ ~st[s].sp /\ ~st[s].wait
    /\ LET z == Ready(st, s) IN Set(IF z[s].wait THEN z ELSE Open(z, s, "g", <<>>), st.w)

\* The person's /restart of an idle session (restart.cpp): their own waiting prompts are dropped, the driver ends and
\* another starts, now or with the login's answer. Another AI's mail waits for the person's next prompt.
Mail(q) == SelectSeq(q, LAMBDA k : k = "m")
Restart(s) ==
    /\ st[s].open = "none"
    /\ LET z == Begin([st EXCEPT ![s].q = Mail(@), ![s].go = FALSE, ![s].sp = TRUE], s)
       IN Set(IF Fault = "forget-start" THEN [z EXCEPT ![s].wait = FALSE] ELSE z, st.w)

\* The minute's look, or a run that was asked for, starts.
Look == st' = [st EXCEPT !.w = TRUE] /\ UNCHANGED <<up, bad>>
TokenEnds == st.tok = "live" /\ st' = [st EXCEPT !.tok = "ended"] /\ UNCHANGED <<up, bad>>

Both(F(_, _), z) == F(F(z, "s1"), "s2")
\* A run ends. Renewed: the token is a new one, and drivers older than it are stale. Live: nothing was renewed, and what
\* was owed an answer has it. Free: no answer; the book says what is still owed (w1, o1, b1).
Book(z, w1, o1, b1) == [z EXCEPT !.w = w1, !.o = o1, !.b = b1]
Aged(x) == IF x.drv = "fresh" THEN [x EXCEPT !.drv = "stale"] ELSE x
Answered(z) == IF Fault = "no-answer" THEN z ELSE Both(Arrive, z)
Renewed ==
    /\ st.w
    /\ LET z == [Book(st, FALSE, FALSE, FALSE) EXCEPT !.tok = "live", !.s1 = Aged(@), !.s2 = Aged(@)]
       IN Set(Answered(Both(Drain, z)), FALSE)
Live == st.w /\ Set(Answered(Both(Drain, Book(st, FALSE, FALSE, FALSE))), FALSE)
Free(w1, o1, b1) ==
    /\ st.w /\ (o1 => st.o) /\ (b1 => st.b)
    /\ Set(Answered(Book(st, w1, o1, b1)), w1)
Reset == st' = Start0 /\ up' = {} /\ bad' = bad

Next ==
    \/ \E s \in Sessions : \/ \E k \in {"p", "m"} : Submit(s, k)
                           \/ Refused(s) \/ Done(s) \/ GoOn(s) \/ Restart(s)
    \/ Look \/ TokenEnds \/ Renewed \/ Live \/ Reset
    \/ \E w1, o1, b1 \in BOOLEAN : Free(w1, o1, b1)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ \A s \in Sessions : /\ st[s].open \in Turns /\ Len(st[s].q) <= MaxQueue /\ st[s].drv \in {"none", "fresh", "stale"}
                           /\ {st[s].ref, st[s].go, st[s].wait, st[s].sp} \subseteq BOOLEAN
                           /\ st[s].wait => st[s].drv = "none" /\ st[s].open = "none"
    /\ {st.w, st.o, st.b, bad} \subseteq BOOLEAN /\ st.tok \in {"live", "ended"} /\ up \subseteq Sessions
NeverWhileOut == ~bad
\* The person's prompts go in the order they were typed.
TheirOrder == \A s \in Sessions : \A i, j \in 1 .. Len(st[s].q) : i < j => ~(st[s].q[i] = "q" /\ st[s].q[j] = "p")
\* Once nothing is owed and the token has life left, nothing waits, and an AI that had a driver has one: another AI's
\* message finds it.
Quiet == ~st.w /\ ~st.o /\ ~st.b /\ st.tok = "live"
NothingLeft == \A s \in Sessions : Quiet /\ st[s].open = "none" => /\ st[s].q = <<>> \/ st[s].sp
                                                                  /\ ~st[s].wait /\ (s \in up => st[s].drv # "none")
\* A session whose own token was not refused goes on once no run is out, whatever another is owed.
OthersGoOn == \A s \in Sessions : ~st.w /\ ~st.b /\ st[s].open = "none" /\ ~st[s].go => ~st[s].wait
\* The person's prompt never waits but for a run that is out, or a token that has ended.
PersonGoes ==
    \A s \in Sessions : ~st.w /\ ~st.b /\ st.tok = "live" /\ st[s].open = "none" /\ ~st[s].sp => Persons(st[s].q) = {}
=============================================================================
