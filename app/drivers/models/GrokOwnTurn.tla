----------------------------- MODULE GrokOwnTurn -----------------------------
(***************************************************************************)
(* The turns Grok begins itself, to give the AI what its background        *)
(* sub-agents finished (app/drivers/grok_own_turn.cpp, and the session     *)
(* manager's take_driver_wake, adopt_own_turn and open_turn_internal).     *)
(*                                                                         *)
(* Grok runs one prompt at a time: nexus's, or one of its own for a result.*)
(* It says when it begins one of its own, its words, and when that ends.   *)
(* One can begin before the answer to nexus's prompt is read, and before a *)
(* prompt of nexus's that Grok has queued.                                 *)
(*                                                                         *)
(* What the code must keep: no word of an own turn is lost (it is shown in *)
(* a turn, or held for the next, or was dropped because the person had     *)
(* stopped the AI); a prompt of nexus's is not written into an own turn;   *)
(* and the wake's turn is open exactly while Grok runs what it adopted.    *)
(*                                                                         *)
(* Kept out: a second own turn's id reused, credits holds (AppDrivers.tla),*)
(* and a stop of a turn whose prompt still waits (crossings_test.cpp).     *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxOwn, MaxPrompts, Fault

VARIABLES
    run,        \* what Grok runs: "none", "mine" (nexus's prompt) or "own"
    mineIn,     \* nexus's prompt is in Grok's queue, not begun
    ans,        \* nexus's prompt has ended and its answer is not read yet
    results,    \* results Grok will begin a turn for
    n,          \* own turns begun; the last is the one that runs
    open,       \* nexus's open turn: "none", "prompt" or "wake"
    unsent,     \* the open turn's prompt waits for an own turn to end (prompt_waits)
    queued,     \* prompts waiting in the session's queue
    held,       \* own turns whose lines the adapter holds
    heldRuns,   \* and the last of them has not ended
    ends,       \* own turns that end inside the open turn, before its own end
    quelled,    \* the running own turn was dropped: its lines go nowhere up to its end
    stopped,    \* the person has the AI stopped
    shown,      \* own turns whose words are in the conversation
    dropped,    \* history: own turns dropped because the AI was stopped
    cancelled,  \* pending result prompt ids at stop, still cancelled after Submit
    ending,     \* the person stopped the turn that is open: Grok's driver ends with it
    prompts,    \* history: prompts submitted
    folded      \* history: a prompt was written while an own turn ran

vars == <<run, mineIn, ans, results, n, open, unsent, queued, held, heldRuns, ends, quelled, stopped, shown, dropped,
          prompts, folded, cancelled, ending>>

Init ==
    /\ run = "none" /\ mineIn = FALSE /\ ans = FALSE /\ results = 0 /\ n = 0 /\ cancelled = {}
    /\ open = "none" /\ unsent = FALSE /\ queued = 0 /\ held = {} /\ heldRuns = FALSE /\ ends = 0
    /\ quelled = FALSE /\ stopped = FALSE /\ shown = {} /\ dropped = {} /\ prompts = 0 /\ folded = FALSE
    /\ ending = FALSE

\* A prompt's turn opens. What is held goes into it first; while an own turn runs the prompt is not written.
\* rq: the queue as it is after this prompt has left it.
OpenPrompt(rq) ==
    LET runs == quelled \/ heldRuns
        waits == runs /\ Fault # "folds" IN
    /\ open' = "prompt" /\ queued' = rq
    /\ shown' = shown \cup (held \ cancelled)
    /\ dropped' = dropped \cup (held \cap cancelled)
    /\ ends' = (IF heldRuns THEN 1 ELSE 0)
    \* those that have ended end again as their lines are given to it, at once
    /\ held' = {} /\ heldRuns' = FALSE
    /\ unsent' = waits
    /\ mineIn' = (mineIn \/ ~waits)
    /\ folded' = (folded \/ (~waits /\ run' = "own"))
    /\ UNCHANGED quelled

\* The held own turns become the wake's: dropped when the AI is stopped, else opened as one turn, which only the last
\* one's end closes.
TakeHeld ==
    /\ held' = {} /\ heldRuns' = FALSE
    /\ IF stopped
       THEN /\ dropped' = dropped \cup held /\ quelled' = heldRuns /\ open' = "none"
            /\ ends' = 0 /\ UNCHANGED shown
       ELSE /\ shown' = shown \cup (held \ cancelled)
            /\ dropped' = dropped \cup (held \cap cancelled)
            /\ open' = (IF heldRuns /\ n \notin cancelled THEN "wake" ELSE "none")
            /\ quelled' = (quelled \/ (heldRuns /\ n \in cancelled))
            /\ ends' = 0

\* An open turn ends: the queue goes first, then what is held.
Close ==
    IF queued > 0 /\ ~stopped
    THEN OpenPrompt(queued - 1)
    ELSE /\ UNCHANGED <<queued, unsent, mineIn, folded>>
         /\ IF held # {} THEN TakeHeld
            ELSE open' = "none" /\ ends' = 0 /\ UNCHANGED <<held, heldRuns, shown, dropped, quelled>>

\* The driver of an AI the person stopped ends once no turn is open (end_stopped_driver), and with it whatever Grok ran or
\* had to tell. A prompt given since opens on a fresh one, in the same conversation.
FreshDriver ==
    /\ run' = "none" /\ ans' = FALSE /\ results' = 0 /\ unsent' = FALSE /\ held' = {} /\ heldRuns' = FALSE /\ ends' = 0
    /\ quelled' = FALSE /\ ending' = FALSE /\ cancelled' = {} /\ dropped' = dropped \cup held
    /\ open' = (IF queued' < queued THEN "prompt" ELSE "none") /\ mineIn' = (queued' < queued)
    /\ UNCHANGED <<n, shown, folded>>
Ends == Fault # "keepsdriver"
HasDriver == ~(stopped /\ open = "none" /\ Ends)

ChildEnds ==
    /\ UNCHANGED <<cancelled, ending>>
    /\ HasDriver /\ n + results < MaxOwn /\ results' = results + 1
    /\ UNCHANGED <<run, mineIn, ans, n, open, unsent, queued, held, heldRuns, ends, quelled, stopped, shown, dropped,
                   prompts, folded>>

\* The person's prompt: it ends a stop, and waits while a turn is open.
Submit ==
    /\ UNCHANGED <<cancelled, ending>>
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1
    /\ stopped' = FALSE
    /\ UNCHANGED <<run, ans, results, n>>
    /\ IF open = "none" THEN OpenPrompt(queued)
       ELSE /\ queued' = queued + 1
            /\ UNCHANGED <<open, unsent, mineIn, held, heldRuns, ends, quelled, shown, dropped, folded>>

StopAtRest == stopped' = TRUE /\ queued' = queued /\ FreshDriver /\ UNCHANGED prompts
StopAtWork ==
    /\ stopped' = TRUE /\ queued' = 0 /\ ending' = Ends
    \* The walk begins subagent-completed-child-N in completion order.
    /\ cancelled' = cancelled \cup held \cup ((n + 1)..(n + results))
    \* The parent's answer has not released the buffered result yet. Stop discards
    \* the lines immediately and ignores the rest of that turn up to its end.
    /\ dropped' = dropped \cup held /\ held' = {} /\ heldRuns' = FALSE
    /\ quelled' = (quelled \/ heldRuns)
    /\ UNCHANGED <<run, mineIn, ans, results, n, open, unsent, ends, shown, prompts, folded>>

\* The person's /stop. The harness is told; when it ends what runs is its own affair, and then its driver ends.
Stop ==
    /\ ~stopped /\ ~unsent
    /\ IF open = "none" /\ Ends THEN StopAtRest ELSE StopAtWork

StoppedTurnEnds == queued' = (IF queued > 0 THEN queued - 1 ELSE 0) /\ FreshDriver /\ UNCHANGED <<stopped, prompts>>

OwnBegins ==
    /\ UNCHANGED <<cancelled, ending>>
    /\ HasDriver /\ run = "none" /\ results > 0
    /\ run' = "own" /\ results' = results - 1 /\ n' = n + 1
    /\ UNCHANGED <<mineIn, ans, unsent, queued, ends, stopped, prompts, folded>>
    /\ IF Fault = "unread" THEN UNCHANGED <<open, held, heldRuns, quelled, shown, dropped>>
       \* Cancelled results cannot enter the buffer replayed into a queued prompt.
       ELSE IF (n + 1) \in cancelled /\ (Fault # "stoppedresult" \/ stopped)
       THEN /\ dropped' = dropped \cup {n + 1} /\ quelled' = TRUE
            /\ UNCHANGED <<open, shown, held, heldRuns>>
       ELSE IF open # "none"
       THEN held' = held \cup {n + 1} /\ heldRuns' = TRUE /\ UNCHANGED <<open, quelled, shown, dropped>>
       ELSE /\ UNCHANGED <<held, heldRuns>>
            /\ IF stopped
               THEN dropped' = dropped \cup {n + 1} /\ quelled' = TRUE /\ UNCHANGED <<open, shown>>
               ELSE open' = "wake" /\ shown' = shown \cup {n + 1} /\ UNCHANGED <<quelled, dropped>>

OwnEnds ==
    IF ending /\ run = "own" /\ open = "wake" /\ ~quelled THEN StoppedTurnEnds ELSE
    /\ UNCHANGED <<cancelled, ending>>
    /\ run = "own" /\ run' = "none"
    /\ UNCHANGED <<ans, results, n, stopped, prompts>>
    /\ IF quelled
       THEN /\ quelled' = FALSE /\ unsent' = FALSE /\ mineIn' = (mineIn \/ unsent)
            /\ UNCHANGED <<open, queued, held, heldRuns, ends, shown, dropped, folded>>
       ELSE IF n \in held
       THEN /\ heldRuns' = FALSE
            /\ UNCHANGED <<mineIn, open, unsent, queued, held, ends, quelled, shown, dropped, folded>>
       ELSE IF ends > 0
       THEN /\ ends' = 0 /\ unsent' = FALSE /\ mineIn' = (mineIn \/ unsent)
            /\ UNCHANGED <<open, queued, held, heldRuns, quelled, shown, dropped, folded>>
       ELSE IF open = "wake" /\ Fault # "neverends" THEN Close
       ELSE UNCHANGED <<mineIn, open, unsent, queued, held, heldRuns, ends, quelled, shown, dropped, folded>>

MineBegins ==
    /\ UNCHANGED <<cancelled, ending>>
    /\ run = "none" /\ mineIn /\ run' = "mine" /\ mineIn' = FALSE
    /\ UNCHANGED <<ans, results, n, open, unsent, queued, held, heldRuns, ends, quelled, stopped, shown, dropped, prompts,
                   folded>>

MineEnds ==
    /\ UNCHANGED <<cancelled, ending>>
    /\ run = "mine" /\ run' = "none" /\ ans' = TRUE
    /\ UNCHANGED <<mineIn, results, n, open, unsent, queued, held, heldRuns, ends, quelled, stopped, shown, dropped,
                   prompts, folded>>

AnswerRead ==
    IF ending THEN ans /\ StoppedTurnEnds ELSE
    /\ UNCHANGED <<cancelled, ending>>
    /\ ans /\ ans' = FALSE
    /\ UNCHANGED <<run, results, n, stopped, prompts>>
    /\ Close

Next == ChildEnds \/ Submit \/ Stop \/ OwnBegins \/ OwnEnds \/ MineBegins \/ MineEnds \/ AnswerRead

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ cancelled \subseteq 1..(n + results)
    /\ run \in {"none", "mine", "own"} /\ open \in {"none", "prompt", "wake"}
    /\ held \subseteq 1..MaxOwn /\ shown \subseteq 1..MaxOwn /\ dropped \subseteq 1..MaxOwn
    /\ ends \in 0..1 /\ results \in 0..MaxOwn /\ n \in 0..MaxOwn

StoppedResult == (shown \cup held) \cap cancelled = {}
NothingLost == 1..n \subseteq (shown \cup held \cup dropped)
ShownOnce == shown \cap (held \cup dropped) = {}
PromptNotFolded == ~folded
\* The wake's turn is open only while Grok runs the turn it adopted: it always closes.
WakeCloses == open = "wake" => run = "own"
\* A prompt's turn always has its prompt on the way: waiting, with Grok, or answered.
PromptOnTheWay == open = "prompt" => unsent \/ mineIn \/ run = "mine" \/ ans
\* Nothing of Grok's is left to run in an AI the person stopped once its turn is over.
StopEndsDriver == stopped /\ open = "none" => run = "none" /\ results = 0 /\ ~mineIn
WaitsOnlyForOwn == unsent => run = "own"
=============================================================================
