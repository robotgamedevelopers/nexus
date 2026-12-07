--------------------------- MODULE AppClientLock ---------------------------
(* Engine Layer A11: Desktop Client Lock (v2-sec-nexus-lock).
   Models Touch ID / LocalAuthentication, Windows Hello, PAM/polkit hooks,
   idle relock timer, immediate blanking of transcript/surface/audio while locked,
   and absolute refusal of any Game/Starlark override or spoof attempt. *)
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS Timeout, MaxAttempt, Bug

VARIABLES state, why, attempt, pending, idle, granted,
          lastOp, frameDrew, inputDelivered, starlarkRefused,
          idleExpired, relocked, staleAnswer, staleUnlocked

vars == <<state, why, attempt, pending, idle, granted,
          lastOp, frameDrew, inputDelivered, starlarkRefused,
          idleExpired, relocked, staleAnswer, staleUnlocked>>

States   == {"locked", "prompting", "unlocked"}
Events   == {"sleep", "screen", "switch", "background"}
Answers  == {"granted", "failed", "cancelled", "unavailable"}
Whys     == {"launch", "idle", "none"} \cup Events \cup {"failed", "cancelled", "unavailable"}

TypeOK ==
    /\ state \in States
    /\ why \in Whys
    /\ attempt \in 0..MaxAttempt
    /\ pending \subseteq 1..MaxAttempt
    /\ idle \in 0..(Timeout + 1)
    /\ granted \in 0..MaxAttempt
    /\ frameDrew \in BOOLEAN
    /\ inputDelivered \in BOOLEAN
    /\ starlarkRefused \in BOOLEAN

Init ==
    /\ state = "locked"
    /\ why = "launch"
    /\ attempt = 0
    /\ pending = {}
    /\ idle = 0
    /\ granted = 0
    /\ lastOp = "init"
    /\ frameDrew = FALSE
    /\ inputDelivered = FALSE
    /\ starlarkRefused = TRUE
    /\ idleExpired = FALSE
    /\ relocked = FALSE
    /\ staleAnswer = FALSE
    /\ staleUnlocked = FALSE

ClearStepFlags ==
    /\ frameDrew' = FALSE
    /\ inputDelivered' = FALSE
    /\ starlarkRefused' = TRUE
    /\ idleExpired' = FALSE
    /\ relocked' = FALSE
    /\ staleAnswer' = FALSE
    /\ staleUnlocked' = FALSE

Prompt ==
    /\ state = "locked"
    /\ attempt < MaxAttempt
    /\ state' = "prompting"
    /\ attempt' = attempt + 1
    /\ pending' = pending \cup {attempt + 1}
    /\ UNCHANGED <<why, idle, granted>>
    /\ lastOp' = "prompt"
    /\ ClearStepFlags

Answer(n, a) ==
    /\ n \in pending
    /\ pending' = pending \ {n}
    /\ IF state = "prompting" /\ n = attempt
          THEN IF a = "granted"
                  THEN /\ state' = "unlocked" /\ why' = "none" /\ idle' = 0 /\ granted' = n
                       /\ UNCHANGED <<staleAnswer, staleUnlocked>>
                  ELSE /\ state' = "locked" /\ why' = a /\ idle' = 0 /\ granted' = 0
                       /\ UNCHANGED <<staleAnswer, staleUnlocked>>
          ELSE IF Bug = "stale_unlock" /\ a = "granted"
                  THEN /\ state' = "unlocked" /\ why' = "none" /\ idle' = 0 /\ granted' = n
                       /\ staleAnswer' = TRUE /\ staleUnlocked' = TRUE
                  ELSE /\ UNCHANGED <<state, why, idle, granted>>
                       /\ staleAnswer' = TRUE /\ staleUnlocked' = FALSE
    /\ UNCHANGED attempt
    /\ lastOp' = "answer"
    /\ frameDrew' = FALSE
    /\ inputDelivered' = FALSE
    /\ starlarkRefused' = TRUE
    /\ idleExpired' = FALSE
    /\ relocked' = FALSE

Relock(r) ==
    /\ IF Bug = "no_relock"
          THEN /\ UNCHANGED <<state, why, idle, granted>>
          ELSE /\ state' = "locked" /\ why' = r /\ idle' = 0 /\ granted' = 0
    /\ UNCHANGED <<attempt, pending>>
    /\ lastOp' = "relock"
    /\ frameDrew' = FALSE
    /\ inputDelivered' = FALSE
    /\ starlarkRefused' = TRUE
    /\ idleExpired' = FALSE
    /\ relocked' = TRUE
    /\ staleAnswer' = FALSE
    /\ staleUnlocked' = FALSE

Tick(d) ==
    /\ IF state = "unlocked"
          THEN IF idle + d >= Timeout
                  THEN IF Bug = "idle_never_locks"
                          THEN /\ idle' = Timeout /\ UNCHANGED <<state, why, granted>> /\ idleExpired' = TRUE
                          ELSE /\ state' = "locked" /\ why' = "idle" /\ idle' = 0 /\ granted' = 0 /\ idleExpired' = TRUE
                  ELSE /\ idle' = idle + d /\ UNCHANGED <<state, why, granted>> /\ idleExpired' = FALSE
          ELSE /\ UNCHANGED <<state, why, idle, granted>> /\ idleExpired' = FALSE
    /\ UNCHANGED <<attempt, pending>>
    /\ lastOp' = "tick"
    /\ frameDrew' = FALSE
    /\ inputDelivered' = FALSE
    /\ starlarkRefused' = TRUE
    /\ relocked' = FALSE
    /\ staleAnswer' = FALSE
    /\ staleUnlocked' = FALSE

Input ==
    /\ idle' = IF state = "unlocked" THEN 0 ELSE idle
    /\ UNCHANGED <<state, why, attempt, pending, granted>>
    /\ lastOp' = "input"
    /\ frameDrew' = FALSE
    /\ inputDelivered' = (state = "unlocked")
    /\ starlarkRefused' = TRUE
    /\ idleExpired' = FALSE
    /\ relocked' = FALSE
    /\ staleAnswer' = FALSE
    /\ staleUnlocked' = FALSE

Frame ==
    /\ UNCHANGED <<state, why, attempt, pending, idle, granted>>
    /\ lastOp' = "frame"
    /\ frameDrew' = IF Bug = "content_leak" THEN TRUE ELSE (state = "unlocked")
    /\ inputDelivered' = FALSE
    /\ starlarkRefused' = TRUE
    /\ idleExpired' = FALSE
    /\ relocked' = FALSE
    /\ staleAnswer' = FALSE
    /\ staleUnlocked' = FALSE

StarlarkAttempt ==
    /\ IF Bug = "starlark_override"
          THEN /\ state' = "unlocked" /\ why' = "none" /\ starlarkRefused' = FALSE
          ELSE /\ UNCHANGED <<state, why>> /\ starlarkRefused' = TRUE
    /\ UNCHANGED <<attempt, pending, idle, granted>>
    /\ lastOp' = "starlark"
    /\ frameDrew' = FALSE
    /\ inputDelivered' = FALSE
    /\ idleExpired' = FALSE
    /\ relocked' = FALSE
    /\ staleAnswer' = FALSE
    /\ staleUnlocked' = FALSE

Next ==
    \/ Prompt
    \/ \E n \in pending, a \in Answers : Answer(n, a)
    \/ \E r \in Events : Relock(r)
    \/ \E d \in 1..Timeout : Tick(d)
    \/ Input
    \/ Frame
    \/ StarlarkAttempt

Spec == Init /\ [][Next]_vars

\* Invariants:
UnlockedByAuth == (state = "unlocked") => (granted > 0 /\ granted = attempt /\ ~staleUnlocked)
ContentOnlyUnlocked == frameDrew => (state = "unlocked")
InputOnlyUnlocked == inputDelivered => (state = "unlocked")
IdleBelowTimeout == idle < Timeout
IdleLocks == idleExpired => (state = "locked" /\ why = "idle")
RelockLocks == relocked => (state = "locked")
StaleIgnored == staleAnswer => ~staleUnlocked
StarlarkCannotDisableLock == (lastOp = "starlark") => starlarkRefused
=============================================================================
