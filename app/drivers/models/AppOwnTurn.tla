------------------------------ MODULE AppOwnTurn ------------------------------
(***************************************************************************)
(* A turn Claude begins itself, to give its AI what a background agent     *)
(* returned, beside the turns nexus opens (HarnessAdapter: the own-turn    *)
(* lines, prompt_waits, quell_own_turn; DriverSessionManager:              *)
(* take_driver_wake, adopt_own_turn, unsent_prompt, drop_unsent_prompt).   *)
(* v1.0.80: drivers/claude/src/driver.ts:1693-1730, 1966, 2106-2133,       *)
(* 2462-2475.                                                              *)
(*                                                                         *)
(* Claude runs one turn at a time and says only when it ends. A line       *)
(* written to it while its own turn runs is folded into that turn, whose   *)
(* one result then answers both: a prompt so written never gets a result   *)
(* of its own. So the prompt that crosses an own turn waits for its result.*)
(* At rest an own turn is adopted as the AI's wake; through a credits hold *)
(* it is held, with the results it already has; of a stopped AI it is      *)
(* dropped and interrupted.                                                *)
(*                                                                         *)
(* Not here: prompts that queue behind an open turn and steers             *)
(* (AppDrivers.tla), and the time a finished agent's result waits for its  *)
(* own turn to begin (tests/crossings_test.cpp).                           *)
(*                                                                         *)
(* Fault names a reversed witness: "writesatonce" (the prompt is written   *)
(* into the own turn), "anyresult" (an own turn's result ends the person's *)
(* turn), "stopforgets" (a stop drops the waiting prompt and leaves its    *)
(* turn open), "stopsends" (a stopped turn's prompt is written after all). *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxHeld, Fault

ASSUME Fault \in {"none", "writesatonce", "anyresult", "stopforgets", "stopsends"}

VARIABLES
    claude,     \* what Claude runs: "idle", "own" (a turn of its own), "prompt" (nexus's)
    turn,       \* the turn nexus has open: "none", "wake" (the own turn, adopted), "person"
    waits,      \* the open turn's prompt is not written yet (Runtime::unsent_prompt)
    heldRun,    \* the running own turn is held for the end of a credits hold
    heldDone,   \* own turns held whose result has come
    hold,       \* the account is held back until a stated time
    stopped,    \* stopped by the person
    had,        \* this Claude has been given a turn (claude_had_turn_)
    folded,     \* history: a prompt was written into an own turn
    misended,   \* history: the person's turn ended with its prompt unanswered, and nobody had stopped it
    late        \* history: a prompt was written after its turn was stopped

vars == <<claude, turn, waits, heldRun, heldDone, hold, stopped, had, folded, misended, late>>
hist == <<folded, misended, late>>

TypeOK ==
    /\ claude \in {"idle", "own", "prompt"} /\ turn \in {"none", "wake", "person"} /\ heldDone \in 0..MaxHeld
    /\ waits \in BOOLEAN /\ heldRun \in BOOLEAN /\ hold \in BOOLEAN /\ stopped \in BOOLEAN /\ had \in BOOLEAN
    /\ folded \in BOOLEAN /\ misended \in BOOLEAN /\ late \in BOOLEAN

Init ==
    /\ claude = "idle" /\ turn = "none" /\ waits = FALSE /\ heldRun = FALSE /\ heldDone = 0 /\ hold = FALSE
    /\ stopped = FALSE /\ had = FALSE /\ folded = FALSE /\ misended = FALSE /\ late = FALSE

Held == heldRun \/ heldDone > 0

\* Claude begins a turn of its own, and says something in it.
OwnStart ==
    /\ claude = "idle" /\ turn = "none" /\ had
    /\ hold /\ ~stopped => heldDone < MaxHeld
    /\ claude' = "own"
    /\ turn' = IF stopped \/ hold THEN "none" ELSE "wake"
    /\ heldRun' = (hold /\ ~stopped)
    /\ UNCHANGED <<waits, heldDone, hold, stopped, had, hist>>

\* The own turn's result. Where it ends a turn the person stopped, it is that turn's answer, and the account's: it holds
\* nothing back any more.
OwnEnd ==
    /\ claude = "own"
    /\ LET cut == turn = "person" /\ waits /\ Fault = "anyresult"
           stopEnds == turn = "person" /\ ~waits /\ Fault # "stopforgets"
       IN /\ turn' = IF turn = "wake" \/ cut \/ stopEnds THEN "none" ELSE turn
          /\ misended' = (misended \/ cut)
          /\ claude' = IF waits /\ ~cut THEN "prompt" ELSE "idle"
          /\ late' = (late \/ (waits /\ stopped))
          /\ hold' = (hold /\ ~stopEnds)
    /\ waits' = FALSE
    /\ heldRun' = FALSE
    /\ heldDone' = IF heldRun /\ turn = "none" THEN heldDone + 1 ELSE heldDone
    /\ UNCHANGED <<stopped, had, folded>>

\* The person's prompt. What was held is said in its turn first, and says that the account answers again.
Person ==
    /\ turn = "none"
    /\ turn' = "person"
    /\ stopped' = FALSE /\ had' = TRUE
    /\ IF claude = "own" /\ Fault # "writesatonce"
       THEN waits' = TRUE /\ UNCHANGED <<claude, folded>>
       ELSE /\ waits' = FALSE
            /\ claude' = IF claude = "own" THEN "own" ELSE "prompt"
            /\ folded' = (folded \/ claude = "own")
    /\ hold' = (hold /\ ~Held)
    /\ heldRun' = FALSE /\ heldDone' = 0
    /\ UNCHANGED <<misended, late>>

\* Claude answers nexus's prompt.
PromptEnd ==
    /\ claude = "prompt"
    /\ claude' = "idle" /\ turn' = "none" /\ hold' = FALSE
    /\ UNCHANGED <<waits, heldRun, heldDone, stopped, had, hist>>

\* Or the provider refuses it until a stated time. Of a turn the person stopped that marks nothing (v1
\* supervisor.cpp:1416).
Throttled ==
    /\ claude = "prompt"
    /\ claude' = "idle" /\ turn' = "none" /\ hold' = (hold \/ ~stopped)
    /\ UNCHANGED <<waits, heldRun, heldDone, stopped, had, hist>>

\* That time comes: what was held is the AI's wake, all of it one turn, which the last own turn's result ends.
HoldEnds ==
    /\ hold
    /\ hold' = FALSE
    /\ turn' = IF heldRun /\ turn = "none" THEN "wake" ELSE turn
    /\ heldRun' = FALSE /\ heldDone' = 0
    /\ UNCHANGED <<claude, waits, stopped, had, hist>>

\* The person's /stop: Claude is interrupted, and says so by the result of what it runs.
Stop ==
    /\ stopped' = TRUE
    /\ waits' = (waits /\ Fault = "stopsends")
    /\ heldRun' = FALSE /\ heldDone' = 0
    /\ UNCHANGED <<claude, turn, hold, had, hist>>

\* The driver dies, with everything it ran. The open turn is cut, and the AI is told (RETURNED).
Dies ==
    /\ had
    /\ claude' = "idle" /\ turn' = "none" /\ waits' = FALSE /\ heldRun' = FALSE /\ heldDone' = 0 /\ had' = FALSE
    /\ UNCHANGED <<hold, stopped, hist>>

Next == OwnStart \/ OwnEnd \/ Person \/ PromptEnd \/ Throttled \/ HoldEnds \/ Stop \/ Dies

Spec == Init /\ [][Next]_vars

NeverFolded == ~folded
OwnResultEndsItsOwn == ~misended
StoppedIsNotSent == ~late
\* An open turn has something running that will end it.
NeverStuck == turn # "none" => claude # "idle"
\* A prompt waits only behind an own turn, and what is held belongs to no open turn.
WaitsBehindOwn == (waits => claude = "own" /\ turn = "person") /\ (Held => turn = "none")
\* An upgrade must wait (DriverSessionManager::upgrade_work): exactly while something runs.
Busy == turn # "none" \/ claude = "own"
=============================================================================
