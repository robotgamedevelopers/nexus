---------------------------- MODULE ClaudeDriver ----------------------------
(***************************************************************************)
(* The Claude driver's turns: drivers/claude/src/driver.ts, the driver     *)
(* protocol (docs/driver-protocol.md) on one side and one Agent SDK query  *)
(* on the other.                                                            *)
(*                                                                         *)
(*   phase     the harness's credential check: checking, ready, or ended   *)
(*             (the driver exits; nothing more is written)                 *)
(*   resume    an unanswered --resume id ("given"), which the harness      *)
(*             may not know; a new or answered session has "none"          *)
(*   open      the open turn, 0 for none                                   *)
(*   stage     the open turn's prompt: waiting (behind the credential check*)
(*             or an unanswered interrupt), applying (its settings going   *)
(*             to the harness), pushed (in the query's input, still        *)
(*             withdrawable), taken (read by the query: it runs)           *)
(*   stopping  a stop was taken for the open turn                          *)
(*   textOpen  a text block of the open turn is open on the wire           *)
(*   failure   the error an assistant message reported for the open turn   *)
(*   intFor    the turn whose interrupt has not answered yet, 0 for none   *)
(*   pending   settings received since the last send, for the next one     *)
(*   carry     the open turn's settings, not yet applied                   *)
(*   inUse     the settings the harness runs with ("start": the driver's   *)
(*             own arguments)                                              *)
(*   last      the last turn sent                                          *)
(*   secrets   the server's features line before the first send named      *)
(*             "secrets" (docs/secrets.md)                                 *)
(*   asking    the ask number of the open ask-secret the running turn      *)
(*             waits on, 0 for none                                        *)
(*   asks      the last ask number this driver minted                      *)
(*   bus       the server's features line before the first send echoed     *)
(*             "native-bus" (docs/driver-protocol.md, "Native peer         *)
(*             messaging"): nexus_bus_send may write bus-send              *)
(*                                                                         *)
(* History, for the properties: sent (the turns sent), dones (the dones    *)
(* written per turn), wrote (what the last step wrote), want (the latest   *)
(* value of each setting received), turnWant (want at the open turn's     *)
(* send), act (whether the last step was a stop or secret, and which id).  *)
(*                                                                         *)
(* The server is the environment: its features before any send, sends      *)
(* (each after the last turn's done, sequence rule 3), stops for any turn  *)
(* at any time, settings, secret answers, and the end of input. So is the  *)
(* harness: the credential check's answer, the query reading a prompt,     *)
(* text, tools, nexus_ask_secret and nexus_bus_send calls (a send also     *)
(* from a turn the harness began itself, with no Nexus turn open, to       *)
(* deliver a background agent's result), an assistant's error, the result, *)
(* a refusal (an API key), the stream failing, a --resume id it does not   *)
(* know, and an interrupt's answer. Paid extra usage is no refusal: the    *)
(* turn goes on, and the driver's one notice of it (an `other` error with  *)
(* no turn, test/trace.ts) is outside this machine, as the credential      *)
(* line is (Glenn, 2026-12-03: "Yes, allow it").                           *)
(*                                                                         *)
(* The harness also begins turns of its own, with no Nexus turn open, to   *)
(* give the AI what its background agents returned (docs/driver-          *)
(* protocol.md, "Waking the AI"):                                          *)
(*                                                                         *)
(*   woke      the driver wrote a wake for such a turn and holds it for    *)
(*             the next send                                               *)
(*   own       "wake": the open turn is the send the wake opened, that   *)
(*             held turn and nothing more (no prompt, so no settings go    *)
(*             in: they wait in pending for the next send); "first": a     *)
(*             send that crossed the wake runs that held turn first, and   *)
(*             its own prompt goes in once that turn ends; "none" else.    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC

CONSTANTS
    MaxTurn,    \* turns are 1..MaxTurn
    MaxAsk,     \* secret asks are 1..MaxAsk (0 in instances without them)
    Fields,     \* the settings (the code has model and effort)
    Values,     \* their values
    Resumes     \* how the driver may be started: "none", or "given" (--resume)

None == "none"
Start == "start"
Turns == 1..MaxTurn
Asks == 1..MaxAsk
Ids == (0..MaxTurn) \cup (0..MaxAsk)
Stages == {"none", "waiting", "applying", "pushed", "taken"}
Failures == {None, "harness", "unreachable", "no-credential", "rate-limit", "usage-limit", "model-limit"}
Windows == {None, "rate-limit", "usage-limit", "model-limit"}
NoChanges == [f \in Fields |-> None]
Changes == [Fields -> Values \cup {None}]
Settled == [Fields -> Values \cup {Start}]
Kinds == {"text", "text-end", "tool", "ask-secret", "bus-send", "wake", "done-ok", "done-stopped", "done-error",
          "error-harness", "error-unreachable", "error-no-credential", "error-session-not-found", "error-usage-limit",
          "error-model-limit", "error-rate-limit"}

VARIABLES phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
          secrets, asking, asks, bus, own, woke, sent, dones, wrote, want, turnWant, answered, act

\* The server's features and the asks. Only the server's line changes bus; every other step keeps it (S, StopWith,
\* SecretWith, and the steps that keep secretVars or driver).
secretVars == <<secrets, asking, asks, bus>>
wakeVars == <<own, woke>>
driver == <<phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
            secrets, asking, asks, bus, own, woke>>
ghost == <<sent, dones, want, turnWant, answered>>
vars == <<driver, ghost, wrote, act>>

TypeOK ==
    /\ phase \in {"checking", "ready", "ended"}
    /\ resume \in {"none", "given"}
    /\ answered \in BOOLEAN
    /\ open \in 0..MaxTurn
    /\ stage \in Stages
    /\ (open = 0) <=> (stage = "none")
    /\ stopping \in BOOLEAN
    /\ textOpen \in BOOLEAN
    /\ failure \in Failures
    /\ intFor \in 0..MaxTurn
    /\ pending \in Changes
    /\ carry \in Changes
    /\ inUse \in Settled
    /\ last \in 0..MaxTurn
    /\ secrets \in BOOLEAN
    /\ asks \in 0..MaxAsk
    /\ asking \in 0..asks
    /\ bus \in BOOLEAN
    /\ own \in {"none", "wake", "first"}
    /\ own # "none" => open # 0
    /\ woke \in BOOLEAN
    /\ woke => open = 0 /\ intFor = 0 /\ phase # "checking"
    /\ sent \subseteq Turns
    /\ dones \in [Turns -> Nat]
    /\ wrote \in Seq([k : Kinds, t : Ids])
    /\ want \in Settled
    /\ turnWant \in Settled

W(k, n) == [k |-> k, t |-> n]

\* Settings `c` laid over `base`: a field `c` leaves None stays as it was.
Over(base, c) == [f \in Fields |-> IF c[f] = None THEN base[f] ELSE c[f]]

\* A text block left open is ended first (closeText).
CloseText == IF textOpen THEN <<W("text-end", open)>> ELSE <<>>

InitWith(r) ==
    /\ phase = "checking"
    /\ resume = r
    /\ answered = FALSE
    /\ open = 0
    /\ stage = "none"
    /\ stopping = FALSE
    /\ textOpen = FALSE
    /\ failure = None
    /\ intFor = 0
    /\ pending = NoChanges
    /\ carry = NoChanges
    /\ inUse = [f \in Fields |-> Start]
    /\ last = 0
    /\ secrets = FALSE
    /\ asking = 0
    /\ asks = 0
    /\ bus = FALSE
    /\ own = "none"
    /\ woke = FALSE
    /\ sent = {}
    /\ dones = [n \in Turns |-> 0]
    /\ wrote = <<>>
    /\ want = [f \in Fields |-> Start]
    /\ turnWant = [f \in Fields |-> Start]
    /\ act = [a |-> "init", n |-> 0]

Init == \E r \in Resumes : InitWith(r)

\* The open turn ends with its done (finish): its unapplied settings go back to wait for the next send, under any
\* newer ones, and any open secret ask is dropped. `before` is what is written ahead of the done.
FinishWith(outcome, before, kind, clear) ==
    /\ wrote' = before \o <<W("done-" \o outcome, open)>>
    /\ dones' = [dones EXCEPT ![open] = @ + 1]
    /\ open' = 0
    /\ stage' = "none"
    /\ stopping' = FALSE
    /\ textOpen' = FALSE
    /\ failure' = None
    /\ asking' = 0
    /\ carry' = NoChanges
    /\ pending' = Over(carry, pending)
    /\ own' = "none"
    \* A withdrawn prompt has no result. A lost session remains unconfirmed even if a stop wins.
    /\ answered' = (answered \/ kind \in {"ok", "error"})
    /\ resume' = IF clear /\ kind \in {"ok", "error"} THEN None ELSE resume
    /\ UNCHANGED <<phase, intFor, inUse, last, secrets, asks, sent, want, turnWant, woke>>

Finish(outcome) == FinishWith(outcome, CloseText, None, TRUE)

\* No usable credential (protocol rule 11): the open turn's text block ended, the error with the turn, its done, exit.
RefuseWith(close) ==
    /\ phase # "ended"
    /\ phase' = "ended"
    /\ wrote' = close \o <<W("error-no-credential", open)>> \o (IF open # 0 THEN <<W("done-error", open)>> ELSE <<>>)
    /\ dones' = IF open # 0 THEN [dones EXCEPT ![open] = @ + 1] ELSE dones
    /\ open' = 0
    /\ stage' = "none"
    /\ stopping' = FALSE
    /\ textOpen' = FALSE
    /\ failure' = None
    /\ asking' = 0
    /\ carry' = NoChanges
    /\ own' = "none"
    /\ UNCHANGED <<answered, resume, intFor, pending, inUse, last, secrets, asks, sent, want, turnWant, woke>>

Refuse == RefuseWith(CloseText)

\* Claude does not know the --resume id (sequence rule 10): the old harness is closed (with any interrupt unanswered
\* and any open ask cancelled), a new session starts with the settings in use, and the open turn's prompt goes into it
\* once its credential check passes. A turn being stopped ends there: nothing runs any more. So does a wake's turn: the
\* harness it was the turn of is gone, with its agents, and it has no prompt to give the new one.
NotFoundEnds(settings, outcome) ==
    /\ phase # "ended"
    /\ resume = "given"
    /\ resume' = "none"
    /\ answered' = FALSE
    /\ phase' = "checking"
    /\ intFor' = 0
    /\ asking' = 0
    /\ inUse' = settings
    /\ wrote' = CloseText \o <<W("error-session-not-found", open), W("done-" \o outcome, open)>>
    /\ dones' = [dones EXCEPT ![open] = @ + 1]
    /\ open' = 0
    /\ stage' = "none"
    /\ stopping' = FALSE
    /\ textOpen' = FALSE
    /\ failure' = None
    /\ carry' = NoChanges
    /\ pending' = Over(carry, pending)
    /\ own' = "none"
    /\ woke' = FALSE
    /\ UNCHANGED <<last, secrets, asks, sent, want, turnWant>>

NotFoundStopping(settings) == open # 0 /\ stopping /\ NotFoundEnds(settings, "stopped")

NotFoundWake(settings) == open # 0 /\ ~stopping /\ own = "wake" /\ NotFoundEnds(settings, "error")

\* (A witness takes NotFoundOn alone: a turn being stopped waits again, with nothing left to stop.)
NotFoundOn(settings) ==
    /\ phase # "ended"
    /\ resume = "given"
    /\ resume' = "none"
    /\ answered' = FALSE
    /\ phase' = "checking"
    /\ intFor' = 0
    /\ asking' = 0
    /\ inUse' = settings
    /\ wrote' = CloseText \o <<W("error-session-not-found", open)>>
    /\ stage' = IF stage \in {"applying", "pushed", "taken"} THEN "waiting" ELSE stage
    /\ textOpen' = FALSE
    /\ failure' = None
    /\ own' = "none"
    /\ woke' = FALSE
    /\ UNCHANGED <<open, stopping, pending, carry, last, secrets, asks, sent, dones, want, turnWant>>

NotFoundGoingOn(settings) == ~(open # 0 /\ (stopping \/ own = "wake")) /\ NotFoundOn(settings)

NotFound == NotFoundStopping(inUse) \/ NotFoundWake(inUse) \/ NotFoundGoingOn(inUse)

\* The driver exits on a failure it cannot go on from: the cause with the open turn, which the server cuts.
Fail ==
    /\ phase # "ended"
    /\ phase' = "ended"
    /\ asking' = 0
    /\ wrote' = <<W("error-harness", open)>>
    /\ UNCHANGED <<resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secrets, asks, ghost, wakeVars>>

-----------------------------------------------------------------------------
\* The server.

\* The server's features line, written right after hello and before any send (docs/driver-protocol.md): whether it
\* names "secrets" (s) and echoes "native-bus" (b). A line naming neither changes nothing the model holds. The one step
\* that changes bus, so it is taken outside S.
ServerLine(s, b) ==
    /\ s \/ b
    /\ s => MaxAsk > 0
    /\ phase # "ended"
    /\ ~secrets /\ ~bus
    /\ last = 0
    /\ open = 0
    /\ secrets' = s
    /\ bus' = b
    /\ wrote' = <<>>
    /\ act' = [a |-> "step", n |-> 0]
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   asking, asks, ghost, wakeVars>>

Send(n) ==
    /\ phase # "ended"
    /\ open = 0
    /\ ~woke
    /\ n > last
    /\ open' = n
    /\ last' = n
    /\ stage' = "waiting"
    /\ carry' = pending
    /\ pending' = NoChanges
    /\ sent' = sent \cup {n}
    /\ turnWant' = want
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, stopping, textOpen, failure, intFor, inUse, secretVars, answered, dones, want, wakeVars>>

\* A send with the harness's own turn held (woke): that turn runs as this one's. The server's send names the wake
\* (w) when it opened for it: the held turn is all of it; otherwise the send crossed the wake, and its prompt goes in
\* once the held turn ends (OwnEnd), with the settings received before it, as any turn's. A wake's turn takes none:
\* they wait, as they were, for the next send.
SendOwn(n, w) ==
    /\ phase # "ended"
    /\ open = 0
    /\ woke
    /\ n > last
    /\ open' = n
    /\ last' = n
    /\ stage' = "taken"
    /\ own' = IF w THEN "wake" ELSE "first"
    /\ woke' = FALSE
    /\ carry' = IF w THEN NoChanges ELSE pending
    /\ pending' = IF w THEN pending ELSE NoChanges
    /\ sent' = sent \cup {n}
    /\ turnWant' = IF w THEN turnWant ELSE want
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, stopping, textOpen, failure, intFor, inUse, secretVars, answered, dones, want>>

\* A stop ends what runs when it arrives: a prompt not yet read by the query is withdrawn and the turn ends at once;
\* one the query runs is interrupted, and any open secret ask is cancelled so the tool call settles without waiting on
\* the server's dialog. A stop for a turn that is not open, or already stopping, changes nothing.
StopRunning(n) ==
    /\ stopping' = TRUE
    /\ intFor' = n
    /\ asking' = 0
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stage, textOpen, failure, pending, carry, inUse, last, secrets, asks,
                   ghost, wakeVars>>

StopIgnored == UNCHANGED <<driver, ghost>> /\ wrote' = <<>>

\* A witness passes its broken early stop (the prompt withdrawn) or running stop (an interrupt) in place of the real one.
StopWith(n, early, running) ==
    /\ phase # "ended"
    /\ act' = [a |-> "stop", n |-> n]
    /\ UNCHANGED bus
    /\ IF n # open \/ stopping THEN StopIgnored
       ELSE IF stage # "taken" THEN early
       ELSE running

Stop(n) == StopWith(n, Finish("stopped"), StopRunning(n))

Settings(c) ==
    /\ phase # "ended"
    /\ c # NoChanges
    /\ pending' = Over(pending, c)
    /\ want' = Over(want, c)
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, intFor, carry, inUse, last,
                   secretVars, answered, sent, dones, turnWant, wakeVars>>

\* The server's answer to ask `a`: settles the open ask when `a` is it, and is skipped otherwise (docs/secrets.md).
SecretWith(a, match) ==
    /\ phase # "ended"
    /\ a \in Asks
    /\ act' = [a |-> "secret", n |-> a]
    /\ asking' = IF match THEN 0 ELSE asking
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secrets, asks, bus, ghost, wakeVars>>

Secret(a) == SecretWith(a, a = asking)

EndInput ==
    /\ phase # "ended"
    /\ phase' = "ended"
    /\ asking' = 0
    /\ wrote' = <<>>
    /\ UNCHANGED <<resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secrets, asks, ghost, wakeVars>>

-----------------------------------------------------------------------------
\* The driver's own steps.

\* A renewed login or a tool outage at a turn boundary starts another process on the same session.
Relaunch ==
    /\ phase = "ready" /\ stage = "waiting" /\ ~stopping /\ intFor = 0
    /\ phase' = "checking"
    /\ resume' = "given"
    /\ answered' = FALSE
    /\ woke' = FALSE
    /\ wrote' = <<>>
    /\ UNCHANGED <<open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secretVars, own, sent, dones, want, turnWant>>

CheckPass ==
    /\ phase = "checking"
    /\ phase' = "ready"
    /\ wrote' = <<>>
    /\ UNCHANGED <<resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secretVars, ghost, wakeVars>>

\* A turn's start, behind every operation before it: an interrupt not yet answered holds it.
Apply ==
    /\ phase = "ready"
    /\ stage = "waiting"
    /\ ~stopping
    /\ intFor = 0
    /\ stage' = "applying"
    /\ inUse' = Over(inUse, carry)
    /\ carry' = NoChanges
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stopping, textOpen, failure, intFor, pending, last, secretVars,
                   ghost, wakeVars>>

Push ==
    /\ phase = "ready"
    /\ stage = "applying"
    /\ stage' = "pushed"
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secretVars, ghost, wakeVars>>

-----------------------------------------------------------------------------
\* The harness.

Take ==
    /\ phase # "ended"
    /\ stage = "pushed"
    /\ stage' = "taken"
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secretVars, ghost, wakeVars>>

Answer ==
    /\ phase # "ended"
    /\ intFor # 0
    /\ intFor' = 0
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, pending, carry, inUse, last,
                   secretVars, ghost, wakeVars>>

\* What the query writes is the open turn's while its prompt is in the query; otherwise it is dropped.
Running == phase = "ready" /\ stage \in {"pushed", "taken"}

Unchanged == UNCHANGED <<phase, resume, open, stage, stopping, failure, intFor, pending, carry, inUse, last,
                         secretVars, ghost, wakeVars>>

Delta ==
    /\ Running
    /\ textOpen' = TRUE
    /\ wrote' = <<W("text", open)>>
    /\ Unchanged

BlockEnd ==
    /\ Running
    /\ textOpen' = FALSE
    /\ wrote' = CloseText
    /\ Unchanged

\* Text that came only in an assistant message: a whole block.
BlockText ==
    /\ Running
    /\ textOpen' = FALSE
    /\ wrote' = <<W("text", open), W("text-end", open)>>
    /\ Unchanged

Tool ==
    /\ Running
    /\ textOpen' = FALSE
    /\ wrote' = CloseText \o <<W("tool", open)>>
    /\ Unchanged

\* The AI calls nexus_ask_secret(account, what, why) (docs/secrets.md): while a turn runs without stopping, after a
\* server line naming secrets, with no other ask open, the driver mints the next ask number, writes ask-secret and
\* waits for its secret line; otherwise it answers the tool locally (no-client, busy or cancelled) without writing.
AskSent ==
    /\ Running
    /\ ~stopping
    /\ secrets
    /\ asking = 0
    /\ asks < MaxAsk
    /\ asks' = asks + 1
    /\ asking' = asks + 1
    /\ wrote' = <<W("ask-secret", asks + 1)>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secrets, ghost, wakeVars>>

AskRefused ==
    /\ MaxAsk > 0
    /\ Running
    /\ (~secrets \/ asking # 0 \/ stopping)
    /\ wrote' = <<>>
    /\ UNCHANGED <<driver, ghost>>

Ask == AskSent \/ AskRefused

\* The AI calls nexus_bus_send (docs/driver-protocol.md, "Native peer messaging"): from the turn the server sent, or
\* from a turn the harness began itself with no Nexus turn open (to deliver a background agent's result), so not only
\* while Running. Past the credential check, on a server that echoed native-bus, once the server has sent a turn, and
\* not while the open turn is being stopped, the driver writes bus-send naming the last turn sent; otherwise it answers
\* the tool locally. A call from a harness the driver has replaced (a --resume id lost) or after the end is answered
\* locally too, and changes nothing: the code records no step for it.
BusSent ==
    /\ phase = "ready"
    /\ bus
    /\ last # 0
    /\ ~stopping
    /\ wrote' = <<W("bus-send", last)>>
    /\ UNCHANGED <<driver, ghost>>

BusRefused ==
    /\ phase # "ended"
    /\ (phase # "ready" \/ ~bus \/ last = 0 \/ stopping)
    /\ wrote' = <<>>
    /\ UNCHANGED <<driver, ghost>>

Bus == BusSent \/ BusRefused

AssistantError(code) ==
    /\ Running
    /\ failure' = code
    /\ wrote' = <<>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, intFor, pending, carry, inUse, last,
                   secretVars, ghost, wakeVars>>

\* The query's result: "ok", "error", or "lost" (an error saying Claude does not know the session). While an ask is
\* open in the driver, the query waits on the tool call and emits no result until the ask settles (by its secret line
\* or a stop).
\* window is the latest rejected subscription window observed by the time the SDK result arrives.
ResultError(window) ==
    IF failure = "model-limit" THEN "error-model-limit"
    ELSE IF window # None /\ failure \in {None, "rate-limit", "usage-limit"}
         THEN CASE window = "model-limit" -> "error-model-limit"
                [] window = "usage-limit" -> "error-usage-limit"
                [] OTHER -> "error-rate-limit"
    ELSE IF failure = "usage-limit" THEN "error-usage-limit"
    ELSE IF failure = "rate-limit" THEN "error-rate-limit"
    \* A login Claude could not check for want of a network (driver.ts failure, reach.ts): no lost login, and no
    \* rejected window turns it into a limit.
    ELSE IF failure = "unreachable" THEN "error-unreachable" ELSE "error-harness"

ResultWindowWith(kind, window, refuse, lost, clear) ==
    /\ Running
    /\ asking = 0
    /\ (own # "first" \/ stopping)
    /\ IF stopping THEN FinishWith("stopped", CloseText, kind, clear)
       ELSE IF kind = "ok" /\ failure = None THEN FinishWith("ok", CloseText, kind, clear)
       ELSE IF failure = "no-credential" THEN refuse
       ELSE IF failure = None /\ kind = "lost" /\ resume = "given" THEN lost
       ELSE FinishWith("error", CloseText \o <<W(ResultError(window), open)>>, kind, clear)

ResultWindow(kind, window, refuse, lost) == ResultWindowWith(kind, window, refuse, lost, TRUE)

\* The end of the harness's own turn inside a send that crossed the wake: the send's own prompt is next, behind every
\* operation before it, as any turn's.
OwnEnd ==
    /\ Running
    /\ asking = 0
    /\ own = "first"
    /\ ~stopping
    /\ stage' = "waiting"
    /\ own' = "none"
    /\ textOpen' = FALSE
    /\ failure' = None
    /\ wrote' = CloseText
    /\ UNCHANGED <<phase, resume, open, stopping, intFor, pending, carry, inUse, last, secretVars, woke, ghost>>

\* The harness begins a turn of its own, after a turn (whose agents it reports), with no Nexus turn open and no
\* interrupt waiting (one still waiting may yet end what the harness writes): the driver writes one wake and holds the
\* turn for the next send.
Wake ==
    /\ phase = "ready"
    /\ open = 0
    /\ last # 0
    /\ intFor = 0
    /\ ~woke
    /\ woke' = TRUE
    /\ wrote' = <<W("wake", 0)>>
    /\ UNCHANGED <<phase, resume, open, stage, stopping, textOpen, failure, intFor, pending, carry, inUse, last,
                   secretVars, own, ghost>>

ResultWith(kind, refuse, lost) == \E window \in Windows : ResultWindow(kind, window, refuse, lost)

Result(kind) == ResultWith(kind, Refuse, NotFound)

ResultKinds == {"ok", "error", "lost"}

\* After the end, the driver does nothing more.
Ended == phase = "ended" /\ UNCHANGED vars

-----------------------------------------------------------------------------

\* Every step but a stop or a secret answer leaves `act` saying only that it was neither.
S(A) == A /\ act' = [a |-> "step", n |-> 0] /\ UNCHANGED bus

\* The server's features line: outside S, as it is the one step that changes bus.
ServerStep == \E s, b \in BOOLEAN : ServerLine(s, b)

\* A witness passes its broken stop, apply, result, refusal, lost session, ask, secret or bus send in place of the real
\* one.
NextBusWith(StopOp(_), ApplyOp, ResultOp(_), RefuseOp, NotFoundOp, AskOp, SecretOp(_), BusOp) ==
    \/ ServerStep
    \/ S(BusOp)
    \/ \E n \in Turns : S(Send(n))
    \/ \E n \in Turns, w \in BOOLEAN : S(SendOwn(n, w))
    \/ S(Wake)
    \/ S(OwnEnd)
    \/ \E n \in Turns : StopOp(n)
    \/ \E c \in Changes : S(Settings(c))
    \/ \E a \in Asks : SecretOp(a)
    \/ S(EndInput)
    \/ S(CheckPass)
    \/ S(ApplyOp)
    \/ S(Push)
    \/ S(Take)
    \/ S(Answer)
    \/ S(Delta)
    \/ S(BlockEnd)
    \/ S(BlockText)
    \/ S(Tool)
    \/ S(AskOp)
    \/ \E code \in Failures \ {None} : S(AssistantError(code))
    \/ \E k \in ResultKinds : S(ResultOp(k))
    \/ S(RefuseOp)
    \/ S(Fail)
    \/ S(NotFoundOp)
    \/ Ended

NextSecretsWith(StopOp(_), ApplyOp, ResultOp(_), RefuseOp, NotFoundOp, AskOp, SecretOp(_)) ==
    NextBusWith(StopOp, ApplyOp, ResultOp, RefuseOp, NotFoundOp, AskOp, SecretOp, Bus)

NextWith(StopOp(_), ApplyOp, ResultOp(_), RefuseOp, NotFoundOp) ==
    NextSecretsWith(StopOp, ApplyOp, ResultOp, RefuseOp, NotFoundOp, Ask, Secret)

\* In the fair exploration, allow a relaunch once per answer. Arbitrarily many replacements
\* before any prompt is taken can prevent progress. Finite real traces have no such restriction.
Next == NextWith(Stop, Apply, Result, Refuse, NotFound) \/ (answered /\ S(Relaunch))

\* The driver's own steps, the harness's answers, and the server's bounded reply to an open secret ask (Secrets.tla
\* EveryRequestEnds: answered at once or by its deadline) are taken up; otherwise the server need do nothing. The
\* credential check answers (but a refusal or failure later is never forced). (TLC takes no operator arguments in a
\* temporal formula, so a liveness witness writes its own.)
Spec ==
    /\ Init /\ [][Next]_vars
    /\ WF_vars(S(phase = "checking" /\ (CheckPass \/ Refuse \/ Fail \/ NotFound)))
    /\ WF_vars(S(Apply)) /\ WF_vars(S(Push)) /\ WF_vars(S(Take)) /\ WF_vars(S(Answer))
    /\ WF_vars(\E a \in Asks : asking = a /\ Secret(a))
    /\ WF_vars(\E k \in ResultKinds : S(Result(k)))
    /\ WF_vars(S(OwnEnd))

\* Without the fairness: what a finite code trace is checked against.
SafeSpec == Init /\ [][Next \/ S(Relaunch)]_vars

-----------------------------------------------------------------------------
\* Properties

\* After this process has answered, a subsequent missing-session error may never replay a prompt.
AnsweredResume == answered => resume = None

\* Every send gets exactly one done: none while its turn is open (the driver may exit then, and the server cuts it),
\* one once it has closed.
OneDone == \A n \in Turns : dones[n] = IF n \in sent /\ n # open THEN 1 ELSE 0

\* An interrupt lands on the turn it was sent for: while it has not answered, no later turn's prompt is in the query.
StopNeverLater == intFor # 0 /\ stage \in {"pushed", "taken"} => open = intFor

\* An ask is open in the driver only while a turn runs without stopping, on a server that offered secrets.
AskOnlyRunning == asking # 0 => Running /\ ~stopping /\ secrets

\* What one step writes keeps the wire's text blocks (protocol rule 5): a text-end only for an open block, and no tool
\* or done while one is open.
RECURSIVE BlocksKept(_, _)
BlocksKept(o, s) ==
    IF s = <<>> THEN TRUE
    ELSE LET h == Head(s) IN
         CASE h.k = "text"                                -> BlocksKept(TRUE, Tail(s))
           [] h.k = "text-end"                            -> o /\ BlocksKept(FALSE, Tail(s))
           [] h.k \in {"tool", "done-ok", "done-stopped", "done-error"} -> ~o /\ BlocksKept(o, Tail(s))
           [] OTHER                                       -> BlocksKept(o, Tail(s))

NoDoneInBlock == [][BlocksKept(textOpen, wrote')]_vars

HasAsk(s) == \E i \in 1..Len(s) : s[i].k = "ask-secret"

\* An ask-secret is written only while a turn runs without stopping, after a server line naming secrets, with no other
\* ask open, and with the next ask number; secrets is enabled only before the first send.
AskGate ==
    [][/\ HasAsk(wrote') => secrets /\ Running /\ ~stopping /\ asking = 0 /\ asks' = asks + 1 /\ asking' = asks'
       /\ ~secrets /\ secrets' => last = 0 /\ open = 0]_vars

HasBus(s) == \E i \in 1..Len(s) : s[i].k = "bus-send"

\* A bus-send is written alone, only by a driver past its credential check, on a server that echoed native-bus, never
\* while the open turn is being stopped, and names the last turn the server sent (open, or done with the harness still
\* at work); bus is enabled only before the first send. With no Nexus turn open is allowed: WDrvBusOnlyInTurn shows
\* the spec takes such a send.
BusGate ==
    [][/\ HasBus(wrote') => phase = "ready" /\ bus /\ ~stopping /\ last \in sent /\ wrote' = <<W("bus-send", last)>>
       /\ ~bus /\ bus' => last = 0 /\ open = 0]_vars

HasWake(s) == \E i \in 1..Len(s) : s[i].k = "wake"

\* A wake is written alone, only by a driver past its credential check, after a turn, with no turn open, no interrupt
\* waiting, and none written since the last send: each batch of results opens at most one turn, and none while a turn
\* is open.
WakeGate ==
    [][HasWake(wrote') => /\ phase = "ready" /\ last # 0 /\ open = 0 /\ intFor = 0 /\ ~woke
                          /\ wrote' = <<W("wake", 0)>>]_vars

\* Only the open ask's own secret answer settles it; an answer for any other ask (its turn stopped) changes nothing.
SecretMatchesAsk ==
    [][/\ act'.a = "secret" /\ act'.n # asking => UNCHANGED driver /\ wrote' = <<>>
       /\ act'.a = "secret" /\ act'.n = asking => asking' = 0 /\ wrote' = <<>>]_vars

\* Settings never change a turn whose prompt is in the query.
SettingsNeverChangeOpen == [][open # 0 /\ open' = open /\ stage \in {"pushed", "taken"} => inUse' = inUse]_vars

\* A turn runs with every setting received before its send, and none after: a stop before it began carries them on.
SettingsFromNextSend == [][stage' = "pushed" /\ stage # "pushed" => inUse' = turnWant]_vars

\* A stop for the open turn ends what runs: the turn's done, or an interrupt of it.
StopEndsWhatRuns ==
    [][act'.a = "stop" /\ act'.n = open /\ open # 0 /\ ~stopping /\ phase # "ended" =>
         dones'[open] = dones[open] + 1 \/ (stopping' /\ intFor' = open)]_vars

\* A stop that finds nothing of its turn running changes nothing, and nothing but a stop for the open turn marks it
\* stopping: no stop is kept for a later turn.
NoLatchedStop ==
    [][/\ act'.a = "stop" /\ (act'.n # open \/ stopping) => UNCHANGED driver /\ wrote' = <<>>
       /\ ~stopping /\ stopping' => act'.a = "stop" /\ act'.n = open]_vars

\* Every turn sent ends with its done, unless the driver exits first.
EveryTurnEnds == \A n \in Turns : open = n ~> (open # n \/ phase = "ended")

\* An interrupt is answered or dropped with its harness, so the next turn is never held for good (unless the driver
\* exits, which ends everything).
InterruptsAnswered == intFor # 0 ~> (intFor = 0 \/ phase = "ended")

=============================================================================
