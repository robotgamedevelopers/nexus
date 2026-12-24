-------------------------- MODULE AppDriversSignIn --------------------------
(* A refused login on the server (roadmap row 2.5, t-sp-sign-in): app/drivers/sign_in.cpp and its hooks in
   sessions.cpp, as v1.0.80 holds it. Every variable is a field of the real code, but for the history variables
   (queued, taken, autoWhileOut, goOnWithQueue, goOnEarly) that say what happened so the invariants can be stated.

     held[s]   SessionSnapshot::sign_in_held          out        DriverSessionManager::signed_out_ (in memory)
     open[s]   open_turn != 0, by what opened it      queue[s]   SessionSnapshot::queue (person "p", mail "m")
     goOn[s]   Runtime::go_on_owed                    due[s]     Runtime::go_on_due_ms, in ticks

   A driver's NoCredential holds its session and signs its account out. While the account is out no session on it
   takes another AI's message or a wake (Mail, Wake: the sender keeps it, as v1 keeps it on the bus), none queued
   before opens a turn, and the person's queued prompts go first (Pick). The held session itself takes no prompt
   (v1's hub refuses the person's on the primary chat). Output never signs the account in: only the login landing
   does (SignIn), and then every session on the account opens at most one turn: its oldest waiting prompt, else the
   one "go on" a turn the refusal cut is owed, due Backoff ticks after the refusal (v1's first recovery backoff,
   5 s) and sent by the timed check (GoOn) once nothing waits. Any turn that opens settles the go-on.

   Bound to the code by AppDriversSignInTrace.tla and app/drivers/tests/sign_in_walk.cpp. *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Sessions,     \* session identifiers
    Accounts,     \* account names
    AccountOf,    \* [Sessions -> Accounts]: SessionConfig::account
    MaxQueue,     \* the longest queue a step may make (the model's bound, not the code's)
    MaxTime,      \* clock horizon, in ticks
    Backoff,      \* the go-on's backoff, in ticks
    Fault         \* "none" or one reversed witness

ASSUME Fault \in {"none", "mailwhileout", "personpasthold", "goonwithwaiting", "goonearly", "outputlifts",
                  "signindrops", "twoatsignin"}

Kinds == {"none", "p", "m", "w", "g"}   \* what opened the turn: person, mail, wake, go-on

VARIABLES clock, held, out, open, queue, goOn, due, queued, taken, autoWhileOut, goOnWithQueue, goOnEarly

vars == <<clock, held, out, open, queue, goOn, due, queued, taken, autoWhileOut, goOnWithQueue, goOnEarly>>
hist == <<autoWhileOut, goOnWithQueue, goOnEarly>>

TypeOK ==
    /\ clock \in 0..MaxTime
    /\ held \in [Sessions -> BOOLEAN]
    /\ out \subseteq Accounts
    /\ open \in [Sessions -> Kinds]
    /\ queue \in [Sessions -> Seq({"p", "m"})]
    /\ goOn \in [Sessions -> BOOLEAN]
    /\ due \in [Sessions -> Nat]
    /\ queued \in [Sessions -> Nat]
    /\ taken \in [Sessions -> Nat]
    /\ autoWhileOut \in [Sessions -> BOOLEAN]
    /\ goOnWithQueue \in [Sessions -> BOOLEAN]
    /\ goOnEarly \in [Sessions -> BOOLEAN]

FalseMap == [s \in Sessions |-> FALSE]
Init ==
    /\ clock = 0
    /\ held = FalseMap
    /\ out = {}
    /\ open = [s \in Sessions |-> "none"]
    /\ queue = [s \in Sessions |-> <<>>]
    /\ goOn = FalseMap
    /\ due = [s \in Sessions |-> 0]
    /\ queued = [s \in Sessions |-> 0]
    /\ taken = [s \in Sessions |-> 0]
    /\ autoWhileOut = FalseMap
    /\ goOnWithQueue = FalseMap
    /\ goOnEarly = FalseMap

\* held_for_sign_in: the session's own hold, or its account's.
HeldFor(s) == held[s] \/ AccountOf[s] \in out

\* The queue's prompt a drain takes (drain_queue_internal; person_first_while_signed_out): the oldest, unless the
\* account is out, when the oldest person's prompt goes and held mail stays; 0: none may go.
FirstPerson(q) == CHOOSE i \in 1..Len(q): q[i] = "p" /\ \A j \in 1..(i - 1): q[j] # "p"
Pick(s, q) ==
    IF q = <<>> THEN 0
    ELSE IF AccountOf[s] \notin out THEN 1
    ELSE IF \E i \in 1..Len(q): q[i] = "p" THEN FirstPerson(q)
    ELSE 0
Without(q, i) == SubSeq(q, 1, i - 1) \o SubSeq(q, i + 1, Len(q))

\* Opening a turn of kind k on s: the go-on is settled, and the history says whether it opened while out.
Opened(s, k) ==
    /\ open' = [open EXCEPT ![s] = k]
    /\ goOn' = [goOn EXCEPT ![s] = FALSE]
    /\ autoWhileOut' = [autoWhileOut EXCEPT ![s] = @ \/ (k \in {"m", "w", "g"} /\ AccountOf[s] \in out)]

\* An idle session given a prompt of kind k with prompts waiting: it goes behind them, and one drain takes one.
IdleWithQueue(s, k) ==
    LET q == Append(queue[s], k)
        i == Pick(s, q)
    IN /\ queued' = [queued EXCEPT ![s] = @ + 1]
       /\ IF i = 0
          THEN /\ queue' = [queue EXCEPT ![s] = q]
               /\ UNCHANGED <<open, goOn, autoWhileOut, taken>>
          ELSE /\ queue' = [queue EXCEPT ![s] = Without(q, i)]
               /\ taken' = [taken EXCEPT ![s] = @ + 1]
               /\ Opened(s, q[i])

\* Another AI's message (k = "m", submit_prompt with is_peer) or the person's prompt (k = "p").
Give(s, k) ==
    /\ Len(queue[s]) < MaxQueue
    /\ IF open[s] # "none"
       THEN /\ queue' = [queue EXCEPT ![s] = Append(@, k)]
            /\ queued' = [queued EXCEPT ![s] = @ + 1]
            /\ UNCHANGED <<open, goOn, autoWhileOut, taken>>
       ELSE IF queue[s] # <<>>
       THEN IdleWithQueue(s, k)
       ELSE /\ Opened(s, k)
            /\ UNCHANGED <<queue, queued, taken>>
    /\ UNCHANGED <<clock, held, out, due, goOnWithQueue, goOnEarly>>

Mail(s) ==
    /\ ~HeldFor(s) \/ Fault = "mailwhileout"
    /\ Give(s, "m")

Person(s) ==
    /\ ~held[s] \/ Fault = "personpasthold"
    /\ Give(s, "p")

\* A wake (send_automated_wake) to an idle session with nothing waiting.
Wake(s) ==
    /\ ~HeldFor(s) \/ Fault = "mailwhileout"
    /\ open[s] = "none" /\ queue[s] = <<>>
    /\ Opened(s, "w")
    /\ UNCHANGED <<clock, held, out, queue, due, queued, taken, goOnWithQueue, goOnEarly>>

\* What is refused changes nothing, and the code's refusal is the model's guard (the trace binds both).
PersonRefused(s) == held[s] /\ UNCHANGED vars
MailRefused(s) == HeldFor(s) /\ UNCHANGED vars

\* A driver's NoCredential (apply_driver_message -> hold_for_sign_in): the turn closes, nothing is drained.
NoCredential(s) ==
    /\ held' = [held EXCEPT ![s] = TRUE]
    /\ out' = out \cup {AccountOf[s]}
    /\ open' = [open EXCEPT ![s] = "none"]
    /\ goOn' = [goOn EXCEPT ![s] = @ \/ open[s] # "none"]
    /\ due' = [due EXCEPT ![s] = IF open[s] # "none" /\ ~goOn[s] THEN clock + Backoff ELSE @]
    /\ UNCHANGED <<clock, queue, queued, taken, hist>>

\* The turn's Done, then one drain (sessions.cpp Done handler). Output never signs the account in.
Done(s) ==
    /\ open[s] # "none"
    /\ out' = IF Fault = "outputlifts" THEN out \ {AccountOf[s]} ELSE out
    /\ LET i == IF held[s] THEN 0 ELSE Pick(s, queue[s])
       IN IF i = 0
          THEN /\ open' = [open EXCEPT ![s] = "none"]
               /\ UNCHANGED <<queue, taken, goOn, autoWhileOut>>
          ELSE /\ queue' = [queue EXCEPT ![s] = Without(@, i)]
               /\ taken' = [taken EXCEPT ![s] = @ + 1]
               /\ Opened(s, queue[s][i])
    /\ UNCHANGED <<clock, held, due, queued, goOnWithQueue, goOnEarly>>

Tick ==
    /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ UNCHANGED <<held, out, open, queue, goOn, due, queued, taken, hist>>

\* The timed check at each poll (go_on_if_due).
GoOn(s) ==
    /\ goOn[s]
    /\ clock >= due[s] \/ Fault = "goonearly"
    /\ ~HeldFor(s)
    /\ open[s] = "none"
    /\ queue[s] = <<>> \/ Fault = "goonwithwaiting"
    /\ Opened(s, "g")
    /\ goOnWithQueue' = [goOnWithQueue EXCEPT ![s] = @ \/ queue[s] # <<>>]
    /\ goOnEarly' = [goOnEarly EXCEPT ![s] = @ \/ clock < due[s]]
    /\ UNCHANGED <<clock, held, out, queue, due, queued, taken>>

\* The login lands (clear_account_sign_in_hold): the account is in again, and each idle session on it opens at most
\* one turn: a held one (resume_after_sign_in) its queue's front, else its due go-on; another its drain's take.
SignInOne(s, a) ==
    IF AccountOf[s] # a \/ open[s] # "none" THEN "none"
    ELSE IF Fault = "goonwithwaiting" /\ held[s] /\ goOn[s] /\ clock >= due[s] THEN "g"
    ELSE IF queue[s] # <<>> THEN queue[s][1]
    ELSE IF held[s] /\ goOn[s] /\ clock >= due[s] THEN "g"
    ELSE "none"
SignIn(a) ==
    /\ a \in out
    /\ out' = out \ {a}
    /\ held' = [s \in Sessions |-> IF AccountOf[s] = a THEN FALSE ELSE held[s]]
    /\ open' = [s \in Sessions |-> IF SignInOne(s, a) = "none" THEN open[s] ELSE SignInOne(s, a)]
    /\ queue' = [s \in Sessions |->
                    IF SignInOne(s, a) \in {"p", "m"}
                    THEN CASE Fault = "signindrops" -> <<>>
                           [] Fault = "twoatsignin" /\ Len(queue[s]) >= 2 -> Tail(Tail(queue[s]))
                           [] OTHER -> Tail(queue[s])
                    ELSE queue[s]]
    /\ taken' = [s \in Sessions |-> IF SignInOne(s, a) \in {"p", "m"} THEN taken[s] + 1 ELSE taken[s]]
    /\ goOn' = [s \in Sessions |-> IF SignInOne(s, a) = "none" THEN goOn[s] ELSE FALSE]
    /\ autoWhileOut' = [s \in Sessions |-> autoWhileOut[s] \/
                           (SignInOne(s, a) \in {"m", "w", "g"} /\ AccountOf[s] \in out')]
    /\ goOnWithQueue' = [s \in Sessions |-> goOnWithQueue[s] \/ (SignInOne(s, a) = "g" /\ queue[s] # <<>>)]
    /\ goOnEarly' = [s \in Sessions |-> goOnEarly[s] \/ (SignInOne(s, a) = "g" /\ clock < due[s])]
    /\ UNCHANGED <<clock, due, queued>>

Next ==
    \/ Tick
    \/ \E s \in Sessions: Mail(s) \/ Person(s) \/ Wake(s) \/ NoCredential(s) \/ Done(s) \/ GoOn(s)
    \/ \E a \in Accounts: SignIn(a)

Spec == Init /\ [][Next]_vars

\* The model checker's bound (a CONSTRAINT): a few prompts per session.
Bounded == \A s \in Sessions: queued[s] <= MaxQueue

\* ---- Invariants, each with its reversed witness (witnesses/WAppDriversSignIn*.cfg) ----
\* The session whose driver refused opens no turn until the login lands.                 (PersonPastHold)
HeldOpensNothing == \A s \in Sessions: held[s] => open[s] = "none"
\* A held session's account is out: only the login landing brings it back.                 (OutputLifts)
HeldMeansSignedOut == \A s \in Sessions: held[s] => AccountOf[s] \in out
\* No mail, wake or go-on turn opens on a session whose account is out.                    (MailWhileOut)
NoAutoOpenWhileSignedOut == \A s \in Sessions: ~autoWhileOut[s]
\* The go-on goes only when nothing waits ...                                               (GoOnWithWaiting)
GoOnOnlyWhenNothingWaits == \A s \in Sessions: ~goOnWithQueue[s]
\* ... and never before its backoff.                                                        (GoOnEarly)
GoOnAfterBackoff == \A s \in Sessions: ~goOnEarly[s]
\* Every prompt queued waits or went in exactly one turn: the sign-in takes one.           (SignInDrops, TwoAtSignIn)
NoQueuedPromptLost == \A s \in Sessions: queued[s] = taken[s] + Len(queue[s])
=============================================================================
