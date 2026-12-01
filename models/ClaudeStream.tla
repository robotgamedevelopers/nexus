---------------------------- MODULE ClaudeStream ----------------------------
(***************************************************************************)
(* A TRACER'S MODEL (src/driver/claude_stream.h, not the product): the    *)
(* native Claude driver's control channel and one turn at a time, with    *)
(* the claude CLI over stream-json on one side and the driver protocol    *)
(* (docs/driver-protocol.md) on the other. No Agent SDK in between: the   *)
(* driver itself sends initialize, answers every control request Claude  *)
(* makes, writes the prompt and the interrupt, and turns Claude's result  *)
(* into the turn's done.                                                   *)
(*                                                                         *)
(*   init      the initialize request: unsent, sent, answered             *)
(*   open      the open turn, 0 for none                                   *)
(*   stage     the open turn's prompt: none, held (initialize unanswered),*)
(*             written (in Claude's input)                                 *)
(*   stopping  a stop was taken for the open turn                          *)
(*   running   Claude runs a prompt it has not answered with a result     *)
(*   reqs      Claude's control requests made and not yet read by the     *)
(*             driver (each is answered when read)                         *)
(*   ended     the driver has ended (its input ended, Claude exited, or   *)
(*             it refused a line)                                          *)
(*                                                                         *)
(* History, for the properties: last (the last turn sent), dones (dones   *)
(* written per turn), outcome (each turn's done), stopped (the turns a    *)
(* stop was taken for), wrote (the turns whose prompt reached Claude),    *)
(* intr (interrupts written per turn), answers (answers per request),     *)
(* made (requests Claude made).                                            *)
(*                                                                         *)
(* The server and Claude are the environment: sends (each after the last  *)
(* done, rule 3), stops for any turn at any time, the end of input;       *)
(* Claude's answer to initialize, control requests at any time, a result  *)
(* for the prompt it runs (always after an interrupt, sometimes without   *)
(* one), and its exit.                                                     *)
(*                                                                         *)
(* Bug selects a reversed witness (models/witnesses/WClaudeStream*.cfg):  *)
(*   "early"   the prompt is written before initialize is answered        *)
(*   "twice"   a control request is answered again when read again        *)
(*   "held"    a stop of a held prompt is not ended at once: the prompt  *)
(*             goes to Claude once initialize is answered                  *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS MaxTurn, Ids, Bug

VARIABLES init, open, stage, stopping, running, reqs, ended,
          last, dones, outcome, stopped, wrote, intr, answers, made
vars == <<init, open, stage, stopping, running, reqs, ended, last, dones, outcome, stopped, wrote, intr, answers, made>>

Turns == 1..MaxTurn
None == "none"

TypeOK ==
    /\ init \in {"unsent", "sent", "answered"}
    /\ open \in 0..MaxTurn
    /\ stage \in {"none", "held", "written"}
    /\ stopping \in BOOLEAN
    /\ running \in BOOLEAN
    /\ reqs \subseteq Ids
    /\ ended \in BOOLEAN
    /\ last \in 0..MaxTurn
    /\ dones \in [Turns -> 0..2]
    /\ outcome \in [Turns -> {None, "ok", "stopped", "error"}]
    /\ stopped \subseteq Turns
    /\ wrote \subseteq Turns
    /\ intr \in [Turns -> 0..2]
    /\ answers \in [Ids -> 0..2]
    /\ made \subseteq Ids

Init ==
    /\ init = "unsent"
    /\ open = 0
    /\ stage = "none"
    /\ stopping = FALSE
    /\ running = FALSE
    /\ reqs = {}
    /\ ended = FALSE
    /\ last = 0
    /\ dones = [t \in Turns |-> 0]
    /\ outcome = [t \in Turns |-> None]
    /\ stopped = {}
    /\ wrote = {}
    /\ intr = [t \in Turns |-> 0]
    /\ answers = [i \in Ids |-> 0]
    /\ made = {}

Live == ~ended

\* The open turn ends with its done: Stream::finish, or the result's done.
DoneWith(o) ==
    /\ dones' = [dones EXCEPT ![open] = @ + 1]
    /\ outcome' = [outcome EXCEPT ![open] = o]
    /\ open' = 0
    /\ stage' = "none"
    /\ stopping' = FALSE

\* Stream::start: hello, then initialize.
Start ==
    /\ Live /\ init = "unsent"
    /\ init' = "sent"
    /\ UNCHANGED <<open, stage, stopping, running, reqs, ended, last, dones, outcome, stopped, wrote, intr, answers, made>>

\* Claude answers initialize; a held prompt goes in now (Stream::fromClaude, control_response).
InitAnswered ==
    /\ Live /\ init = "sent"
    /\ init' = "answered"
    /\ IF open # 0 /\ stage = "held" /\ (~stopping \/ Bug = "held")
       THEN /\ stage' = "written" /\ running' = TRUE /\ wrote' = wrote \cup {open}
       ELSE UNCHANGED <<stage, running, wrote>>
    /\ UNCHANGED <<open, stopping, reqs, ended, last, dones, outcome, stopped, intr, answers, made>>

\* The server's send (Stream::fromServer, Send): after the last done (rule 3), above the last turn.
Send(n) ==
    /\ Live /\ open = 0 /\ n > last /\ init # "unsent"
    /\ open' = n /\ last' = n /\ stopping' = FALSE
    /\ IF init = "answered" \/ Bug = "early"
       THEN /\ stage' = "written" /\ running' = TRUE /\ wrote' = wrote \cup {n}
       ELSE /\ stage' = "held" /\ UNCHANGED <<running, wrote>>
    /\ UNCHANGED <<init, reqs, ended, dones, outcome, stopped, intr, answers, made>>

\* The server's stop of turn n (Stream::fromServer, Stop): only the open turn's first stop does anything (rule 7).
\* A held prompt never reached Claude, so its turn ends stopped at once; a written one is interrupted.
Stop(n) ==
    /\ Live
    /\ IF n = open /\ open # 0 /\ ~stopping
       THEN /\ stopped' = stopped \cup {n}
            /\ IF stage = "held" /\ Bug # "held"
               THEN /\ DoneWith("stopped") /\ UNCHANGED intr
               ELSE /\ stopping' = TRUE /\ UNCHANGED <<open, stage, dones, outcome>>
                    /\ intr' = IF stage = "written" THEN [intr EXCEPT ![n] = @ + 1] ELSE intr
       ELSE UNCHANGED <<open, stage, stopping, dones, outcome, stopped, intr>>
    /\ UNCHANGED <<init, running, reqs, ended, last, wrote, answers, made>>

\* Claude makes a control request (a permission, a hook, an MCP call), at any time once started.
Request(i) ==
    /\ Live /\ init # "unsent" /\ i \notin made
    /\ reqs' = reqs \cup {i} /\ made' = made \cup {i}
    /\ UNCHANGED <<init, open, stage, stopping, running, ended, last, dones, outcome, stopped, wrote, intr, answers>>

\* The driver reads the request and answers it, once (Stream::fromClaude, control_request).
Answer(i) ==
    /\ Live /\ (i \in reqs \/ (Bug = "twice" /\ i \in made))
    /\ reqs' = reqs \ {i}
    /\ answers' = [answers EXCEPT ![i] = @ + 1]
    /\ UNCHANGED <<init, open, stage, stopping, running, ended, last, dones, outcome, stopped, wrote, intr, made>>

\* Claude's result for the prompt it runs: the open turn's done, stopped when a stop was taken (Stream::fromClaude,
\* result). Claude answers an interrupt with this result; it may also end on its own.
Result(o) ==
    /\ Live /\ running
    /\ running' = FALSE
    /\ IF open # 0 /\ stage = "written"
       THEN DoneWith(IF stopping THEN "stopped" ELSE o)
       ELSE UNCHANGED <<open, stage, stopping, dones, outcome>>
    /\ UNCHANGED <<init, reqs, ended, last, stopped, wrote, intr, answers, made>>

\* The server's input ends, or Claude exits: the driver ends, owing no done (rules 9 and the cut).
End ==
    /\ Live
    /\ ended' = TRUE
    /\ UNCHANGED <<init, open, stage, stopping, running, reqs, last, dones, outcome, stopped, wrote, intr, answers, made>>

Next ==
    \/ Start
    \/ InitAnswered
    \/ \E n \in Turns : Send(n) \/ Stop(n)
    \/ \E i \in Ids : Request(i) \/ Answer(i)
    \/ \E o \in {"ok", "error"} : Result(o)
    \/ End

\* Fairness: the driver reads what Claude writes, and Claude ends what it was interrupted in.
Fairness ==
    /\ WF_vars(Start)
    /\ WF_vars(InitAnswered)
    /\ \A i \in Ids : WF_vars(Answer(i))
    /\ WF_vars(Result("ok") \/ Result("error"))

Spec == Init /\ [][Next]_vars /\ Fairness

----------------------------------------------------------------------------
\* Properties.

\* Nothing goes to Claude before it has answered initialize, so every prompt runs with what nexus told it first.
PromptAfterInit == \A t \in wrote : init = "answered"

\* Every control request Claude makes is answered at most once (and, below, at least once).
AnsweredOnce == \A i \in Ids : answers[i] <= 1

\* Each turn has at most one done (rule 5), and a done says stopped only for a turn the server stopped.
OneDone == \A t \in Turns : dones[t] <= 1
StoppedOnlyIfStopped == \A t \in Turns : outcome[t] = "stopped" => t \in stopped

\* A prompt stopped before it reached Claude never reaches it.
HeldStaysHeld == \A t \in wrote : ~(t \in stopped /\ outcome[t] = "stopped" /\ intr[t] = 0)

\* At most one interrupt per turn: a second stop writes nothing.
OneInterrupt == \A t \in Turns : intr[t] <= 1

\* Liveness: every request Claude makes is answered while the driver lives, and a stopped turn ends.
RequestsAnswered == \A i \in Ids : (i \in reqs) ~> (i \notin reqs \/ ended)
StopEnds == (stopping /\ open # 0) ~> (open = 0 \/ ended)
=============================================================================
