---------------------------- MODULE HarnessOwnTurn ----------------------------
(***************************************************************************)
(* The turns Codex and Muse begin themselves, and the results of Codex's   *)
(* agents (app/drivers/harness_own_turn.cpp, codex_agents.h, and the       *)
(* session manager's take_driver_wake, adopt_own_turn and                  *)
(* open_turn_internal). As v1's rpc driver has them (backends.py           *)
(* codex_idle, codex_prompt, muse_idle, muse_prompt; models/RpcWake.tla).  *)
(*                                                                         *)
(* Codex begins a turn to go on with its goal; Muse one to give the AI its *)
(* sub-agents' results. A prompt of nexus's that crosses one waits for its *)
(* end on Muse. On Codex it is written at once: it joins the turn that     *)
(* runs, or has one of its own, and the answer says which; until then      *)
(* nobody knows whether the end of Codex's own turn is the prompt's.       *)
(* Codex begins no turn when its agents end: their results are kept for    *)
(* the next prompt, and once none runs a wake opens to give them.          *)
(*                                                                         *)
(* hold is a stated wait of the account's (a throttle): the person's       *)
(* prompts go, a wake waits for its end.                                   *)
(*                                                                         *)
(* Kept out: steers (HarnessSteers.tla); a turn Codex begins between a     *)
(* prompt's writing and its reading (it joins, and if it cannot the prompt *)
(* 's own turn is adopted as the wake's); a stop while a prompt waits      *)
(* (crossings_test.cpp).                                                   *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Harness, MaxOwn, MaxPrompts, MaxAgents, Fault

VARIABLES
    run,       \* what the harness runs: "none", "mine" (a prompt of nexus's) or "own"; "joined": both
    mineIn,    \* the open turn's prompt is written and the harness has not begun it
    n,         \* own turns begun; the last is the one that runs
    open,      \* nexus's open turn: "none", "prompt" or "wake"
    unsent,    \* the open turn's prompt waits for an own turn to end (Muse)
    endWaits,  \* an own turn ended before the harness said what became of the prompt (Codex)
    queued,    \* prompts in the session's queue
    held,      \* own turns whose lines the adapter holds
    heldRuns,  \* and the last of them has not ended
    quelled,   \* the running own turn was dropped
    stopped,   \* the person has the AI stopped
    hold,      \* the account waits
    shown,     \* own turns whose words are in the conversation
    dropped,   \* history: own turns dropped because the AI was stopped
    agents,    \* Codex's agents that run
    ended,     \* how many have ended
    results,   \* results kept
    gave,      \* results given to the AI
    prompts    \* history: prompts submitted

vars == <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped, agents,
          ended, results, gave, prompts>>

Init ==
    /\ run = "none" /\ mineIn = FALSE /\ n = 0 /\ open = "none" /\ unsent = FALSE /\ endWaits = FALSE /\ queued = 0
    /\ held = {} /\ heldRuns = FALSE /\ quelled = FALSE /\ stopped = FALSE /\ hold = FALSE
    /\ shown = {} /\ dropped = {} /\ agents = 0 /\ ended = 0 /\ results = {} /\ gave = {} /\ prompts = 0

\* A prompt's turn opens, what is held first. rq: the queue after this prompt has left it.
OpenAs(kind, rq) ==
    LET crosses == quelled \/ heldRuns
        waits == crosses /\ Harness = "muse" IN
    /\ open' = kind /\ queued' = rq
    /\ shown' = shown \cup held /\ held' = {} /\ heldRuns' = FALSE
    /\ unsent' = waits /\ mineIn' = ~waits
    /\ quelled' = (quelled /\ waits)
    /\ gave' = gave \cup results /\ results' = (IF Fault = "twice" THEN results ELSE {})
    /\ UNCHANGED dropped

\* At rest, with something for the AI: the own turns held (opened as one, which only the last one's end closes), or
\* results once no agent runs.
Rest(h, s, res, ag) ==
    IF h # {} /\ ~s /\ ~hold'
    THEN /\ shown' = shown \cup h /\ held' = {} /\ heldRuns' = FALSE
         /\ open' = (IF heldRuns THEN "wake" ELSE "none")
         /\ results' = res
         /\ UNCHANGED <<unsent, mineIn, quelled, gave, dropped, queued>>
    ELSE IF h = {} /\ res # {} /\ ag = 0 /\ ~s /\ ~hold' /\ Fault # "nowake"
    THEN /\ open' = "wake" /\ mineIn' = TRUE /\ gave' = gave \cup res /\ results' = {}
         /\ UNCHANGED <<unsent, queued, shown, held, heldRuns, quelled, dropped>>
    ELSE /\ open' = "none" /\ results' = res
         /\ UNCHANGED <<unsent, mineIn, queued, shown, held, heldRuns, quelled, dropped, gave>>

Close == IF queued > 0 /\ ~stopped THEN OpenAs("prompt", queued - 1) ELSE Rest(held, stopped, results, agents)

\* The person's prompt: it ends a stop, and waits while a turn is open.
Submit ==
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1 /\ stopped' = FALSE
    /\ UNCHANGED <<run, n, endWaits, hold, agents, ended>>
    /\ IF open = "none" THEN OpenAs("prompt", queued)
       ELSE /\ queued' = queued + 1
            /\ UNCHANGED <<open, unsent, mineIn, held, heldRuns, quelled, shown, dropped, results, gave>>

\* The person's /stop, not while a prompt waits. When the harness ends what runs is its own affair.
Stop ==
    /\ ~stopped /\ ~unsent /\ ~mineIn
    /\ stopped' = TRUE /\ queued' = 0
    /\ UNCHANGED <<run, mineIn, n, open, unsent, endWaits, held, heldRuns, quelled, hold, shown, dropped, agents, ended,
                   results, gave, prompts>>

OwnBegins ==
    /\ run = "none" /\ ~mineIn /\ open = "none" /\ n < MaxOwn
    /\ run' = "own" /\ n' = n + 1
    /\ UNCHANGED <<mineIn, unsent, endWaits, queued, stopped, hold, agents, ended, results, gave, prompts>>
    /\ IF Fault = "unread" THEN UNCHANGED <<open, held, heldRuns, quelled, shown, dropped>>
       ELSE IF stopped
       THEN /\ quelled' = TRUE /\ dropped' = dropped \cup {n + 1} \cup held /\ held' = {} /\ heldRuns' = FALSE
            /\ UNCHANGED <<open, shown>>
       ELSE IF hold THEN held' = held \cup {n + 1} /\ heldRuns' = TRUE /\ UNCHANGED <<open, quelled, shown, dropped>>
       ELSE open' = "wake" /\ shown' = shown \cup {n + 1} /\ UNCHANGED <<held, heldRuns, quelled, dropped>>

OwnEnds ==
    /\ run = "own" /\ run' = "none"
    /\ UNCHANGED <<n, stopped, hold, agents, ended, prompts>>
    /\ IF quelled
       THEN /\ quelled' = FALSE /\ unsent' = FALSE /\ mineIn' = (mineIn \/ unsent)
            /\ UNCHANGED <<open, endWaits, queued, held, heldRuns, shown, dropped, results, gave>>
       ELSE IF n \in held
       THEN heldRuns' = FALSE /\ UNCHANGED <<mineIn, open, unsent, endWaits, queued, held, quelled, shown, dropped,
                                             results, gave>>
       ELSE IF unsent
       THEN /\ unsent' = FALSE /\ mineIn' = TRUE
            /\ UNCHANGED <<open, endWaits, queued, held, heldRuns, quelled, shown, dropped, results, gave>>
       ELSE IF mineIn /\ Fault # "firstend"
       THEN endWaits' = TRUE /\ UNCHANGED <<mineIn, open, unsent, queued, held, heldRuns, quelled, shown, dropped, results,
                                            gave>>
       ELSE endWaits' = FALSE /\ Close

\* The harness begins the prompt and says so.
MineBegins ==
    /\ mineIn /\ (run = "none" \/ (run = "own" /\ Harness = "codex"))
    /\ run' = (IF run = "own" THEN "joined" ELSE "mine")
    /\ mineIn' = FALSE /\ endWaits' = FALSE
    /\ UNCHANGED <<n, open, unsent, queued, held, heldRuns, quelled, stopped, hold, shown, dropped, agents, ended, results,
                   gave, prompts>>

\* throttled: the turn failed because the account must wait.
MineEnds(throttled) ==
    /\ run \in {"mine", "joined"} /\ run' = "none"
    /\ throttled => run = "mine"
    /\ hold' = (hold \/ throttled)
    /\ UNCHANGED <<n, endWaits, stopped, agents, ended, prompts>>
    /\ Close

HoldEnds ==
    /\ hold /\ hold' = FALSE
    /\ UNCHANGED <<run, n, endWaits, stopped, agents, ended, prompts>>
    /\ IF open = "none" THEN Rest(held, stopped, results, agents)
       ELSE UNCHANGED <<open, unsent, mineIn, queued, held, heldRuns, quelled, shown, dropped, results, gave>>

AgentStarts ==
    /\ Harness = "codex" /\ run \in {"mine", "joined"} /\ agents + ended < MaxAgents
    /\ agents' = agents + 1
    /\ UNCHANGED <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped,
                   ended, results, gave, prompts>>

AgentEnds ==
    /\ agents > 0 /\ agents' = agents - 1 /\ ended' = ended + 1
    /\ UNCHANGED <<run, n, endWaits, stopped, hold, prompts>>
    /\ IF open = "none" /\ run # "own" THEN Rest(held, stopped, results \cup {ended + 1}, agents - 1)
       ELSE /\ results' = results \cup {ended + 1}
            /\ UNCHANGED <<open, unsent, mineIn, queued, held, heldRuns, quelled, shown, dropped, gave>>

Next == \/ Submit \/ Stop \/ OwnBegins \/ OwnEnds \/ MineBegins \/ HoldEnds \/ AgentStarts \/ AgentEnds
        \/ \E t \in BOOLEAN : MineEnds(t)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ run \in {"none", "mine", "own", "joined"} /\ open \in {"none", "prompt", "wake"}
    /\ held \subseteq 1..MaxOwn /\ shown \subseteq 1..MaxOwn /\ dropped \subseteq 1..MaxOwn

NothingLost == 1..n \subseteq (shown \cup held \cup dropped)
ShownOnce == shown \cap (held \cup dropped) = {}
\* Every result is kept or given, never both.
ResultsKept == 1..ended \subseteq (results \cup gave) /\ results \cap gave = {}
\* At rest nothing for the AI waits but for a stop, a hold or an agent that runs.
ResultsWake == open = "none" /\ results # {} => agents > 0 \/ stopped \/ hold
\* An open turn has its prompt on the way or the harness at work on it.
TurnIsReal == open # "none" => unsent \/ mineIn \/ run # "none"
PromptNotFolded == unsent => run = "own"
=============================================================================
