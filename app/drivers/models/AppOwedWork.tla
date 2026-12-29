----------------------------- MODULE AppOwedWork -----------------------------
(***************************************************************************)
(* How one AI's session carries on by itself when something fails, as      *)
(* v1.0.80's Supervisor (src/server/supervisor.cpp): the server's restart  *)
(* (constructor, 175-215), a driver that dies (exited, abandon), a turn    *)
(* that ends in a harness error (close), the recovery owed (owe, recover,  *)
(* recoveryDue), a start that fails (exited's count) and a stop the driver *)
(* never answers (stopOpen, tick). The code: DriverSessionManager,         *)
(* app/drivers/recovery.cpp, restart.cpp (start_owed_work), sessions.cpp   *)
(* (recover_from_store, poll_session).                                     *)
(*                                                                         *)
(* The server stops at any point (Restart: a stop, a crash, a power loss)  *)
(* and the next one opens the same record. Work it cut, an open turn,      *)
(* background work or a recovery still owed, is told to go on ("w", the    *)
(* server's own word), ahead of what waits, unless the person had stopped  *)
(* the AI or a "w" waits already. Then, while prompts wait, each poll of a *)
(* session with no driver starts one and gives it the first, up to         *)
(* MaxFails failed starts in a row.                                        *)
(*                                                                         *)
(* A driver that dies, or a turn that ends in an error, owes a recovery:   *)
(* after Backoff[n] the failure shown is cleared, and an AI that was at    *)
(* work is told to go on, on a fresh driver, or on the same one where it   *)
(* still runs background work. After Len(Backoff) recoveries none is owed  *)
(* until Window has passed with the AI well, or the server restarts. Any   *)
(* turn that opens settles it. What waits behind a dead driver starts one  *)
(* at the next poll, as v1's advance does.                                 *)
(*                                                                         *)
(* A start that is not ok is one of two things, and the start gate says    *)
(* which (app/drivers/start_gate.cpp start_was_refused). FAILED: its       *)
(* process did not come up, or died before its first turn. It is tried     *)
(* again by itself, MaxFails times in a row, while something waits; a      *)
(* provider that cannot be reached is such a failure too, as v1. REFUSED:  *)
(* something it needs is missing (a login, the definition, a wall or an    *)
(* admin rule). It counts no try and nothing tries it by itself: it waits  *)
(* until the login lands (Landed), or for the next prompt.                 *)
(*                                                                         *)
(* Time comes with the polls, in units (the trace's: 5 s); StopWait is     *)
(* 10 s for the stopped turn and its children, EndWait the grace when a    *)
(* driver ends idle. Out with no reset known holds the queue for a new    *)
(* prompt (LimitNoReset, SessionCredits::out_without_reset): nothing waiting*)
(* is spent as its own check until the new prompt's pass opens the head    *)
(* (Person, Drain). Timed holds, sign-in, the wait after a /restart and the*)
(* boots of Codex, Grok, Antigravity and Muse stay with the tests          *)
(* (owed_work_test.cpp, recovery_test.cpp) and AppDrivers.tla, which proves*)
(* nothing about the pass; the engine tests carry the timing.              *)
(*                                                                         *)
(* Fault names a reversed witness: "neverstarts" (what waits, waits for a  *)
(* prompt), "startsstopped", "toldtwice" (a "w" at every restart one waits *)
(* through), "forgetschildren" (background work leaves no mark),           *)
(* "startsforever" (failed starts are not counted out), "norecovery" (v2   *)
(* before: a dead driver or a failed turn is owed nothing), "atonce" (a    *)
(* recovery does not wait), "recoversforever", "forgetsgoon" (a restart    *)
(* drops the recovery that was owed), "idledown" (v2 before: an idle AI    *)
(* whose driver was alive is down after a restart), "hungstop" (v2 before: *)
(* a stop has no deadline), "strands" (a start that fails for a prompt     *)
(* leaves it waiting for the next), "neverdue" (a recovery whose time has  *)
(* come does not run), "losesqueue" (a dead driver takes what waits),      *)
(* "refusalcounts" (a refused start is a failed one), "failurewaits" (a    *)
(* failed start waits as a refused one does), "resumescancelled" (a new    *)
(* prompt revives the cancelled turn on restart), "childafterdone" (the   *)
(* server resumes a cancelled child after its turn has ended), "dropspass"  *)
(* (a start that fails drops the pass).                                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue, MaxFails, Backoff, Window, StopWait, Passes, Fault

ASSUME Fault \in {"none", "neverstarts", "startsstopped", "toldtwice", "forgetschildren", "startsforever",
                  "norecovery", "atonce", "recoversforever", "forgetsgoon", "idledown", "hungstop", "strands",
                  "neverdue", "losesqueue", "refusalcounts", "failurewaits", "resumescancelled", "childafterdone",
                  "dropspass"}

EndWait == 1
MaxRuns == Len(Backoff)
\* The waits of the exhaustive configurations; the trace uses v1's own.
SmallBackoff == <<1, 2, 2>>

(* s, the session:                                                         *)
(*   alive    a driver runs (SessionSnapshot::driver_alive)                 *)
(*   ending   it was ended with nothing open and has not gone yet           *)
(*            (Runtime::upgrade_ending), endLeft until it is made to        *)
(*   turn     the open turn: "none", "w" (the server's), "p" (the person's),*)
(*            "m" (another AI's)                                            *)
(*   kids     background work runs (child_count > 0)                        *)
(*   stoppedKids   the running children were cancelled, even after Done     *)
(*   queue    what waits, oldest first                                      *)
(*   stopped  stopped by the person                                         *)
(*   stopping the open turn was told to stop                               *)
(*   childWait only its children remain on the original deadline           *)
(*   stopLeft time left on that deadline, independent of the session stop   *)
(*   done     this driver has finished a turn (finished_since_start)        *)
(*   fails, held   failed starts in a row; no more until a prompt           *)
(*   owed, seen    Runtime::work_owed, polled_since_open                    *)
(*   err, down     last_turn_errored, driver_down                           *)
(*   out, pass     out of credits with no reset ahead, and the new prompt's *)
(*                 one check (SessionCredits::out_without_reset,            *)
(*                 no_reset_pass): while out stands without the pass no     *)
(*                 queued prompt opens                                      *)
(*   missing  something a start needs is not there (the outside world's)    *)
(*   refused  the last start was refused (Runtime::start_refused)           *)
(*   rec, work, left   a recovery is owed, tells the AI to go on, and when  *)
(*   runs, window  recoveries run in the window, and what is left of it     *)
(* and history: missed (a poll that could start what was owed did not),     *)
(* late (a poll left a recovery that was due),                              *)
(* broke (a turn opened on a stopped AI), lost (work was cut and nothing    *)
(* has gone on since), waited (units since the recovery was owed), early (a *)
(* recovery ran before its wait), counted (a refused start counted a try),  *)
(* pushed (a poll tried a refused start again), wrongly (a start was called *)
(* refused with nothing missing).                                           *)
VARIABLE s
vars == <<s>>

Kinds == {"w", "p", "m"}
Min(a, b) == IF a < b THEN a ELSE b
Less(a, n) == IF a > n THEN a - n ELSE 0
Told(q) == q # <<>> /\ Head(q) = "w"

Init == s = [alive |-> FALSE, ending |-> FALSE, endLeft |-> 0, turn |-> "none", kids |-> FALSE, queue |-> <<>>,
             stopped |-> FALSE, stopping |-> FALSE, stoppedKids |-> FALSE, childWait |-> FALSE, stopLeft |-> 0,
             done |-> FALSE, fails |-> 0, held |-> FALSE,
             owed |-> FALSE, seen |-> FALSE, err |-> FALSE, down |-> FALSE, out |-> FALSE, pass |-> FALSE,
             rec |-> FALSE, work |-> FALSE,
             left |-> 0, runs |-> 0, window |-> 0,
             missed |-> FALSE, late |-> FALSE, broke |-> FALSE, lost |-> FALSE, waited |-> 0, early |-> FALSE,
             missing |-> FALSE, refused |-> FALSE, counted |-> FALSE, pushed |-> FALSE, wrongly |-> FALSE]

Settled(t) == [t EXCEPT !.rec = FALSE, !.work = FALSE, !.left = 0, !.waited = 0]

\* A turn opens: it settles what was owed.
Open(t, k) ==
    [Settled(t) EXCEPT !.turn = k, !.stopping = FALSE, !.childWait = FALSE, !.stopLeft = 0,
                       !.err = FALSE, !.down = FALSE, !.owed = FALSE, !.lost = FALSE, !.broke = t.broke \/ t.stopped,
                       !.pass = FALSE]

Start(t) == IF t.alive THEN t ELSE [t EXCEPT !.alive = TRUE, !.done = FALSE, !.refused = FALSE]

\* v1 owe: `w`, the AI was at work and is told to go on.
Owe(t, w) ==
    IF Fault = "norecovery" \/ (t.runs >= MaxRuns /\ Fault # "recoversforever") THEN t
    ELSE LET wait == IF Fault = "atonce" THEN 0 ELSE Backoff[Min(t.runs + 1, MaxRuns)] IN
         [t EXCEPT !.rec = TRUE, !.work = t.work \/ w,
                   !.left = IF t.rec THEN t.left ELSE wait, !.waited = IF t.rec THEN t.waited ELSE 0]

\* Each failed start records its error. A recovery is owed to clear it, with nothing to go on with (v1 abandon,
\* phase Starting). Only consecutive failures at the limit hold further starts.
FailedStart(t) ==
    [Owe(t, FALSE) EXCEPT !.err = TRUE, !.fails = Min(t.fails + 1, MaxFails + 1),
              !.held = t.held \/ (t.fails + 1 >= MaxFails /\ Fault # "startsforever")]

\* A start that something is missing for. What waits is kept, and the session shown down with the reason.
RefusedStart(t) ==
    IF Fault = "refusalcounts" THEN [FailedStart(t) EXCEPT !.counted = TRUE]
    ELSE [t EXCEPT !.refused = TRUE, !.down = TRUE, !.err = TRUE, !.owed = FALSE]
NoStart(t) == IF t.missing THEN RefusedStart(t)
              ELSE IF Fault = "failurewaits" THEN [t EXCEPT !.refused = TRUE, !.down = TRUE, !.err = TRUE, !.owed = FALSE,
                                                             !.wrongly = TRUE]
              ELSE [FailedStart(t) EXCEPT !.refused = FALSE]

\* drain_queue_internal: the first that waits opens, on a driver started for it where none runs.
Drain(t, starts) ==
    IF t.queue = <<>> \/ t.turn # "none" \/ t.ending \/ t.down \/ t.held \/ (t.stopped /\ Fault # "startsstopped")
       \/ (t.out /\ ~t.pass)
    THEN t
    ELSE IF t.alive \/ (starts /\ ~t.missing) THEN Open([Start(t) EXCEPT !.queue = Tail(t.queue)], Head(t.queue))
    ELSE NoStart(t)

Runnable(t) == t.rec /\ t.turn = "none" /\ ~t.ending /\ ~t.held /\ ~t.stopped /\ ~t.refused
                 /\ (~t.out \/ t.pass)
Due(t) == Runnable(t) /\ t.left = 0

\* v1 recover, due: what it leaves is what the same poll goes on with.
Recover(t) ==
    LET q == IF t.work /\ ~Told(t.queue) THEN <<"w">> \o t.queue ELSE t.queue
        fresh == t.work /\ t.alive /\ ~t.kids       \* an idle driver is ended for a fresh one; one at work is kept
    IN [Settled(t) EXCEPT !.runs = Min(t.runs + 1, MaxRuns + 1), !.window = IF t.runs = 0 THEN Window ELSE t.window,
                          !.early = t.early \/ t.waited < Backoff[Min(t.runs + 1, MaxRuns)],
                          !.err = FALSE, !.down = FALSE, !.queue = q,
                          !.owed = IF t.alive THEN t.owed ELSE q # <<>>, !.seen = t.seen \/ ~t.alive,
                          !.ending = fresh, !.endLeft = IF fresh THEN EndWait ELSE 0]

\* start_owed_work, with no driver. The first poll after the server's start that finds something owed starts nothing: it
\* says to the bus that the old driver is gone, before a fresh one takes its place.
StartOwed(t, starts) ==
    IF ~t.owed \/ t.refused THEN t
    ELSE IF ~t.seen THEN [t EXCEPT !.seen = TRUE]
    ELSE LET pass == IF Fault = "dropspass" THEN FALSE ELSE t.pass
             due == t.queue # <<>> /\ ~t.held /\ ~t.stopped /\ (~t.out \/ pass) IN
         IF ~due /\ ~(Fault = "startsstopped" /\ t.queue # <<>> /\ ~t.held)
         \* Held-only waits for the next prompt and out-without-pass for a new one (restart.cpp:161-178):
         \* both stay owed; held together with out-without-pass clears, as starts_held does.
         THEN IF (t.held /\ t.queue # <<>> /\ ~t.stopped /\ (~t.out \/ pass))
                  \/ (~t.held /\ t.queue # <<>> /\ ~t.stopped /\ (t.out /\ ~pass))
              THEN [t EXCEPT !.pass = pass]
              ELSE [t EXCEPT !.owed = FALSE, !.pass = pass]
         ELSE IF Fault = "neverstarts" THEN t
         ELSE LET d == Drain([t EXCEPT !.down = FALSE, !.pass = pass], starts) IN
              \* A start that fails leaves the session down.
              IF d.alive \/ d.refused THEN d ELSE [d EXCEPT !.down = TRUE]

\* The driver has gone, and what ran in it.
Gone(t0) ==
    LET t == IF Fault = "losesqueue" THEN [t0 EXCEPT !.queue = <<>>] ELSE t0 IN
    [t EXCEPT !.alive = FALSE, !.ending = FALSE, !.endLeft = 0, !.turn = "none", !.kids = FALSE,
              !.stopping = FALSE, !.stoppedKids = FALSE, !.childWait = FALSE, !.stopLeft = 0,
              !.owed = t.queue # <<>>, !.seen = TRUE]

\* v1 forgetDue: the window passes with nothing owed and the AI well.
Forgot(t) == IF t.runs > 0 /\ ~t.rec /\ ~t.err /\ ~t.down /\ t.window = 0 THEN [t EXCEPT !.runs = 0] ELSE t

Aged(t, n) == [t EXCEPT !.left = Less(t.left, n), !.window = Less(t.window, n), !.stopLeft = Less(t.stopLeft, n),
                        !.endLeft = Less(t.endLeft, n),
                        !.waited = IF t.rec THEN Min(t.waited + n, Backoff[MaxRuns]) ELSE 0]
Stopping(t) == t.stopping \/ t.childWait
\* Recovery runs first. Even a poll that clears a stopped turn's error
\* must still apply its deadline before draining the queue.
AfterRecovery(t, starts) ==
    IF Stopping(t) /\ t.stopLeft = 0 /\ Fault # "hungstop" THEN Gone(t)
    ELSE Drain(t, starts)

\* A poll, n units after the last. `starts`: whether a driver can start now.
Polled(t0, starts) ==
    LET t == Forgot(t0) IN
    IF Due(t) /\ Fault # "neverdue" THEN
        LET r == Recover(t) IN IF r.alive THEN AfterRecovery(r, starts) ELSE StartOwed(r, starts)
    ELSE IF ~t.alive THEN StartOwed(t, starts)
    ELSE IF t.ending THEN IF t.endLeft = 0 THEN StartOwed(Gone(t), starts) ELSE t
    ELSE AfterRecovery(t, starts)
\* missed and late are judged by what came of the poll, not by what it meant to do.
Poll(n, starts) ==
    s' = LET t == Polled(Aged(s, n), starts) IN
         [t EXCEPT !.missed = s.missed \/ (starts /\ ~s.missing /\ ~s.refused /\ ~s.alive /\ s.seen /\ s.queue # <<>>
                                          /\ ~s.stopped /\ ~s.held /\ (~s.out \/ s.pass) /\ t.turn = "none"),
                   !.pushed = s.pushed \/ (s.refused /\ ~t.refused),
                   !.late = s.late \/ Due(t)]

\* The person's prompt. Behind an open turn, or a driver on its way out, it waits, first if it ends a stop; at rest it
\* opens a turn, or what waited before it does.
Person ==
    /\ Len(s.queue) < MaxQueue
    /\ s.alive \/ ~s.missing
    /\ LET t == [s EXCEPT !.stopped = FALSE, !.held = FALSE, !.fails = IF s.held THEN 0 ELSE s.fails] IN
       s' = IF s.turn # "none" \/ s.ending
            THEN [t EXCEPT !.queue = IF s.stopped THEN <<"p">> \o s.queue ELSE Append(s.queue, "p"),
                            !.pass = s.pass \/ s.out]
            ELSE IF s.stopped \/ s.queue = <<>> THEN Open(Start(t), "p")
            ELSE Drain([t EXCEPT !.queue = Append(s.queue, "p"), !.down = FALSE, !.pass = s.pass \/ s.out], TRUE)

\* The same behind what waits already, when no driver runs and none can start: it is kept, and the start is tried again
\* by the polls.
PersonFail ==
    /\ Len(s.queue) < MaxQueue
    /\ s.turn = "none" /\ ~s.alive /\ ~s.stopped /\ s.queue # <<>> /\ ~s.missing
    /\ LET t == FailedStart([s EXCEPT !.held = FALSE, !.fails = IF s.held THEN 0 ELSE s.fails,
                                      !.queue = Append(s.queue, "p")])
       IN s' = [t EXCEPT !.owed = Fault # "strands", !.seen = TRUE, !.refused = FALSE, !.pass = s.out]

\* The same where the start is refused: kept, first if it ends a stop, and said.
PersonRefused ==
    /\ Len(s.queue) < MaxQueue
    /\ s.turn = "none" /\ ~s.alive /\ s.missing
    /\ LET q == IF s.stopped THEN <<"p">> \o s.queue ELSE Append(s.queue, "p")
       IN s' = RefusedStart([s EXCEPT !.stopped = FALSE, !.held = FALSE, !.fails = IF s.held THEN 0 ELSE s.fails, !.queue = q, !.pass = s.out])

\* What a start needs goes, and comes back. A login that lands says so (clear_account_sign_in_hold): a start it refused,
\* or that was held after its failures, is made again. Of anything else nobody hears, and the next prompt tries.
Lacks == ~s.missing /\ s' = [s EXCEPT !.missing = TRUE]
Found == s.missing /\ s' = [s EXCEPT !.missing = FALSE]
Landed ==
    /\ s.missing /\ s.turn = "none"
    /\ LET t == [s EXCEPT !.missing = FALSE]
       IN s' = Drain(IF s.held \/ (s.refused /\ ~s.alive)
                    THEN [t EXCEPT !.refused = FALSE, !.held = FALSE, !.fails = 0, !.down = FALSE, !.owed = s.queue # <<>>, !.seen = TRUE]
                    ELSE t, TRUE)

\* The person prompted the AI in another tab of it: the stop ends here too, and what was held goes on.
StopOver ==
    /\ s.stopped
    /\ LET t == [s EXCEPT !.stopped = FALSE, !.refused = s.refused /\ s.queue = <<>>]
           u == IF s.alive THEN t ELSE [t EXCEPT !.owed = s.queue # <<>>, !.seen = TRUE]
       IN s' = Drain(u, TRUE)

\* Another AI's message given to a session with a turn open, or to a stopped one: it waits.
Peer ==
    /\ s.turn # "none" \/ s.stopped
    /\ Len(s.queue) < MaxQueue - 1     \* the bound leaves room for the person's prompt, which ends a stop
    /\ s' = [s EXCEPT !.queue = Append(s.queue, "m"), !.held = FALSE, !.fails = IF s.held THEN 0 ELSE s.fails]

TurnOver(t) ==
    LET wait == t.stopping /\ t.stoppedKids IN
    [t EXCEPT !.turn = "none", !.stopping = FALSE, !.childWait = wait,
              !.stopLeft = IF wait THEN t.stopLeft ELSE 0, !.fails = 0, !.done = TRUE]

\* The driver ends its turn; the next that waits opens, but not on a stopped AI.
\* This step and the next three come with a poll of their own, at the time of the last.
EndTurn == s.turn # "none" /\ s' = Drain([TurnOver(Forgot(s)) EXCEPT !.out = FALSE, !.pass = FALSE], TRUE)

\* The turn ends in an error of the harness's, no limit and no login. One the person had stopped is not told to go on.
FailTurn ==
    /\ s.turn # "none"
    /\ s' = Drain([Owe(TurnOver(Forgot(s)), ~s.stopping) EXCEPT !.err = TRUE, !.lost = ~s.stopping], TRUE)

\* A usage limit with no reset time ends the turn in error and parks the queue: nothing waiting is spent as its
\* own check until a new prompt carries the pass. No recovery is owed for what the limit cut (v1 rotationExhausted
\* arms its wake only with a reset ahead), and the wait begins anew.
LimitNoReset ==
    /\ s.turn # "none"
    /\ s' = Drain([TurnOver(Forgot(s)) EXCEPT !.err = TRUE, !.lost = FALSE, !.out = TRUE, !.pass = FALSE], TRUE)

\* The driver dies. One that had been ended with nothing open goes as it would have.
Crash ==
    /\ s.alive
    /\ s' = IF s.ending THEN StartOwed(Gone(s), TRUE)
            ELSE LET cut == s.turn # "none"
                     goes == cut /\ ~s.stopping
                     t == IF s.done THEN Gone(Forgot(s)) ELSE FailedStart(Gone(Forgot(s)))
                 IN Drain([Owe(t, goes) EXCEPT !.err = TRUE, !.down = cut \/ s.kids, !.lost = s.lost \/ goes], TRUE)

\* A first positive report can arrive after Done. If the session is still
\* stopped the children get a deadline from that report. While the stopped
\* turn is open its existing deadline covers them instead.
Kids ==
    /\ s.alive /\ ~s.ending
    /\ LET late == ~s.kids /\ s.turn = "none" /\ s.stopped
       IN s' = [Forgot(s) EXCEPT !.kids = ~s.kids, !.stoppedKids = ~s.kids /\ (s.stopping \/ s.stopped),
                                  !.childWait = late,
                                  !.stopLeft = IF s.stopping THEN s.stopLeft ELSE IF late THEN StopWait ELSE 0]

\* A new turn adds a child before the previous group finishes. The count
\* remains positive, but the group now includes work the person did not stop.
FreshChild ==
    /\ s.kids /\ s.stoppedKids /\ s.turn # "none" /\ ~s.stopping /\ ~s.stopped
    /\ s' = [Forgot(s) EXCEPT !.stoppedKids = FALSE]

\* A stop keeps other AIs' messages and cancels the continuation. The turn
\* and its children share one deadline. A repeat cannot extend it.
Stop ==
    s' = [s EXCEPT !.stopped = TRUE, !.queue = SelectSeq(s.queue, LAMBDA k : k = "m"), !.work = FALSE, !.lost = FALSE,
                   !.pass = IF \E i \in 1..Len(s.queue) : s.queue[i] # "m" THEN FALSE ELSE s.pass,
                   !.stopping = s.turn # "none", !.stoppedKids = s.kids,
                   !.childWait = s.turn = "none" /\ s.kids,
                   !.stopLeft = IF Stopping(s) THEN s.stopLeft
                                ELSE IF s.turn # "none" \/ s.kids THEN StopWait ELSE 0]

\* A new prompt can lift the session stop before the old turn ends. Its cancellation
\* still covers the turn and its children (sessions.cpp stopped_open_turn).
Restart ==
    LET cut == (~s.stopping /\ s.turn # "none") \/ (s.kids /\ ~s.stoppedKids) \/ (s.rec /\ s.work)
        marked == \/ (~s.stopping \/ Fault = "resumescancelled") /\ s.turn # "none"
                  \/ (~s.stoppedKids \/ Fault = "resumescancelled") /\ s.kids /\ Fault # "forgetschildren"
                  \/ Fault = "childafterdone" /\ s.done /\ s.turn = "none" /\ s.stoppedKids
                  \/ s.rec /\ s.work /\ Fault # "forgetsgoon"
        again == Fault = "toldtwice" /\ Told(s.queue)
        q == IF ~s.stopped /\ ((marked /\ ~Told(s.queue)) \/ again) THEN <<"w">> \o s.queue ELSE s.queue
    IN s' = [Settled(Gone(s)) EXCEPT !.queue = q, !.owed = q # <<>>, !.seen = FALSE, !.fails = 0, !.held = FALSE,
                                     !.done = FALSE, !.runs = 0, !.window = 0, !.lost = cut /\ ~s.stopped,
                                     !.err = s.err /\ s.out, !.refused = FALSE, !.pass = FALSE,
                                     !.down = Fault = "idledown" /\ s.alive]

Next == \/ Person \/ PersonFail \/ PersonRefused \/ Lacks \/ Found \/ Landed \/ StopOver \/ Peer \/ EndTurn \/ FailTurn \/ LimitNoReset \/ Crash \/ Kids \/ FreshChild \/ Stop \/ Restart
        \/ \E n \in Passes \cup {0}, starts \in BOOLEAN : Poll(n, starts)

Spec == Init /\ [][Next]_vars

\* Isolate the post-Done path of a_cancelled_child_outlives_its_turn.
\* The sibling lifts the stop only after Done, with the child still reported.
ChildAfterDoneNext ==
    /\ s.queue = <<>>
    /\ IF ~s.alive THEN Person
       ELSE IF ~s.kids THEN Kids
       ELSE IF s.stopping THEN EndTurn
       ELSE IF s.turn # "none" THEN Stop
       ELSE IF s.stopped THEN StopOver
       ELSE Restart
ChildAfterDoneSpec == Init /\ [][ChildAfterDoneNext]_vars

TypeOK ==
    /\ s.turn \in Kinds \cup {"none"}
    /\ Len(s.queue) <= MaxQueue + 1 /\ \A n \in 1..Len(s.queue) : s.queue[n] \in Kinds
    \* At most one driver, and nothing runs without it.
    /\ (s.turn # "none" \/ s.kids \/ s.ending) => s.alive
    /\ s.ending => s.turn = "none" /\ ~s.kids
    /\ s.stopping => s.turn # "none"
    /\ s.stoppedKids => s.kids
    /\ s.childWait => (s.stoppedKids /\ s.turn = "none")
    /\ s.work => s.rec
    /\ s.out \in BOOLEAN /\ s.pass \in BOOLEAN

\* What was left owed starts at the first poll that can start it, with nobody prompting.
OwedStarts == ~s.missed
StoppedOpensNothing == ~s.broke
\* A cancelled turn cannot add a continuation, even after the session stop ends.
CancelledStaysCancelled ==
    [][((s.stopping \/ (s.stoppedKids /\ s.turn = "none")) /\ ~s.work /\ ~Told(s.queue)) => ~Told(s'.queue)]_vars
\* What waits with no driver is owed a start: no prompt is accepted and then left to the next one.
WaitingIsOwed == s.queue # <<>> /\ ~s.alive /\ ~s.stopped /\ ~s.held => s.owed \/ s.refused \/ (s.out /\ ~s.pass)
\* The rule of the two. A start is called refused only where something was missing: a failed one is owed its next try
\* (WaitingIsOwed) and is made (OwedStarts).
FailedIsTried == ~s.wrongly
RefusedCountsNothing == ~s.counted
RefusedWaits == ~s.pushed
\* One word to go on at a time, however often the server restarts.
ToldOnce == Len(SelectSeq(s.queue, LAMBDA k : k = "w")) <= 1
\* Work that was cut goes on: by a word that waits, by what waits (its turn settles it), by a recovery owed. Else only
\* the recoveries or the starts are spent, and the person's prompt is the next.
CutIsTold == s.lost => s.queue # <<>> \/ (s.rec /\ s.work) \/ s.held \/ s.runs >= MaxRuns
\* A recovery whose time has come and that can run has run in that poll.
RecoversInTime == ~s.late
RetrySpaced == ~s.early
RetriesBounded == s.runs <= MaxRuns
StartsBounded == s.fails <= MaxFails
\* An AI shown down is one that comes back by itself, or whose tries are spent, or that the person stopped.
DownIsOwed == s.down => s.rec \/ s.owed \/ s.held \/ s.stopped \/ s.runs >= MaxRuns \/ s.refused
\* A stopped turn and any children it leaves must end on the same budget.
StopEnds == ~(Stopping(s) /\ s.stopLeft = 0)

\* Another AI's message leaves the queue only to open its turn, the person's prompt only so or at the person's stop.
Count(q, k) == Len(SelectSeq(q, LAMBDA x : x = k))
NothingLost ==
    [][/\ Count(s'.queue, "m") < Count(s.queue, "m") =>
            Count(s'.queue, "m") = Count(s.queue, "m") - 1 /\ s'.turn = "m"
       /\ Count(s'.queue, "p") < Count(s.queue, "p") /\ s'.stopped = s.stopped =>
            (s.stopped /\ s'.queue = SelectSeq(s.queue, LAMBDA k : k = "m"))
            \/ (Count(s'.queue, "p") = Count(s.queue, "p") - 1 /\ s'.turn = "p")]_vars
=============================================================================
