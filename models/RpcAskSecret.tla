---------------------------- MODULE RpcAskSecret ----------------------------
(***************************************************************************)
(* The rpc driver's nexus_ask_secret (drivers/rpc/nexus_rpc/secret_tool.py *)
(* Asker; docs/secrets.md, docs/driver-protocol.md ask-secret and secret). *)
(* The AI of any rpc harness (Codex, Grok, Muse, Antigravity) asks the     *)
(* person for a secret through the driver, as the Claude driver's AI does  *)
(* (models/ClaudeDriver.tla): the driver writes one ask-secret line and    *)
(* waits for the server's one secret line with the same ask number.        *)
(*                                                                         *)
(* State:                                                                  *)
(*   secrets   the server's features line named "secrets"                  *)
(*   turn      a turn is open and not stopping (Turn.run, the stop line)   *)
(*   asks      the last ask number this driver minted                      *)
(*   asking    the ask open now, 0 for none                                *)
(*   written   the ask numbers written as ask-secret lines (history)       *)
(*   held      the asks the server has and has not answered yet            *)
(*   got       <<answer's ask, ask it resolved>> pairs (history)           *)
(*   dropped   the asks resolved "refused: cancelled" at a turn's end      *)
(*                                                                         *)
(* A tool call that is refused (malformed, cancelled, no-client, busy)     *)
(* writes nothing and changes nothing: it is no step here.                 *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS MaxAsk, MaxTurns

VARIABLES secrets, turn, turns, asks, asking, written, held, got, dropped

vars == <<secrets, turn, turns, asks, asking, written, held, got, dropped>>

TypeOK ==
    /\ secrets \in BOOLEAN
    /\ turn \in BOOLEAN
    /\ turns \in 0..MaxTurns
    /\ asks \in 0..MaxAsk
    /\ asking \in 0..asks
    /\ written \subseteq 1..MaxAsk
    /\ held \subseteq written
    /\ got \subseteq (1..MaxAsk) \X (1..MaxAsk)
    /\ dropped \subseteq 1..MaxAsk

Init ==
    /\ secrets = FALSE
    /\ turn = FALSE
    /\ turns = 0
    /\ asks = 0
    /\ asking = 0
    /\ written = {}
    /\ held = {}
    /\ got = {}
    /\ dropped = {}

\* The server's features line (serve, kind "server"): "secrets" when the server takes ask-secret.
Features ==
    /\ ~secrets
    /\ secrets' = TRUE
    /\ UNCHANGED <<turn, turns, asks, asking, written, held, got, dropped>>

\* A send opens a turn (Turn.run: asker.opened).
Open ==
    /\ ~turn
    /\ turns < MaxTurns
    /\ turn' = TRUE
    /\ turns' = turns + 1
    /\ UNCHANGED <<secrets, asks, asking, written, held, got, dropped>>

\* The turn ends, or the person's stop arrives (asker.closed): the open ask resolves "refused: cancelled".
CloseWith(drop) ==
    /\ turn
    /\ turn' = FALSE
    /\ IF drop /\ asking # 0
          THEN /\ dropped' = dropped \cup {asking}
               /\ asking' = 0
          ELSE UNCHANGED <<dropped, asking>>
    /\ UNCHANGED <<secrets, turns, asks, written, held, got>>

Close == CloseWith(TRUE)

\* The AI's call (Asker.ask): written only in an open turn, with the feature, with no ask open; the number is new.
AskWith(needFeature) ==
    /\ turn
    /\ secrets \/ ~needFeature
    /\ asking = 0
    /\ asks < MaxAsk
    /\ asks' = asks + 1
    /\ asking' = asks + 1
    /\ written' = written \cup {asks + 1}
    /\ held' = held \cup {asks + 1}
    /\ UNCHANGED <<secrets, turn, turns, got, dropped>>

Ask == AskWith(TRUE)

\* The server's secret line for an ask it holds, at any time, the turn ended or not (Asker.answer). It resolves the
\* open ask only when the numbers match; a late answer, for an ask dropped at a turn's end, resolves nothing.
AnswerWith(own, n) ==
    /\ n \in held
    /\ held' = held \ {n}
    /\ IF asking # 0 /\ (asking = n \/ ~own)
          THEN /\ got' = got \cup {<<n, asking>>}
               /\ asking' = 0
          ELSE UNCHANGED <<got, asking>>
    /\ UNCHANGED <<secrets, turn, turns, asks, written, dropped>>

Answer(n) == AnswerWith(TRUE, n)

Next ==
    \/ Features
    \/ Open
    \/ Close
    \/ Ask
    \/ \E n \in 1..MaxAsk : Answer(n)

Spec == Init /\ [][Next]_vars

\* Never an ask-secret before the server said it takes them.
AskOnlyWithFeature == written # {} => secrets

\* Each number is minted once, in order: the written asks are exactly 1..asks.
MintedOnce == written = 1..asks

\* At most one ask open, and only inside an open turn.
OpenInTurn == asking # 0 => turn

\* An answer resolves only its own ask.
AnswerOwnAsk == \A p \in got : p[1] = p[2]

\* An ask resolves once: by its answer or by its turn's end, never both.
ResolvedOnce == /\ {p[2] : p \in got} \cap dropped = {}
                /\ asking \notin ({p[2] : p \in got} \cup dropped)

\* Reversed witnesses (models/witnesses/WAsk*.tla).
\* A driver that asks without the server's feature.
NoFeatureNext ==
    \/ Features \/ Open \/ Close \/ AskWith(FALSE) \/ \E n \in 1..MaxAsk : Answer(n)
NoFeatureSpec == Init /\ [][NoFeatureNext]_vars

\* A driver that resolves its open ask with whatever answer comes, a late one for a dropped ask among them.
AnyAnswerNext ==
    \/ Features \/ Open \/ Close \/ Ask \/ \E n \in 1..MaxAsk : AnswerWith(FALSE, n)
AnyAnswerSpec == Init /\ [][AnyAnswerNext]_vars

\* A driver that keeps the open ask past its turn's end.
KeptAtEndNext ==
    \/ Features \/ Open \/ CloseWith(FALSE) \/ Ask \/ \E n \in 1..MaxAsk : Answer(n)
KeptAtEndSpec == Init /\ [][KeptAtEndNext]_vars
=============================================================================
