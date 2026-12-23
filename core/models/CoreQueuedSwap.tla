---------------------------- MODULE CoreQueuedSwap ----------------------------
(***************************************************************************)
(* nexus core, layer 7: the daemon's queued swap (core/supervisor/         *)
(* daemon.cpp, Daemon::take_queued_swap), swap row 3.10. A swap queued in  *)
(* swap.next is claimed (renamed to swap.inflight) and asked of the        *)
(* supervisor once a frame while the supervisor is idle; Supervisor::swap  *)
(* asks the running server to drain. A server waiting on work refuses as   *)
(* busy, and the daemon asks again a second later. It gives the swap up    *)
(* (deferred: nothing cut, the running build kept, the target not shunned) *)
(* at once when the refusal says the drain was withdrawn                   *)
(* (interface::kDrainWithdrawn), or once refusals have run for Wait ticks  *)
(* (kDrainWaitMs, v1.0.80's handover wait, src/server/handover.h:69). A    *)
(* drain that is handed over starts the swap; the claim is retired when    *)
(* the supervisor is idle again.                                           *)
(*                                                                         *)
(* This is the daemon's part of CoreSupervisor.tla's StartSwap: there a    *)
(* swap asked for from outside simply starts; here the running server may  *)
(* refuse it. It is a module of its own because the claim is the daemon's  *)
(* state, bound to Daemon by its own walk (core/tests/queued_swap_walk.cpp)*)
(* and CoreSupervisor's state is the Supervisor's.                         *)
(*                                                                         *)
(* A tick is a second of the daemon's clock and one frame: each frame      *)
(* runs take_queued_swap, so the daemon is modelled as running every       *)
(* frame (Frame), not by fairness. The server's answer to the next drain   *)
(* is the environment's (Answer). Only busy, withdrawn and handed-over     *)
(* answers are modelled; the daemon's other refusals (an invalid id, a     *)
(* shunned target) retire the claim at once and are its unit tests'.       *)
(*                                                                         *)
(* Mode "retryforever" is the daemon before row 3.10: a busy refusal is    *)
(* asked again every second without end (WaitBounded fails). Mode          *)
(* "nowithdraw" reads a withdrawn drain as plain busy (WithdrawnDefers     *)
(* fails).                                                                 *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS Mode, Wait, MaxTime

ASSUME Mode \in {"daemon", "retryforever", "nowithdraw"}
ASSUME Wait \in Nat /\ Wait >= 1 /\ MaxTime \in Nat

VARIABLES
    clock,       \* the daemon's clock, in ticks of a second
    pending,     \* swap.next exists
    claimed,     \* swap.inflight exists
    dispatched,  \* the claimed swap was started or given up, and waits to be retired
    since,       \* the tick the server first refused the claim as busy, or -1
    retryAt,     \* the first tick the daemon looks at the queue again
    swapping,    \* the supervisor is not idle (a swap in its check or probation)
    answer,      \* the running server's answer to the next drain: "busy", "withdrawn" or "handover"
    asked        \* ghost: the answer the daemon acted on in the last step, or "none"

vars == <<clock, pending, claimed, dispatched, since, retryAt, swapping, answer, asked>>

Answers == {"busy", "withdrawn", "handover"}

TypeOK ==
    /\ clock \in 0..MaxTime
    /\ pending \in BOOLEAN /\ claimed \in BOOLEAN /\ dispatched \in BOOLEAN /\ swapping \in BOOLEAN
    /\ since \in -1..MaxTime
    /\ retryAt \in 0..(MaxTime + 1)
    /\ answer \in Answers
    /\ asked \in Answers \cup {"none"}

Init ==
    /\ clock = 0
    /\ pending = FALSE /\ claimed = FALSE /\ dispatched = FALSE /\ swapping = FALSE
    /\ since = -1
    /\ retryAt \in 0..1
    /\ answer \in Answers
    /\ asked = "none"

\* Someone queues a swap (`core swap` with no daemon, place-app --activate): swap.next is written.
Publish ==
    /\ ~pending
    /\ pending' = TRUE
    /\ asked' = "none"
    /\ UNCHANGED <<clock, claimed, dispatched, since, retryAt, swapping, answer>>

\* The running server's next answer changes (work starts or ends; its drain passes its deadline).
Answer(a) ==
    /\ answer # a
    /\ answer' = a
    /\ asked' = "none"
    /\ UNCHANGED <<clock, pending, claimed, dispatched, since, retryAt, swapping>>

\* One frame at now = clock + 1: the supervisor's step (a swap in progress may end), then take_queued_swap.
Frame ==
    /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ \E ends \in BOOLEAN :
        LET now == clock + 1
            sw == swapping /\ ~ends
        IN
        IF now < retryAt \/ sw
        THEN /\ swapping' = sw
             /\ asked' = "none"
             /\ UNCHANGED <<pending, claimed, dispatched, since, retryAt, answer>>
        ELSE IF dispatched
        \* Back to idle after a dispatch: the swap is over, the claim is removed.
        THEN /\ swapping' = sw
             /\ claimed' = FALSE /\ dispatched' = FALSE
             /\ asked' = "none"
             /\ UNCHANGED <<pending, since, retryAt, answer>>
        ELSE IF ~claimed /\ ~pending
        \* Nothing queued: look again in a second.
        THEN /\ swapping' = sw
             /\ retryAt' = now + 1
             /\ asked' = "none"
             /\ UNCHANGED <<pending, claimed, dispatched, since, answer>>
        \* Claim the queued swap (or the one already claimed) and ask for it.
        ELSE /\ pending' = (pending /\ claimed)
             /\ asked' = answer
             /\ UNCHANGED answer
             /\ IF answer = "handover"
                THEN /\ swapping' = TRUE
                     /\ claimed' = TRUE /\ dispatched' = TRUE
                     /\ since' = -1
                     /\ UNCHANGED retryAt
                ELSE LET withdrawn == answer = "withdrawn" /\ Mode # "nowithdraw"
                         s == IF ~withdrawn /\ since < 0 THEN now ELSE since
                         waited == s >= 0 /\ now - s >= Wait
                     IN
                     /\ swapping' = sw
                     /\ IF (withdrawn \/ waited) /\ Mode # "retryforever"
                        \* Deferred: given up, then retired in the same frame.
                        THEN /\ since' = -1
                             /\ claimed' = FALSE /\ dispatched' = FALSE
                             /\ UNCHANGED retryAt
                        ELSE /\ since' = s
                             /\ claimed' = TRUE /\ dispatched' = FALSE
                             /\ retryAt' = now + 1

Next ==
    \/ Frame
    \/ Publish
    \/ \E a \in Answers : Answer(a)

Spec == Init /\ [][Next]_vars

\* A server that refuses as busy holds a claimed swap for at most Wait ticks: the queue never waits for ever.
WaitBounded == since = -1 \/ clock - since <= Wait

\* A withdrawn drain gives the claimed swap up at once.
WithdrawnDefers == asked = "withdrawn" => ~claimed

\* A swap runs only from a claim the server handed over for, and the claim is kept until the supervisor is idle again.
ClaimHeldThroughSwap == swapping => (claimed /\ dispatched)
=============================================================================
