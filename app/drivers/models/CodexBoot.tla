------------------------------ MODULE CodexBoot ------------------------------
(* A Codex session's start (roadmap row 2.5 part 3, t-sp-sign-in): sessions.cpp start_driver, advance_codex_boot and
   poll_session's step deadline, with sign_in.cpp codex_account_answered, as v1.0.80 starts a Codex turn
   (drivers/rpc/nexus_rpc/backends.py:1728-1745): initialize, then account/read, then the thread, and only then a
   prompt. Every variable is a field of the real code, but for the history variables (given, taken, inOrder, checked)
   that say what happened so the invariants can be stated.

     phase    "none": no driver (driver_alive false); else Runtime::codex_boot (Initialize "initialize",
              ReadAccount "account", OpenThread "thread", Ready "ready"); DriverSessionManager::codex_boot_state
     held     SessionSnapshot::sign_in_held (the account is signed out with it: one session here)
     down     SessionSnapshot::driver_down
     open     open_turn != 0
     queue    SessionSnapshot::queue, each person prompt by number, zero for the recovery wake
     cut      An interrupted turn may still owe a recovery wake

   The person's prompt (Submit) waits in the queue while the driver boots and goes once the thread is ready, oldest
   first. The account's answer is read before the thread is asked for: signed in (AccountIn) opens the thread; the
   login unusable (AccountOut: no account, an API key, an unpaid plan, a login refusal) ends the driver and holds the
   session with its prompts kept; any other answer (AccountFailed), like a failed initialize or thread or a step with
   no answer within its deadline (Fail), ends the boot with the login kept. The login landing (SignIn) starts a new
   driver for the prompts waiting, which reads the account again.

   Bound to the code by CodexBootTrace.tla and app/drivers/tests/codex_boot_walk.cpp. *)
EXTENDS Naturals, Sequences

CONSTANTS
    MaxPrompts,   \* how many prompts the person gives (the model's bound, not the code's)
    Fault         \* "none" or one reversed witness

ASSUME Fault \in {"none", "skipaccount", "openwhilebooting", "keepbooting", "dropqueue", "requeueback"}

Phases == {"none", "initialize", "account", "thread", "ready"}
Booting == {"initialize", "account", "thread"}

VARIABLES phase, held, down, open, queue, given, taken, inOrder, checked, cut

vars == <<phase, held, down, open, queue, given, taken, inOrder, checked, cut>>

TypeOK ==
    /\ phase \in Phases
    /\ held \in BOOLEAN
    /\ down \in BOOLEAN
    /\ open \in BOOLEAN
    /\ queue \in Seq(0..MaxPrompts)
    /\ given \in 0..MaxPrompts
    /\ taken \in 0..MaxPrompts
    /\ inOrder \in BOOLEAN
    /\ checked \in BOOLEAN
    /\ cut \in BOOLEAN

Init ==
    /\ phase = "none"
    /\ held = FALSE
    /\ down = FALSE
    /\ open = FALSE
    /\ queue = <<>>
    /\ given = 0
    /\ taken = 0
    /\ inOrder = TRUE
    /\ checked = FALSE
    /\ cut = FALSE

\* start_driver: a new driver writes initialize; nothing of this boot is checked yet.
Started == phase' = "initialize" /\ checked' = FALSE

\* The drain (drain_queue_internal) on a ready, idle driver: the queue's front opens a turn.
TakeFront(q) ==
    /\ open' = TRUE
    /\ queue' = Tail(q)
    /\ IF Head(q) = 0 THEN UNCHANGED <<taken, inOrder>>
       ELSE /\ taken' = taken + 1
            /\ inOrder' = (inOrder /\ Head(q) = taken + 1)
    /\ cut' = FALSE

\* The person's prompt (submit_prompt): it lifts the session's own hold (lift_hold_for_person: the login is tried once
\* more) and a down driver (can_admin_start), waits behind the queue, starts a driver if there is none, and goes at once
\* only on a ready, idle driver.
Submit ==
    /\ given < MaxPrompts
    /\ given' = given + 1
    /\ down' = FALSE
    /\ LET q == Append(queue, given + 1) IN
       IF ~open /\ (phase = "ready" \/ Fault = "openwhilebooting")
       THEN TakeFront(q) /\ UNCHANGED <<phase, checked>>
       ELSE /\ queue' = q
            /\ UNCHANGED <<open, taken, inOrder, cut>>
            /\ IF phase = "none" THEN Started ELSE UNCHANGED <<phase, checked>>
    /\ held' = FALSE

\* A ready driver's process ends by itself (poll_session's closing path): its turn is cut, what waits stays, and nothing starts
\* until another input. One that cut a turn leaves the driver down; an idle one just went.
Exit ==
    /\ phase = "ready"
    /\ phase' = "none" /\ open' = FALSE /\ down' = (down \/ open)
    /\ cut' = (cut \/ open)
    /\ UNCHANGED <<held, queue, given, taken, inOrder, checked>>

\* A later poll can start what waits. If recovery is due for a cut turn,
\* it queues one wake ahead of ordinary work and starts the boot for it.
\* AppOwedWork checks the consecutive failed-start limit. Here PollStart abstracts
\* the wait and retry gate; CodexBootTrace checks the actual recovery schedule.
PollIdle == UNCHANGED vars

PollStart ==
    /\ phase = "none" /\ ~held /\ ~open /\ queue # <<>>
    /\ Started /\ down' = FALSE
    /\ UNCHANGED <<held, open, queue, given, taken, inOrder, cut>>

PollContinue ==
    /\ phase = "none" /\ ~held /\ ~open /\ cut
    /\ (IF queue = <<>> THEN TRUE ELSE Head(queue) # 0)
    /\ Started /\ down' = FALSE
    /\ queue' = <<0>> \o queue /\ cut' = FALSE
    /\ UNCHANGED <<held, open, given, taken, inOrder>>

PollClear ==
    /\ phase = "none" /\ ~held /\ ~open /\ down /\ ~cut /\ queue = <<>>
    /\ down' = FALSE
    /\ UNCHANGED <<phase, held, open, queue, given, taken, inOrder, checked, cut>>

\* initialize answered: initialized and account/read are written (advance_codex_boot).
InitOk ==
    /\ phase = "initialize"
    /\ IF Fault = "skipaccount" THEN phase' = "thread" ELSE phase' = "account"
    /\ UNCHANGED <<held, down, open, queue, given, taken, inOrder, checked, cut>>

\* The account signed in (codex_account_answer: a paid ChatGPT account): the thread is asked for.
AccountIn ==
    /\ phase = "account"
    /\ phase' = "thread"
    /\ checked' = TRUE
    /\ UNCHANGED <<held, down, open, queue, given, taken, inOrder, cut>>

\* The login cannot be used (NoCredential): the driver ends, the session is held, its prompts kept.
AccountOut ==
    /\ phase = "account"
    /\ phase' = IF Fault = "keepbooting" THEN "thread" ELSE "none"
    /\ held' = TRUE
    /\ down' = TRUE
    /\ queue' = IF Fault = "dropqueue" THEN <<>> ELSE queue
    /\ UNCHANGED <<open, given, taken, inOrder, checked, cut>>

\* A failed boot (fail_codex_boot): an error answer to initialize or the thread, the account's answer that is neither
\* (AccountFailed: a harness failure, or unreachable), or no answer to a step within its deadline. The login is kept.
Fail(p) ==
    /\ phase = p
    /\ phase' = "none"
    /\ down' = TRUE
    /\ UNCHANGED <<held, open, queue, given, taken, inOrder, checked, cut>>
InitFailed == Fail("initialize")
AccountFailed == Fail("account")
ThreadFailed == Fail("thread")
Timeout == phase \in Booting /\ Fail(phase)

\* The thread answered: the driver is ready, and the poll's drain opens the oldest prompt.
ThreadOk ==
    /\ phase = "thread"
    /\ phase' = "ready"
    /\ IF queue # <<>> THEN TakeFront(queue) ELSE UNCHANGED <<open, queue, taken, inOrder, cut>>
    /\ UNCHANGED <<held, down, given, checked>>

\* The turn's end, then one drain.
Done ==
    /\ open
    /\ IF queue # <<>> THEN TakeFront(queue)
       ELSE /\ open' = FALSE
            /\ UNCHANGED <<queue, taken, inOrder, cut>>
    /\ UNCHANGED <<phase, held, down, given, checked>>

\* The login lands (clear_account_sign_in_hold -> resume_after_sign_in): the hold and the down are lifted, and with
\* prompts waiting the drain starts a new driver, the oldest left at the front until the thread is ready.
SignIn ==
    /\ held
    /\ held' = FALSE
    /\ down' = FALSE
    /\ IF queue # <<>> /\ phase = "none"
       THEN /\ Started
            /\ queue' = IF Fault = "requeueback" THEN Tail(queue) \o <<Head(queue)>> ELSE queue
       ELSE UNCHANGED <<phase, checked, queue>>
    /\ UNCHANGED <<open, given, taken, inOrder, cut>>

Next ==
    \/ Submit \/ Exit \/ InitOk \/ InitFailed \/ AccountIn \/ AccountOut \/ AccountFailed
    \/ ThreadOk \/ ThreadFailed \/ Timeout \/ Done \/ SignIn
    \/ PollStart \/ PollContinue \/ PollClear

Spec == Init /\ [][Next]_vars

\* ---- Invariants, each with its reversed witness (witnesses/WCodexBoot*.cfg) ----
\* The thread is asked for, and so a prompt sent, only once this driver read a signed-in account.   (SkipAccount)
ThreadOnlyAfterAccount == phase \in {"thread", "ready"} => checked
\* A prompt is sent only on a ready driver.                                                         (OpenWhileBooting)
PromptOnlyWhenReady == open => phase = "ready"
\* A session held for its login has no driver and no turn: nothing more is written to it.          (KeepBooting)
HeldHasNoDriver == held => phase = "none" /\ ~open
\* Every prompt given waits or went in exactly one turn.                                            (DropQueue)
NoPromptLost ==
    /\ given = taken + Len(SelectSeq(queue, LAMBDA p: p # 0))
    /\ Len(SelectSeq(queue, LAMBDA p: p = 0)) <= 1
\* The prompts go in the order they were given.                                                     (RequeueBack)
OldestFirst == inOrder
=============================================================================
