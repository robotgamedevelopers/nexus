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
(* prompts go, a wake waits for its end; words the AI says, an agent of its *)
(* at work in an open turn, or a turn that ends well, end it.              *)
(*                                                                         *)
(* Kept out: steers (HarnessSteers.tla); a turn Codex begins between a     *)
(* prompt's writing and its reading (it joins, and if it cannot the prompt *)
(* 's own turn is adopted as the wake's); a stop while a prompt waits      *)
(* (crossings_test.cpp).                                                   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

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
    interrupted, \* the current prompt turn was stopped, even if Submit has lifted stopped
    hold,      \* the account waits
    shown,     \* own turns whose words are in the conversation
    dropped,   \* history: own turns dropped because the AI was stopped
    agents,    \* running children, numbered in start order
    ended,     \* IDs of completed children, which may finish in either order on Muse
    results,   \* pending IDs; Muse retains stopped IDs too until the wake decision
    cancelled, \* IDs covered by a stop, including agents still running
    ending,    \* the person stopped the turn that is open: the driver ends with it
    gave,      \* live results settled by opening a turn (only Codex puts them in a prompt)
    prompts    \* history: prompts submitted

vars == <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped, agents,
          ended, results, gave, cancelled, ending, interrupted, prompts>>

Started == Cardinality(ended) + agents
Running == (1..Started) \ ended

Init ==
    /\ run = "none" /\ mineIn = FALSE /\ n = 0 /\ open = "none" /\ unsent = FALSE /\ endWaits = FALSE /\ queued = 0
    /\ held = {} /\ heldRuns = FALSE /\ quelled = FALSE /\ stopped = FALSE /\ interrupted = FALSE /\ hold = FALSE
    /\ shown = {} /\ dropped = {} /\ agents = 0 /\ ended = {} /\ cancelled = {} /\ results = {} /\ gave = {} /\ prompts = 0 /\ ending = FALSE

\* A prompt's turn opens, what is held first. rq: the queue after this prompt has left it.
OpenAs(kind, rq) ==
    LET crosses == quelled \/ heldRuns
        waits == crosses /\ Harness = "muse" IN
    /\ open' = kind /\ queued' = rq
    /\ shown' = shown \cup held /\ held' = {} /\ heldRuns' = FALSE
    /\ unsent' = waits /\ mineIn' = ~waits
    /\ quelled' = (quelled /\ waits)
    /\ gave' = gave \cup (results \ cancelled) /\ results' = (IF Fault = "twice" THEN results ELSE {})
    /\ UNCHANGED dropped

\* At rest, with something for the AI: the own turns held open as one turn, which only the last one's end closes (one that
\* has ended closes at once); and then results, once no agent runs. res, ag: the results kept and the agents that run now.
Rest(res, ag) ==
    LET free == ~stopped' /\ ~hold'
        adopts == held # {} /\ free
        runsOn == adopts /\ heldRuns
        wakes == Harness = "codex" /\ free /\ ~runsOn /\ res # {} /\ ag = 0 /\ Fault # "nowake"
        consumes == wakes \/ (adopts /\ Harness = "muse") IN
    /\ shown' = (IF adopts THEN shown \cup held ELSE shown)
    /\ held' = (IF adopts THEN {} ELSE held)
    /\ heldRuns' = (heldRuns /\ ~adopts)
    /\ open' = (IF runsOn \/ wakes THEN "wake" ELSE "none")
    /\ mineIn' = (mineIn \/ wakes)
    /\ results' = (IF consumes THEN {} ELSE res)
    /\ gave' = (IF consumes THEN gave \cup (res \ cancelled) ELSE gave)
    /\ UNCHANGED <<unsent, queued, quelled, dropped>>

Close == IF queued > 0 /\ ~stopped THEN OpenAs("prompt", queued - 1) ELSE Rest(results, agents)

\* The person's prompt: it ends a stop, and waits while a turn is open.
Submit ==
    /\ UNCHANGED <<cancelled, ending, interrupted>>
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1 /\ stopped' = FALSE
    /\ hold' = (hold /\ (open # "none" \/ held = {}))  \* what is held is shown in the turn that opens
    /\ UNCHANGED <<run, n, endWaits, agents, ended>>
    /\ IF open = "none" THEN OpenAs("prompt", queued)
       ELSE /\ queued' = queued + 1
            /\ UNCHANGED <<open, unsent, mineIn, held, heldRuns, quelled, shown, dropped, results, gave>>

\* The driver of an AI the person stopped ends once no turn is open (end_stopped_driver), and with it what the harness ran,
\* its agents and their results. A prompt given since opens on a fresh one, in the same conversation.
FreshDriver ==
    /\ run' = "none" /\ unsent' = FALSE /\ endWaits' = FALSE /\ held' = {} /\ heldRuns' = FALSE /\ quelled' = FALSE
    /\ interrupted' = FALSE /\ ending' = FALSE /\ dropped' = dropped \cup held
    /\ agents' = 0 /\ results' = {} /\ ended' = ended \cup Running /\ cancelled' = cancelled \cup Running \cup results
    /\ open' = (IF queued' < queued THEN "prompt" ELSE "none") /\ mineIn' = (queued' < queued)
    /\ UNCHANGED <<n, shown, gave, prompts>>
StoppedTurnEnds == queued' = (IF queued > 0 THEN queued - 1 ELSE 0) /\ FreshDriver /\ UNCHANGED stopped
Ends == Fault # "keepsdriver"
HasDriver == ~(stopped /\ open = "none" /\ Ends)

\* The person's /stop, not while a prompt waits. What is held goes with it. When the harness ends what runs is its own
\* affair, and then its driver ends.
StopAtRest == stopped' = TRUE /\ queued' = queued /\ FreshDriver /\ UNCHANGED hold
StopAtWork ==
    /\ stopped' = TRUE /\ queued' = 0 /\ ending' = Ends
    /\ interrupted' = (run \in {"mine", "joined"})
    /\ dropped' = dropped \cup held /\ held' = {} /\ heldRuns' = FALSE /\ quelled' = (quelled \/ heldRuns)
    /\ cancelled' = cancelled \cup results \cup Running
    /\ results' = (IF Harness = "muse" /\ held = {} THEN results ELSE {})
    /\ UNCHANGED <<run, mineIn, n, open, unsent, endWaits, hold, shown, agents, ended, gave, prompts>>
Stop ==
    /\ ~stopped /\ ~unsent /\ ~mineIn
    /\ IF open = "none" /\ Ends THEN StopAtRest ELSE StopAtWork

\* A sibling can lift the stop without opening a prompt on this session.
Lift ==
    /\ Harness = "muse" /\ stopped /\ stopped' = FALSE
    /\ UNCHANGED <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, interrupted, hold,
                   shown, dropped, agents, ended, results, gave, cancelled, ending, prompts>>

\* A native turn without a result ID still runs. Only a nonempty batch
\* consisting entirely of cancelled IDs is interrupted after Lift.
Eligible == IF Fault = "stoppedresult" THEN results ELSE results \ cancelled
Suppress == stopped \/ (Harness = "muse" /\ results # {} /\ Eligible = {})

OwnBegins ==
    /\ UNCHANGED <<cancelled, ending, interrupted>>
    /\ HasDriver /\ run = "none" /\ ~mineIn /\ open = "none" /\ n < MaxOwn
    /\ run' = "own" /\ n' = n + 1
    /\ UNCHANGED <<mineIn, unsent, endWaits, queued, stopped, hold, agents, ended, prompts>>
    /\ LET consume == Harness = "muse" /\ (~hold \/ Suppress)
       IN /\ results' = IF consume THEN {} ELSE results
          /\ gave' = IF consume /\ ~Suppress THEN gave \cup Eligible ELSE gave
    /\ IF Fault = "unread" THEN UNCHANGED <<open, held, heldRuns, quelled, shown, dropped>>
       ELSE IF Suppress
       THEN /\ quelled' = TRUE /\ dropped' = dropped \cup {n + 1} \cup held /\ held' = {} /\ heldRuns' = FALSE
            /\ UNCHANGED <<open, shown>>
       ELSE IF hold THEN held' = held \cup {n + 1} /\ heldRuns' = TRUE /\ UNCHANGED <<open, quelled, shown, dropped>>
       ELSE open' = "wake" /\ shown' = shown \cup {n + 1} /\ UNCHANGED <<held, heldRuns, quelled, dropped>>

OwnEnds ==
    IF ending /\ run = "own" /\ open = "wake" /\ ~quelled THEN StoppedTurnEnds /\ UNCHANGED hold ELSE
    /\ UNCHANGED <<cancelled, ending, interrupted>>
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
    /\ UNCHANGED <<cancelled, ending, interrupted>>
    /\ mineIn /\ (run = "none" \/ (run = "own" /\ Harness = "codex"))
    /\ run' = (IF run = "own" THEN "joined" ELSE "mine")
    /\ mineIn' = FALSE /\ endWaits' = FALSE
    /\ UNCHANGED <<n, open, unsent, queued, held, heldRuns, quelled, stopped, hold, shown, dropped, agents, ended, results,
                   gave, prompts>>

MineEnds ==
    IF ending THEN run \in {"mine", "joined"} /\ hold' = FALSE /\ StoppedTurnEnds ELSE
    /\ interrupted' = FALSE /\ UNCHANGED <<cancelled, ending>>
    /\ run \in {"mine", "joined"} /\ run' = "none" /\ hold' = FALSE
    /\ UNCHANGED <<n, endWaits, stopped, agents, ended, prompts>>
    /\ Close

\* The harness refuses the prompt: the account must wait. The turn has failed.
MineRefused ==
    /\ UNCHANGED <<cancelled, ending, interrupted>>
    /\ mineIn /\ run = "none"
    /\ hold' = TRUE /\ endWaits' = FALSE
    /\ UNCHANGED <<run, n, stopped, agents, ended, prompts>>
    /\ IF queued > 0 /\ ~stopped THEN OpenAs("prompt", queued - 1)
       ELSE /\ open' = "none" /\ mineIn' = FALSE  \* hold': nothing else opens
            /\ UNCHANGED <<unsent, queued, held, heldRuns, quelled, shown, dropped, results, gave>>

HoldEnds ==
    /\ UNCHANGED <<cancelled, ending, interrupted>>
    /\ hold /\ hold' = FALSE
    /\ UNCHANGED <<run, n, endWaits, stopped, agents, ended, prompts>>
    /\ IF open = "none" THEN Rest(results, agents)
       ELSE UNCHANGED <<open, unsent, mineIn, queued, held, heldRuns, quelled, shown, dropped, results, gave>>

AgentStarts ==
    \* A running report from the interrupted parent can first identify a child after Stop.
    /\ UNCHANGED <<interrupted, ending>>
    /\ cancelled' = (IF interrupted THEN cancelled \cup {Started + 1} ELSE cancelled)
    /\ run \in {"mine", "joined"} /\ Started < MaxAgents
    /\ Harness = "codex" \/ ~stopped
    /\ agents' = agents + 1 /\ hold' = FALSE  \* the AI is at work
    /\ UNCHANGED <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, shown, dropped,
                   ended, results, gave, prompts>>

AgentEndsId(id) ==
    /\ id \in Running
    /\ Harness = "muse" \/ id = Cardinality(ended) + 1
    /\ UNCHANGED <<cancelled, ending, interrupted>>
    /\ agents > 0 /\ agents' = agents - 1 /\ ended' = ended \cup {id}
    /\ hold' = (hold /\ (open = "none" \/ agents = 1))  \* others still at work in an open turn
    /\ UNCHANGED <<run, n, endWaits, stopped, prompts>>
    /\ LET discard == Harness = "codex" /\ id \in cancelled /\ (Fault # "stoppedresult" \/ stopped)
           kept == IF discard THEN results ELSE results \cup {id}
       IN IF open = "none" /\ run # "own" THEN Rest(kept, agents - 1)
          ELSE /\ results' = kept
               /\ UNCHANGED <<open, unsent, mineIn, queued, held, heldRuns, quelled, shown, dropped, gave>>

AgentEnds == \E id \in Running : AgentEndsId(id)

Next == \/ Submit \/ Stop \/ Lift \/ OwnBegins \/ OwnEnds \/ MineBegins \/ MineEnds \/ MineRefused \/ HoldEnds \/ AgentStarts
        \/ AgentEnds

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ (interrupted => run \in {"mine", "joined"})
    /\ cancelled \cup ended \subseteq 1..Started
    /\ run \in {"none", "mine", "own", "joined"} /\ open \in {"none", "prompt", "wake"}
    /\ held \subseteq 1..MaxOwn /\ shown \subseteq 1..MaxOwn /\ dropped \subseteq 1..MaxOwn

NothingLost == 1..n \subseteq (shown \cup held \cup dropped)
ShownOnce == shown \cap (held \cup dropped) = {}
\* A Codex /stop is a blank slate for pending work, even a finished agent's
\* result still waiting for delivery. It preserves the conversation, including
\* results already given. ResultsKept and StoppedResult together account for
\* each completion exactly once as pending, given or deliberately cancelled.
ResultsKept == /\ ended = (results \cup gave \cup (cancelled \cap ended))
               /\ results \cap gave = {}
\* Nothing of the harness's is left to run in an AI the person stopped once its turn is over.
StopEndsDriver == stopped /\ open = "none" => run = "none" /\ agents = 0 /\ results = {} /\ ~mineIn
StoppedResult == /\ cancelled \cap gave = {}
                 /\ (Harness = "codex" => cancelled \cap results = {})
                 /\ (interrupted => Running \subseteq cancelled)
\* At rest nothing for the AI waits but for a stop, a hold or an agent that runs.
ResultsWake == Harness = "codex" /\ open = "none" /\ results # {} => agents > 0 \/ stopped \/ hold
\* An open turn has its prompt on the way or the harness at work on it.
TurnIsReal == open # "none" => unsent \/ mineIn \/ run # "none"
\* And a prompt on its way, or at work, has its turn.
PromptHasItsTurn == unsent \/ mineIn \/ run \in {"mine", "joined"} => open # "none"
PromptNotFolded == unsent => run = "own"
=============================================================================
