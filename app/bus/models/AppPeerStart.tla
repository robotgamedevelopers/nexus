---------------------------- MODULE AppPeerStart ----------------------------
(* Roadmap row 2.6 (t-sp-peer-start): another AI's message to an AI whose     *)
(* driver is not running, and the bus's holds fed from driver state with a    *)
(* next-attempt time. One recipient session; its mail from other AIs.         *)
(*                                                                            *)
(* v1.0.80 (src/sync/hub.cpp:2077-2149, src/server/supervisor.cpp:865-932,    *)
(* 1893-1929, 2173): a message is held, with no attempt, while the person     *)
(* stopped the AI, its account is signed out, or it is out of credits until a *)
(* time ahead; otherwise a driver that is not running is started for it at    *)
(* once. A driver that ends before it finishes a turn is a failed start; after *)
(* MaxFailedStarts in a row nothing starts it until the next prompt, the      *)
(* person's or another AI's, which tries again from 0.                        *)
(*                                                                            *)
(* The code (app/drivers/peer_start.h, sessions.cpp, app/bus/bus.cpp          *)
(* set_driver_holds and retry_at_, app/engine/engine.cpp EngineBusWakeSink):  *)
(*   Feed     BusEngine::set_driver_holds: held mail follows the holds.       *)
(*   Dispatch dispatch_session and the sink: not before retryAt; a hold, a    *)
(*            failed start, a held start, or a start and a delivery.          *)
(*   retryAt  BusEngine::retry_at_ (0: the next pass; Never: new mail).       *)
(*                                                                            *)
(* Fault names one wrong thing the code could do; each must break the        *)
(* invariant its witness names (witnesses/WAppPeerStart*.cfg).                *)
EXTENDS Naturals

CONSTANTS MaxMsgs, MaxTime, MaxFailedStarts, Fault

Faults == {"none", "startsstopped", "startssignedout", "startscredits", "endlessstarts", "retryeverytick", "nofeed"}
ASSUME Fault \in Faults
ASSUME MaxMsgs \in 1..4 /\ MaxTime \in 1..6 /\ MaxFailedStarts \in 1..4

Never == MaxTime + 1
Msgs == 1..MaxMsgs
Stages == {"unused", "queued", "held", "wake_failed", "delivered"}

VARIABLES
    clock,          \* the bus clock (ManualClock in the walk)
    running,        \* SessionSnapshot::driver_alive /\ ~driver_down
    turn,           \* SessionSnapshot::open_turn # 0
    finished,       \* Runtime::finished_since_start
    stopped,        \* SessionSnapshot::stopped_by_person (BusState.stopped)
    signedOut,      \* SessionSnapshot::sign_in_held
    creditsUntil,   \* the credit hold's end (peer_start.h credits_hold_until_ms), 0: none
    failing,        \* the outside world: the next start ends before it finishes a turn
    failedStarts,   \* SessionSnapshot::failed_starts, 0..MaxFailedStarts
    startsHeld,     \* SessionSnapshot::starts_held
    stage,          \* [Msgs -> Stages], BusMessage::stage
    tried,          \* [Msgs -> BOOLEAN], given to the sink before (BusMessage::turn # 0)
    given,          \* [Msgs -> 0..2]: times each message was given to a turn (history)
    retryAt,        \* BusEngine::retry_at_ for the session, 0..Never
    startsSinceMail,     \* history: driver starts since the last new mail or prompt
    startedWhileHeld,    \* history: a start while a hold held
    attemptedWhileHeld,  \* history: a dispatch attempt while a hold held
    attemptedEarly       \* history: a dispatch attempt before retryAt

vars == <<clock, running, turn, finished, stopped, signedOut, creditsUntil, failing, failedStarts, startsHeld,
          stage, tried, given, retryAt, startsSinceMail, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>
hist == <<startsSinceMail, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>

\* What holds another AI's message: the truth, and what the code reads (a fault drops one reason).
Held(st, so, cu, c) == st \/ so \/ cu > c
CodeHeld(st, so, cu, c) == (st /\ Fault # "startsstopped") \/ (so /\ Fault # "startssignedout") \/
                           (cu > c /\ Fault # "startscredits")

\* Feed: held mail follows the holds (set_driver_holds; release_held_if_ready_locked). Under "nofeed" nothing is held.
Refed(st, so, cu, c) ==
    [m \in Msgs |-> IF Fault # "nofeed" /\ CodeHeld(st, so, cu, c) /\ stage[m] \in {"queued", "wake_failed"} THEN "held"
                    ELSE IF stage[m] = "held" /\ ~CodeHeld(st, so, cu, c) THEN "queued"
                    ELSE stage[m]]

TypeOK ==
    /\ clock \in 0..MaxTime /\ running \in BOOLEAN /\ turn \in BOOLEAN /\ finished \in BOOLEAN
    /\ stopped \in BOOLEAN /\ signedOut \in BOOLEAN /\ creditsUntil \in 0..MaxTime /\ failing \in BOOLEAN
    /\ failedStarts \in 0..MaxFailedStarts /\ startsHeld \in BOOLEAN
    /\ stage \in [Msgs -> Stages] /\ tried \in [Msgs -> BOOLEAN] /\ given \in [Msgs -> 0..2] /\ retryAt \in 0..Never
    /\ startsSinceMail \in Nat /\ startedWhileHeld \in BOOLEAN /\ attemptedWhileHeld \in BOOLEAN
    /\ attemptedEarly \in BOOLEAN

Init ==
    /\ clock = 0 /\ running = FALSE /\ turn = FALSE /\ finished = FALSE
    /\ stopped = FALSE /\ signedOut = FALSE /\ creditsUntil = 0 /\ failing = FALSE
    /\ failedStarts = 0 /\ startsHeld = FALSE
    /\ stage = [m \in Msgs |-> "unused"] /\ tried = [m \in Msgs |-> FALSE] /\ given = [m \in Msgs |-> 0] /\ retryAt = 0
    /\ startsSinceMail = 0 /\ startedWhileHeld = FALSE /\ attemptedWhileHeld = FALSE /\ attemptedEarly = FALSE

\* Another AI sends: held if a hold holds it (BusEngine::send, compute_hold_reason); new mail clears retryAt.
Send ==
    \E m \in Msgs :
        /\ stage[m] = "unused" /\ \A k \in Msgs : k < m => stage[k] # "unused"
        /\ stage' = [stage EXCEPT ![m] = IF Fault # "nofeed" /\ CodeHeld(stopped, signedOut, creditsUntil, clock)
                                         THEN "held" ELSE "queued"]
        /\ retryAt' = 0
        /\ startsSinceMail' = 0
        /\ UNCHANGED <<clock, running, turn, finished, stopped, signedOut, creditsUntil, failing, failedStarts,
                       startsHeld, tried, given, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>

\* The bus's pass for the session, and the sink's answer (EngineBusWakeSink::deliver). No turn is open: mail into an
\* open turn is the steer path, not this row's.
Dispatch ==
    LET batch == {m \in Msgs : stage[m] \in {"queued", "wake_failed"}}
        isNew == \E m \in batch : ~tried[m]
        held == Held(stopped, signedOut, creditsUntil, clock)
    IN
    /\ batch # {} /\ ~turn
    /\ clock >= retryAt \/ Fault = "retryeverytick"
    /\ attemptedEarly' = (attemptedEarly \/ clock < retryAt)
    /\ tried' = [m \in Msgs |-> tried[m] \/ m \in batch]
    /\ attemptedWhileHeld' = (attemptedWhileHeld \/ held)
    /\ IF CodeHeld(stopped, signedOut, creditsUntil, clock)
       THEN \* The sink's backstop (peer_start): busy, not before the hold's time, or until new mail.
            /\ stage' = [m \in Msgs |-> IF m \in batch THEN "queued" ELSE stage[m]]
            /\ retryAt' = IF creditsUntil > clock THEN creditsUntil ELSE Never
            /\ UNCHANGED <<running, turn, finished, failedStarts, startsHeld, given, startsSinceMail, startedWhileHeld>>
       ELSE IF running
       THEN /\ stage' = [m \in Msgs |-> IF m \in batch THEN "delivered" ELSE stage[m]]
            /\ given' = [m \in Msgs |-> IF m \in batch THEN given[m] + 1 ELSE given[m]]
            /\ turn' = TRUE /\ retryAt' = 0
            /\ UNCHANGED <<running, finished, failedStarts, startsHeld, startsSinceMail, startedWhileHeld>>
       ELSE IF startsHeld /\ ~isNew
       THEN \* Starts held, and no new mail: a failed wake, not again until new mail.
            /\ stage' = [m \in Msgs |-> IF m \in batch THEN "wake_failed" ELSE stage[m]]
            /\ retryAt' = Never
            /\ UNCHANGED <<running, turn, finished, failedStarts, startsHeld, given, startsSinceMail, startedWhileHeld>>
       ELSE \* A start (submit_prompt; any prompt lifts a held start and its count).
            /\ startsSinceMail' = startsSinceMail + 1
            /\ startedWhileHeld' = (startedWhileHeld \/ held)
            /\ IF failing
               THEN \* It ends before it finishes a turn: one more failed start (sessions.cpp, the reap).
                    LET n == IF startsHeld THEN 1 ELSE failedStarts + 1
                    IN /\ failedStarts' = IF Fault = "endlessstarts" THEN 0 ELSE n
                       /\ startsHeld' = (Fault # "endlessstarts" /\ n >= MaxFailedStarts)
                       /\ stage' = [m \in Msgs |-> IF m \in batch THEN "wake_failed" ELSE stage[m]]
                       /\ retryAt' = 0
                       /\ UNCHANGED <<running, turn, finished, given>>
               ELSE /\ running' = TRUE /\ finished' = FALSE /\ turn' = TRUE
                    /\ failedStarts' = IF startsHeld THEN 0 ELSE failedStarts
                    /\ startsHeld' = FALSE
                    /\ stage' = [m \in Msgs |-> IF m \in batch THEN "delivered" ELSE stage[m]]
                    /\ given' = [m \in Msgs |-> IF m \in batch THEN given[m] + 1 ELSE given[m]]
                    /\ retryAt' = 0
    /\ UNCHANGED <<clock, stopped, signedOut, creditsUntil, failing>>

\* The turn finishes (Done): the driver's end is no failed start now, and the count starts again.
TurnDone ==
    /\ turn /\ turn' = FALSE /\ finished' = TRUE /\ failedStarts' = 0
    /\ UNCHANGED <<clock, running, stopped, signedOut, creditsUntil, failing, startsHeld, stage, tried, given, retryAt>>
    /\ UNCHANGED hist

\* The driver ends: idle after a finished turn, or in a turn (a crash), which is a failed start if none finished.
DriverEnds ==
    /\ running /\ running' = FALSE /\ turn' = FALSE
    /\ LET counted == ~finished /\ ~signedOut
           n == failedStarts + 1
       IN /\ failedStarts' = IF counted /\ Fault # "endlessstarts" THEN n ELSE failedStarts
          /\ startsHeld' = (startsHeld \/ (counted /\ Fault # "endlessstarts" /\ n >= MaxFailedStarts))
    /\ UNCHANGED <<clock, finished, stopped, signedOut, creditsUntil, failing, stage, tried, given, retryAt>>
    /\ UNCHANGED hist

\* The outside world and the person. Each change of holds refeeds the bus and clears retryAt (set_driver_holds). Mail
\* it releases that was never tried is new mail when it goes, as v1's deliverHeld gives it to prompt() (hub.cpp:2131);
\* mail tried before is not.
Holds(st, so, cu) ==
    /\ stopped' = st /\ signedOut' = so /\ creditsUntil' = cu
    /\ stage' = Refed(st, so, cu, clock)
    /\ retryAt' = 0
    /\ UNCHANGED <<tried, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>

\* The person's stop ends the turn; the driver ends when it ends (DriverEnds).
PersonStops == /\ ~stopped /\ Holds(TRUE, signedOut, creditsUntil) /\ turn' = FALSE
               /\ UNCHANGED <<clock, running, finished, failing, failedStarts, startsHeld, given, startsSinceMail>>
\* The person's prompt ends the stop and is a prompt: a held start and its count are lifted (supervisor.cpp:927-932).
PersonPrompts == /\ Holds(FALSE, signedOut, creditsUntil)
                 /\ startsHeld' = FALSE /\ failedStarts' = IF startsHeld THEN 0 ELSE failedStarts
                 /\ startsSinceMail' = 0
                 /\ UNCHANGED <<clock, running, turn, finished, failing, given>>
\* A missing login, and a usage limit with a reset time ahead, end the turn and leave the driver down (sessions.cpp:
\* NoCredential and UsageLimit set driver_down).
SignOut == /\ ~signedOut /\ Holds(stopped, TRUE, creditsUntil) /\ running' = FALSE /\ turn' = FALSE
           /\ UNCHANGED <<clock, finished, failing, failedStarts, startsHeld, given, startsSinceMail>>
SignIn == /\ signedOut /\ Holds(stopped, FALSE, creditsUntil)
          /\ UNCHANGED <<clock, running, turn, finished, failing, failedStarts, startsHeld, given, startsSinceMail>>
CreditsOut(t) == /\ t > clock /\ creditsUntil = 0 /\ Holds(stopped, signedOut, t) /\ running' = FALSE /\ turn' = FALSE
                 /\ UNCHANGED <<clock, finished, failing, failedStarts, startsHeld, given, startsSinceMail>>
\* Time passes; a credit hold whose time has come ends, and the feed releases what it held.
Tick == /\ clock < MaxTime /\ clock' = clock + 1
        /\ creditsUntil' = IF creditsUntil > 0 /\ creditsUntil <= clock + 1 THEN 0 ELSE creditsUntil
        /\ stage' = Refed(stopped, signedOut, creditsUntil', clock + 1)
        /\ retryAt' = IF creditsUntil' # creditsUntil THEN 0 ELSE retryAt
        /\ UNCHANGED <<running, turn, finished, stopped, signedOut, failing, failedStarts, startsHeld, tried, given>>
        /\ UNCHANGED hist
Breaks == /\ failing' = ~failing
          /\ UNCHANGED <<clock, running, turn, finished, stopped, signedOut, creditsUntil, failedStarts, startsHeld,
                         stage, tried, given, retryAt>>
          /\ UNCHANGED hist

Next == Send \/ Dispatch \/ TurnDone \/ DriverEnds \/ PersonStops \/ PersonPrompts \/ SignOut \/ SignIn
        \/ (\E t \in 1..MaxTime : CreditsOut(t)) \/ Tick \/ Breaks

Spec == Init /\ [][Next]_vars

\* Nothing starts the driver for another AI's message while a hold holds it: the person stopped it ("mail starts a
\* driver the person stopped"), its account is signed out, or it is out of credits until a time ahead.
NoStartWhileHeld == ~startedWhileHeld
\* A held message costs no attempt: the bus does not try it while the hold holds.
NoAttemptWhileHeld == ~attemptedWhileHeld
\* Nothing is tried before the time the driver gave (no retry every pass).
NoAttemptBeforeRetry == ~attemptedEarly
\* At most MaxFailedStarts starts between one new message or prompt and the next.
StartsBounded == startsSinceMail <= MaxFailedStarts
\* Each message is given to a turn at most once, and none is lost.
GivenOnce == \A m \in Msgs : given[m] <= 1
NeverLost == \A m \in Msgs : (stage[m] = "delivered") <=> (given[m] = 1)
\* A message is held only while something holds it (no hold outlives its reason).
HeldOnlyWhileHeld == \A m \in Msgs : stage[m] = "held" => CodeHeld(stopped, signedOut, creditsUntil, clock)

\* Bounds the history counter for TLC under a fault that never holds starts (endlessstarts).
Bounded == startsSinceMail <= MaxFailedStarts + 1

=============================================================================
