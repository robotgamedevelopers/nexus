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
(*            failed start, a held start, a start and a delivery, or, with a  *)
(*            turn open, a delivery into that turn (steer_open_turn).         *)
(*   retryAt  BusEngine::retry_at_ (0: the next pass; Never: new mail).       *)
(*                                                                            *)
(* The walk (app/tests/peer_start_walk.cpp, AppPeerStartTrace.tla) binds this *)
(* module to the code: each recorded step is one action below, followed by   *)
(* the engine's ticks until one does nothing, each a poll (Reap) and two      *)
(* passes of the bus (Dispatch), as the engine settles.                       *)
(* Every action is what the code does in one engine settle after that event:  *)
(* the person's stop is the stop and the turn's end the driver reports for    *)
(* it. A start the bus makes that fails is two steps, as in the code: the     *)
(* start, whose write fails, and the next poll's reap (Reap); a pass between  *)
(* them finds the driver still held alive and is answered busy.               *)
(*                                                                            *)
(* Fault names one wrong thing the code could do; each must break the        *)
(* invariant its witness names (witnesses/WAppPeerStart*.cfg). Defects names   *)
(* what of the code is known to depart from v1's rule; with none the module   *)
(* is the rule (AppPeerStart.cfg and the witnesses), and the trace names the  *)
(* ones the code has (AppPeerStartTrace.cfg). A name leaves that list when    *)
(* its defect is fixed.                                                       *)
(*   CreditsEndCounts  a driver that ends after a usage limit with a reset    *)
(*                     time ahead is counted as a failed start (sessions.cpp  *)
(*                     poll_session counts every end without a finished turn  *)
(*                     unless the login is missing); v1 holds the start then  *)
(*                     (supervisor.cpp:545-547) and counts nothing (:1893).   *)
(*   PromptKeepsRetry  the person's stop and prompt leave the bus's retry     *)
(*                     time (BusEngine::stop_by_person and prompted_by_person *)
(*                     never clear retry_at_), so mail that waited for new    *)
(*                     mail still waits after the person's prompt lifts a     *)
(*                     held start; v1 gives it with the next turn             *)
(*                     (supervisor.cpp:927-932, 2605-2632).                   *)
EXTENDS Naturals

CONSTANTS MaxMsgs, MaxTime, MaxFailedStarts, Fault, Defects

Faults == {"none", "startsstopped", "startssignedout", "startscredits", "endlessstarts", "retryeverytick", "nofeed"}
DefectNames == {"CreditsEndCounts", "PromptKeepsRetry"}
ASSUME Fault \in Faults /\ Defects \subseteq DefectNames
\* Model checking keeps these small (AppPeerStart.cfg); a trace sets them to the walk's own message count and time.
ASSUME MaxMsgs \in Nat \ {0} /\ MaxTime \in Nat \ {0} /\ MaxFailedStarts \in 1..4

Never == MaxTime + 1
Msgs == 1..MaxMsgs
Stages == {"unused", "queued", "held", "wake_failed", "delivered"}

VARIABLES
    clock,          \* the bus clock (ManualClock in the walk)
    running,        \* SessionSnapshot::driver_alive /\ ~driver_down
    dead,           \* the driver started last has already ended, and is reaped at the next poll (Reap)
    turn,           \* SessionSnapshot::open_turn # 0
    finished,       \* Runtime::finished_since_start
    stopped,        \* SessionSnapshot::stopped_by_person (BusState.stopped)
    signedOut,      \* SessionSnapshot::sign_in_held
    creditsUntil,   \* the credit hold's end (peer_start.h credits_hold_until_ms), 0: none
    wakeOwed,       \* SessionSnapshot::wake_pending: the usage limit's own wake, owed at its reset
    failing,        \* the outside world: the next start ends before it finishes a turn
    failedStarts,   \* SessionSnapshot::failed_starts, 0..MaxFailedStarts
    startsHeld,     \* SessionSnapshot::starts_held
    stage,          \* [Msgs -> Stages], BusMessage::stage
    tried,          \* [Msgs -> BOOLEAN], given to the sink before (BusMessage::turn # 0)
    given,          \* [Msgs -> 0..2]: times each message was given to a turn (history)
    retryAt,        \* BusEngine::retry_at_ for the session, 0..Never
    started,        \* history: the last action started a driver (any start: mail, the person's, a wake)
    startsSinceMail,     \* history: starts for another AI's message since the last new mail or prompt
    startedWhileHeld,    \* history: a start while a hold held
    attemptedWhileHeld,  \* history: a dispatch attempt while a hold held
    attemptedEarly       \* history: a dispatch attempt before retryAt

vars == <<clock, running, dead, turn, finished, stopped, signedOut, creditsUntil, wakeOwed, failing, failedStarts, startsHeld,
          stage, tried, given, retryAt, started, startsSinceMail, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>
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

\* A driver's end, counted as a failed start or not; the MaxFailedStarts-th in a row holds the starts.
Count(counted) ==
    LET n == failedStarts + 1
    IN /\ failedStarts' = IF counted /\ Fault # "endlessstarts" THEN n ELSE failedStarts
       /\ startsHeld' = (startsHeld \/ (counted /\ Fault # "endlessstarts" /\ n >= MaxFailedStarts))

TypeOK ==
    /\ clock \in 0..MaxTime /\ running \in BOOLEAN /\ dead \in BOOLEAN /\ turn \in BOOLEAN /\ finished \in BOOLEAN
    /\ stopped \in BOOLEAN /\ signedOut \in BOOLEAN /\ creditsUntil \in 0..MaxTime /\ wakeOwed \in BOOLEAN
    /\ failing \in BOOLEAN /\ failedStarts \in 0..MaxFailedStarts /\ startsHeld \in BOOLEAN
    /\ stage \in [Msgs -> Stages] /\ tried \in [Msgs -> BOOLEAN] /\ given \in [Msgs -> 0..2] /\ retryAt \in 0..Never
    /\ started \in BOOLEAN /\ startsSinceMail \in Nat /\ startedWhileHeld \in BOOLEAN /\ attemptedWhileHeld \in BOOLEAN
    /\ attemptedEarly \in BOOLEAN

Init ==
    /\ clock = 0 /\ running = FALSE /\ dead = FALSE /\ turn = FALSE /\ finished = FALSE
    /\ stopped = FALSE /\ signedOut = FALSE /\ creditsUntil = 0 /\ wakeOwed = FALSE /\ failing = FALSE
    /\ failedStarts = 0 /\ startsHeld = FALSE
    /\ stage = [m \in Msgs |-> "unused"] /\ tried = [m \in Msgs |-> FALSE] /\ given = [m \in Msgs |-> 0] /\ retryAt = 0
    /\ started = FALSE
    /\ startsSinceMail = 0 /\ startedWhileHeld = FALSE /\ attemptedWhileHeld = FALSE /\ attemptedEarly = FALSE

\* Another AI sends: held if a hold holds it (BusEngine::send, compute_hold_reason); new mail clears retryAt.
Send ==
    \E m \in Msgs :
        /\ stage[m] = "unused" /\ \A k \in Msgs : k < m => stage[k] # "unused"
        /\ stage' = [stage EXCEPT ![m] = IF Fault # "nofeed" /\ CodeHeld(stopped, signedOut, creditsUntil, clock)
                                         THEN "held" ELSE "queued"]
        /\ retryAt' = 0
        /\ startsSinceMail' = 0
        /\ started' = FALSE
        /\ UNCHANGED <<clock, running, turn, finished, stopped, signedOut, creditsUntil, wakeOwed, failing,
                       failedStarts, startsHeld, tried, given, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>

\* The bus's pass for the session, and the sink's answer (EngineBusWakeSink::deliver).
DispatchEnabled ==
    /\ \E m \in Msgs : stage[m] \in {"queued", "wake_failed"}
    /\ clock >= retryAt \/ Fault = "retryeverytick"

Dispatch ==
    LET batch == {m \in Msgs : stage[m] \in {"queued", "wake_failed"}}
        isNew == \E m \in batch : ~tried[m]
        held == Held(stopped, signedOut, creditsUntil, clock)
    IN
    /\ DispatchEnabled
    /\ attemptedEarly' = (attemptedEarly \/ clock < retryAt)
    /\ tried' = [m \in Msgs |-> tried[m] \/ m \in batch]
    /\ attemptedWhileHeld' = (attemptedWhileHeld \/ held)
    /\ IF CodeHeld(stopped, signedOut, creditsUntil, clock)
       THEN \* The sink's backstop (peer_start): busy, not before the hold's time, or until new mail.
            /\ stage' = [m \in Msgs |-> IF m \in batch THEN "queued" ELSE stage[m]]
            /\ retryAt' = IF creditsUntil > clock THEN creditsUntil ELSE Never
            /\ started' = FALSE
            /\ UNCHANGED <<running, dead, turn, finished, failedStarts, startsHeld, given, startsSinceMail,
                           startedWhileHeld>>
       ELSE IF running /\ dead
       THEN \* The driver just started has ended and is not reaped yet: the session manager holds it alive, the turn's
            \* write fails, and the sink answers busy (BusyRetryLater): tried again at the next pass.
            /\ stage' = [m \in Msgs |-> IF m \in batch THEN "queued" ELSE stage[m]]
            /\ retryAt' = 0
            /\ started' = FALSE
            /\ UNCHANGED <<running, dead, turn, finished, failedStarts, startsHeld, given, startsSinceMail,
                           startedWhileHeld>>
       ELSE IF running
       THEN \* Into the open turn (steer_open_turn), or a turn of its own.
            /\ stage' = [m \in Msgs |-> IF m \in batch THEN "delivered" ELSE stage[m]]
            /\ given' = [m \in Msgs |-> IF m \in batch THEN given[m] + 1 ELSE given[m]]
            /\ turn' = TRUE /\ retryAt' = 0
            /\ started' = FALSE
            /\ UNCHANGED <<running, dead, finished, failedStarts, startsHeld, startsSinceMail, startedWhileHeld>>
       ELSE IF startsHeld /\ ~isNew
       THEN \* Starts held, and no new mail: a failed wake, not again until new mail.
            /\ stage' = [m \in Msgs |-> IF m \in batch THEN "wake_failed" ELSE stage[m]]
            /\ retryAt' = Never
            /\ started' = FALSE
            /\ UNCHANGED <<running, dead, turn, finished, failedStarts, startsHeld, given, startsSinceMail,
                           startedWhileHeld>>
       ELSE \* A start (submit_prompt; any prompt lifts a held start and its count).
            /\ startsSinceMail' = startsSinceMail + 1
            /\ startedWhileHeld' = (startedWhileHeld \/ held)
            /\ started' = TRUE
            /\ failedStarts' = IF startsHeld THEN 0 ELSE failedStarts
            /\ startsHeld' = FALSE
            /\ running' = TRUE /\ finished' = FALSE
            /\ IF failing
               THEN \* It ends before it reads the turn: the write fails, a failed wake, tried again at the next pass;
                    \* the next poll reaps it as a failed start (Reap).
                    /\ dead' = TRUE
                    /\ stage' = [m \in Msgs |-> IF m \in batch THEN "wake_failed" ELSE stage[m]]
                    /\ retryAt' = 0
                    /\ UNCHANGED <<turn, given>>
               ELSE /\ turn' = TRUE /\ dead' = FALSE
                    /\ stage' = [m \in Msgs |-> IF m \in batch THEN "delivered" ELSE stage[m]]
                    /\ given' = [m \in Msgs |-> IF m \in batch THEN given[m] + 1 ELSE given[m]]
                    /\ retryAt' = 0
    /\ UNCHANGED <<clock, stopped, signedOut, creditsUntil, wakeOwed, failing>>

\* The poll that reaps the driver that ended at its start (sessions.cpp poll_session): a failed start, the
\* MaxFailedStarts-th in a row holds the starts.
Reap ==
    /\ dead /\ dead' = FALSE /\ running' = FALSE /\ started' = FALSE
    /\ Count(~finished /\ ~signedOut)
    /\ UNCHANGED <<clock, turn, finished, stopped, signedOut, creditsUntil, wakeOwed, failing, stage, tried, given,
                   retryAt>>
    /\ UNCHANGED hist

\* The turn finishes (Done): the driver's end is no failed start now, and the count starts again.
TurnDone ==
    /\ turn /\ turn' = FALSE /\ finished' = TRUE /\ failedStarts' = 0 /\ started' = FALSE
    /\ UNCHANGED <<clock, running, stopped, signedOut, creditsUntil, wakeOwed, failing, startsHeld, stage, tried, given,
                   retryAt>>
    /\ UNCHANGED hist

\* The driver ends: idle after a finished turn, or in a turn (a crash), which is a failed start if none finished.
DriverEnds ==
    /\ running /\ running' = FALSE /\ turn' = FALSE /\ started' = FALSE
    /\ Count(~finished /\ ~signedOut)
    /\ UNCHANGED <<clock, finished, stopped, signedOut, creditsUntil, wakeOwed, failing, stage, tried, given, retryAt>>
    /\ UNCHANGED hist

\* The outside world and the person. A change of the driver's holds refeeds the bus and clears retryAt
\* (set_driver_holds); the person's stop and prompt clear it too, unless PromptKeepsRetry. Mail it releases that was
\* never tried is new mail when it goes, as v1's deliverHeld gives it to prompt() (hub.cpp:2131); mail tried before is
\* not.
Holds(st, so, cu, clears) ==
    /\ stopped' = st /\ signedOut' = so /\ creditsUntil' = cu
    /\ stage' = Refed(st, so, cu, clock)
    /\ retryAt' = IF clears THEN 0 ELSE retryAt
    /\ UNCHANGED <<tried, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>
PersonClears == "PromptKeepsRetry" \notin Defects

\* A turn of the driver's own that is owed (the usage limit's wake, at its reset or at a sign-in: sessions.cpp
\* check_session_credit_reset, resume_after_sign_in): it opens if w, starting a driver that is not running unless its
\* starts are held. A start that fails is a failed start, and the wake stays owed. The wake is a prompt, nexus's own:
\* the starts for another AI's message are counted again from it (startsSinceMail), as from any prompt; its own start
\* is not one of them.
WakeTurn(w) ==
    IF ~w \/ (~running /\ startsHeld)
    THEN /\ started' = FALSE
         /\ UNCHANGED <<running, turn, finished, wakeOwed, failedStarts, startsHeld, startsSinceMail>>
    ELSE IF running
    THEN /\ turn' = TRUE /\ wakeOwed' = FALSE /\ started' = FALSE /\ startsSinceMail' = 0
         /\ UNCHANGED <<running, finished, failedStarts, startsHeld>>
    ELSE IF failing
    THEN /\ started' = TRUE /\ Count(TRUE) /\ startsSinceMail' = 0
         /\ UNCHANGED <<running, turn, finished, wakeOwed>>
    ELSE /\ started' = TRUE /\ running' = TRUE /\ finished' = FALSE /\ turn' = TRUE /\ wakeOwed' = FALSE
         /\ startsSinceMail' = 0
         /\ UNCHANGED <<failedStarts, startsHeld>>

\* The person's stop drops the owed wake (blank_slate) and ends the turn: the driver reports the turn's end, which is
\* a finished turn (Done, stopped).
PersonStops == /\ ~stopped /\ Holds(TRUE, signedOut, creditsUntil, PersonClears)
               /\ turn' = FALSE /\ finished' = (finished \/ turn)
               /\ failedStarts' = IF turn THEN 0 ELSE failedStarts
               /\ wakeOwed' = FALSE /\ started' = FALSE
               /\ UNCHANGED <<clock, running, failing, startsHeld, given, startsSinceMail>>
\* The person's prompt with no turn open (a prompt into an open turn waits behind it in the driver's queue, which this
\* module does not hold). It is a prompt: a held start and its count are lifted (supervisor.cpp:927-932;
\* sessions.cpp submit_prompt). A signed-out account, or one out of credits until a time ahead, refuses it
\* (can_admin_start), and so does a start that fails; then the stop stays. Otherwise it ends the stop and opens the
\* person's turn, starting the driver if it is not running. Being a prompt, it tries what waits again (retryAt),
\* unless PromptKeepsRetry.
PersonPrompts ==
    LET fs0 == IF startsHeld THEN 0 ELSE failedStarts
        refused == signedOut \/ creditsUntil > clock
        fails == ~refused /\ ~running /\ failing
    IN
    /\ ~turn
    /\ startsSinceMail' = 0
    /\ started' = (~refused /\ ~running)
    /\ IF ~refused /\ ~fails
       THEN /\ Holds(FALSE, signedOut, creditsUntil, PersonClears)
            /\ turn' = TRUE /\ running' = TRUE
            /\ finished' = (running /\ finished)
            /\ failedStarts' = fs0 /\ startsHeld' = FALSE
       ELSE /\ IF fails
               THEN LET n == fs0 + 1
                    IN /\ failedStarts' = IF Fault = "endlessstarts" THEN 0 ELSE n
                       /\ startsHeld' = (Fault # "endlessstarts" /\ n >= MaxFailedStarts)
               ELSE /\ failedStarts' = fs0 /\ startsHeld' = FALSE
            /\ retryAt' = IF PersonClears THEN 0 ELSE retryAt
            /\ UNCHANGED <<stopped, signedOut, creditsUntil, stage, running, turn, finished>>
            /\ UNCHANGED <<tried, startedWhileHeld, attemptedWhileHeld, attemptedEarly>>
    /\ UNCHANGED <<clock, wakeOwed, failing, given>>
\* A missing login, and a usage limit with a reset time ahead, end the turn and the driver (the driver says so, and
\* ends: sessions.cpp NoCredential and UsageLimit). A missing login is no failed start; the end after a usage limit is
\* none in v1 either, unless CreditsEndCounts. The usage limit owes the driver's own wake at its reset.
SignOut == /\ ~signedOut /\ Holds(stopped, TRUE, creditsUntil, TRUE) /\ running' = FALSE /\ turn' = FALSE
           /\ started' = FALSE
           /\ UNCHANGED <<clock, finished, wakeOwed, failing, failedStarts, startsHeld, given, startsSinceMail>>
\* Signed in (resume_after_sign_in): the owed wake opens unless the credits still hold or the person stopped the AI.
SignIn == /\ signedOut /\ Holds(stopped, FALSE, creditsUntil, TRUE)
          /\ WakeTurn(wakeOwed /\ ~(creditsUntil > clock) /\ ~turn /\ ~stopped)
          /\ UNCHANGED <<clock, failing, given>>
CreditsOut(t) == /\ t > clock /\ creditsUntil = 0 /\ Holds(stopped, signedOut, t, TRUE) /\ running' = FALSE
                 /\ turn' = FALSE /\ wakeOwed' = TRUE /\ started' = FALSE
                 /\ IF "CreditsEndCounts" \in Defects /\ running
                    THEN Count(~finished /\ ~signedOut)
                    ELSE UNCHANGED <<failedStarts, startsHeld>>
                 /\ UNCHANGED <<clock, finished, failing, given, startsSinceMail>>
\* Time passes; a credit hold whose time has come ends, the feed releases what it held, and the owed wake opens
\* (check_session_credit_reset) unless the account is signed out or the person stopped the AI.
Tick == /\ clock < MaxTime /\ clock' = clock + 1
        /\ LET ends == creditsUntil > 0 /\ creditsUntil <= clock + 1
               cu == IF ends THEN 0 ELSE creditsUntil
           IN /\ creditsUntil' = cu
              /\ stage' = Refed(stopped, signedOut, cu, clock + 1)
              /\ retryAt' = IF ends THEN 0 ELSE retryAt
              /\ WakeTurn(ends /\ wakeOwed /\ ~turn /\ ~signedOut /\ ~stopped)
        /\ UNCHANGED <<stopped, signedOut, failing, tried, given>>
        /\ UNCHANGED <<startedWhileHeld, attemptedWhileHeld, attemptedEarly>>
Breaks == /\ failing' = ~failing /\ started' = FALSE
          /\ UNCHANGED <<clock, running, turn, finished, stopped, signedOut, creditsUntil, wakeOwed, failedStarts,
                         startsHeld, stage, tried, given, retryAt>>
          /\ UNCHANGED hist

\* The outside world and the person act once the engine has reaped a driver that ended at its start: its next poll
\* comes before the next event is taken (as in the walk, where each event follows the engine's settle).
Event(A) == ~dead /\ A /\ UNCHANGED dead

Next == Dispatch \/ Reap \/ Event(Send \/ TurnDone \/ DriverEnds \/ PersonStops \/ PersonPrompts \/ SignOut \/ SignIn
                                \/ (\E t \in 1..MaxTime : CreditsOut(t)) \/ Tick \/ Breaks)

Spec == Init /\ [][Next]_vars

\* Nothing starts the driver for another AI's message while a hold holds it: the person stopped it ("mail starts a
\* driver the person stopped"), its account is signed out, or it is out of credits until a time ahead.
NoStartWhileHeld == ~startedWhileHeld
\* A held message costs no attempt: the bus does not try it while the hold holds.
NoAttemptWhileHeld == ~attemptedWhileHeld
\* Nothing is tried before the time the driver gave (no retry every pass).
NoAttemptBeforeRetry == ~attemptedEarly
\* At most MaxFailedStarts starts for another AI's message between one new message or prompt (the person's, or a wake
\* of nexus's own) and the next.
StartsBounded == startsSinceMail <= MaxFailedStarts
\* Each message is given to a turn at most once, and none is lost.
GivenOnce == \A m \in Msgs : given[m] <= 1
NeverLost == \A m \in Msgs : (stage[m] = "delivered") <=> (given[m] = 1)
\* A message is held only while something holds it (no hold outlives its reason).
HeldOnlyWhileHeld == \A m \in Msgs : stage[m] = "held" => CodeHeld(stopped, signedOut, creditsUntil, clock)

\* Bounds the history counter for TLC under a fault that never holds starts (endlessstarts).
Bounded == startsSinceMail <= MaxFailedStarts + 1

=============================================================================
