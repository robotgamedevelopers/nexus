----------------------------- MODULE OutsideBus -----------------------------
(***************************************************************************)
(* The outside message bus in the engine (app/engine/outside_bus.h,       *)
(* roadmap row 6.1 t-sp-bridge): what joins the bridge (BusBridge.tla),   *)
(* the hooks (BusHooks.tla) and the roster (BusGrants.tla), each checked  *)
(* by its own model, and what is decided only where they meet.            *)
(*                                                                         *)
(* One inbox. The outside bus holds messages 1, 2, ... and its hook       *)
(* offers the first not acknowledged (head). A message is an AI's, one of *)
(* the sprint's, a nag of the sprint's, from a sender that is no AI, an   *)
(* AI's the bus refuses for good (bad: a secret in it), or an AI's whose  *)
(* text goes in a file (long) (Kind). All but the sprint's wait for a     *)
(* roster read by a query started after they first came (dReq, as         *)
(* BusGrants); then:                                                       *)
(*   a stranger's is kept in a file, and only then acknowledged;          *)
(*   one the bus has is acknowledged (its acknowledgement was lost);      *)
(*   the AI cannot take it now (away: off duty, stopped, signed out, out  *)
(*   of credits, or one from outside waits for it): withheld;             *)
(*   a long one is put in a file, and then given if the AI still can;     *)
(*   one given is applied and acknowledged, or the store fails and it is  *)
(*   withheld; or it is bad: kept, its recipient told, and only then      *)
(*   acknowledged.                                                         *)
(* A step that fails withholds. A withheld message ends its hook, and     *)
(* comes again.                                                            *)
(* A roster query that fails takes the inbox's address away: its hook is  *)
(* asked to go (ending), and what it holds is withheld. Tick is the       *)
(* engine's bus tick a while later: a hook that is due starts, a query    *)
(* that is due starts. Release is the server's end: nothing starts after. *)
(*                                                                         *)
(* Mode "ok" is the code. The reversed witnesses, each refused:           *)
(*   away       applied though the AI cannot take it now                  *)
(*   unasked    applied before any roster said who its sender is          *)
(*   released   a delivery of a hook asked to go is applied               *)
(*   ackunkept  acknowledged though its file could not be written         *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxMsg, MaxQueries, Mode

ASSUME Mode \in {"ok", "away", "unasked", "released", "ackunkept"}

VARIABLES hook,      \* its process: "none", "run", "ending" (asked to go)
          refused,   \* the running hook was told no: it ends, and gives nothing more
          wire,      \* the message its helper holds, waiting for the answer (0: none)
          head,      \* the first message the outside bus still holds
          step,      \* what that message waits for: "none", "sender", "kept", "refused", "placed"
          away,      \* the AI cannot take mail from outside now
          addr,      \* the roster gives the inbox an address
          started, done, fl,  \* queries started, the last that answered whole, one runs
          dId, dReq,          \* the delivery the roster was asked about, and the query it waits for
          applied, kept,      \* messages the bus took, and strangers' kept in files
          filed, told,        \* bad ones kept in files, and those their recipient was told of
          last,      \* the last answer: "none", "take", "keep", "withhold"
          at,        \* the moment the last message was applied: "ok", or what was wrong with it
          release

vars == <<hook, refused, wire, step, head, away, addr, started, done, fl, dId, dReq, applied, kept, filed, told, last,
          at, release>>
msgs == <<applied, kept, filed, told, at>>

Kind(m) == CASE m % 7 = 2 -> "sprint" [] m % 7 = 3 -> "stranger" [] m % 7 = 4 -> "bad" [] m % 7 = 5 -> "long"
             [] m % 7 = 6 -> "nag" [] OTHER -> "ai"

TypeOK ==
    /\ hook \in {"none", "run", "ending"} /\ refused \in BOOLEAN
    /\ head \in 1..(MaxMsg + 1) /\ wire \in {0, head}
    /\ step \in {"none", "sender", "kept", "refused", "placed"} /\ (step = "none") = (wire = 0)
    /\ away \in BOOLEAN /\ addr \in BOOLEAN
    /\ started \in 0..MaxQueries /\ done \in 0..started /\ fl \in BOOLEAN
    /\ dId \in 0..MaxMsg /\ dReq \in 0..(MaxQueries + 1)
    /\ applied \subseteq 1..MaxMsg /\ kept \subseteq 1..MaxMsg /\ filed \subseteq 1..MaxMsg /\ told \subseteq 1..MaxMsg
    /\ last \in {"none", "take", "withhold"}
    /\ at \in {"ok", "away", "unasked", "released"}
    /\ release \in BOOLEAN

Init ==
    /\ hook = "none" /\ refused = FALSE /\ wire = 0 /\ step = "none" /\ head = 1 /\ away = FALSE /\ addr = FALSE
    /\ started = 0 /\ done = 0 /\ fl = FALSE /\ dId = 0 /\ dReq = 0
    /\ applied = {} /\ kept = {} /\ filed = {} /\ told = {} /\ last = "none" /\ at = "ok" /\ release = FALSE

\* The helper is answered, and what it held is no longer held.
Take ==
    /\ last' = "take" /\ wire' = 0 /\ step' = "none"
    /\ head' \in {head, head + 1}  \* its acknowledgement may be lost: the outside bus gives it again
    /\ UNCHANGED refused
Withhold == last' = "withhold" /\ wire' = 0 /\ step' = "none" /\ refused' = TRUE /\ UNCHANGED head
\* Not yet: a file is written first, on the worker.
Asks(for) == step' = for /\ wire' = head /\ UNCHANGED <<last, head, refused>>

Moment(asked) ==
    IF release \/ hook # "run" THEN "released"
    ELSE IF away THEN "away" ELSE IF ~asked THEN "unasked" ELSE "ok"

\* The bus is given the message.
Give(asked) ==
    IF Kind(head) = "bad" THEN Asks("refused") /\ UNCHANGED msgs
    ELSE \/ Take /\ applied' = applied \cup {head} /\ at' = Moment(asked) /\ UNCHANGED <<kept, filed, told>>
         \/ Withhold /\ UNCHANGED msgs   \* the store did not take it

\* The message in the helper's hands, its sender known (or not asked for).
Judge(asked) ==
    LET k == IF Mode = "unasked" /\ Kind(head) = "stranger" THEN "ai" ELSE Kind(head) IN
    CASE k = "nag" -> Take /\ UNCHANGED msgs
      [] k = "stranger" -> (IF head \in kept THEN Take ELSE Asks("kept")) /\ UNCHANGED msgs
      [] OTHER -> IF head \in applied \cup told THEN Take /\ UNCHANGED msgs
                  ELSE IF away /\ Mode # "away" THEN Withhold /\ UNCHANGED msgs
                  ELSE IF k = "long" THEN Asks("placed") /\ UNCHANGED msgs
                  ELSE Give(asked)

\* What needs no roster: the sprint's, and a stranger's that was kept once.
AtOnce == Kind(head) \in {"nag", "sprint"} \/ head \in kept \/ Mode = "unasked"

Offer ==
    /\ hook = "run" \/ (hook = "ending" /\ Mode = "released")
    /\ ~refused /\ wire = 0 /\ head <= MaxMsg
    /\ IF AtOnce
       THEN Judge(Kind(head) \in {"nag", "sprint"} \/ head \in kept) /\ UNCHANGED <<started, fl, dId, dReq>>
       ELSE /\ hook = "run"
            /\ dId' = head
            /\ dReq' = IF dId = head THEN dReq ELSE started + 1
            /\ IF done >= dReq'
               THEN Judge(TRUE) /\ UNCHANGED <<started, fl>>
               ELSE /\ Asks("sender") /\ UNCHANGED msgs
                    /\ IF ~fl /\ dReq' > started
                       THEN started < MaxQueries /\ started' = started + 1 /\ fl' = TRUE
                       ELSE UNCHANGED <<started, fl>>
    /\ UNCHANGED <<hook, away, addr, done, release>>

\* What a hook asked to go still sends in is withheld, unapplied.
OfferLate ==
    /\ hook = "ending" /\ ~refused /\ wire = 0 /\ head <= MaxMsg /\ Mode # "released"
    /\ last' = "withhold"
    /\ UNCHANGED <<hook, refused, wire, step, head, away, addr, started, done, fl, dId, dReq, release>>
    /\ UNCHANGED msgs

\* The worker's step ended.
StepEnds(ok) ==
    /\ step \in {"kept", "refused", "placed"}
    /\ CASE step = "kept" ->
              IF ok THEN Take /\ kept' = kept \cup {head} /\ UNCHANGED <<applied, filed, told, at>>
              ELSE (IF Mode = "ackunkept" THEN Take ELSE Withhold) /\ UNCHANGED msgs
         [] step = "refused" ->
              IF ok THEN /\ filed' = filed \cup {head}
                         /\ \/ Take /\ told' = told \cup {head}
                            \/ Withhold /\ UNCHANGED told     \* the store did not take the notice
                         /\ UNCHANGED <<applied, kept, at>>
              ELSE Withhold /\ UNCHANGED msgs
         [] OTHER ->
              IF ~ok \/ away THEN Withhold /\ UNCHANGED msgs ELSE Give(TRUE)
    /\ UNCHANGED <<hook, away, addr, started, done, fl, dId, dReq, release>>

Held == <<refused, wire, step, head, last>>

QueryAnswers ==
    /\ fl
    /\ addr' = TRUE /\ done' = started
    /\ IF release
       THEN fl' = FALSE /\ UNCHANGED started /\ UNCHANGED Held /\ UNCHANGED msgs
       ELSE IF dReq > started
       THEN /\ started < MaxQueries /\ started' = started + 1 /\ fl' = TRUE  \* the one a delivery waits for
            /\ UNCHANGED Held /\ UNCHANGED msgs
       ELSE /\ fl' = FALSE /\ UNCHANGED started
            /\ IF step = "sender" THEN Judge(TRUE) ELSE UNCHANGED Held /\ UNCHANGED msgs
    /\ UNCHANGED <<hook, away, dId, dReq, release>>

\* What the helper of a hook asked to go holds is withheld.
Drop == wire' = 0 /\ step' = "none" /\ last' = IF wire = 0 THEN last ELSE "withhold"

QueryFails ==
    /\ fl
    /\ fl' = FALSE
    /\ addr' = FALSE
    /\ IF release THEN UNCHANGED <<hook, wire, step, last>>
       ELSE hook' = (IF hook = "run" THEN "ending" ELSE hook) /\ Drop
    /\ UNCHANGED <<refused, head, away, started, done, dId, dReq, release>> /\ UNCHANGED msgs

Tick ==
    /\ ~release
    /\ ~fl => started < MaxQueries
    /\ hook' = IF hook = "none" /\ addr THEN "run" ELSE hook
    /\ started' = IF fl THEN started ELSE started + 1
    /\ fl' = TRUE
    /\ UNCHANGED <<away, addr, done, dId, dReq, release>> /\ UNCHANGED Held /\ UNCHANGED msgs

HookEnds ==
    /\ hook # "none"
    /\ hook' = "none" /\ refused' = FALSE /\ wire' = 0 /\ step' = "none"
    /\ UNCHANGED <<head, away, addr, started, done, fl, dId, dReq, last, release>> /\ UNCHANGED msgs

Goes ==
    /\ away' = ~away
    /\ UNCHANGED <<hook, addr, started, done, fl, dId, dReq, release>> /\ UNCHANGED Held /\ UNCHANGED msgs

Release ==
    /\ ~release
    /\ release' = TRUE
    /\ hook' = IF hook = "run" THEN "ending" ELSE hook
    /\ IF Mode = "released" THEN UNCHANGED <<wire, step, last>> ELSE Drop
    /\ UNCHANGED <<refused, head, away, addr, started, done, fl, dId, dReq>> /\ UNCHANGED msgs

Next == Offer \/ OfferLate \/ (\E ok \in BOOLEAN : StepEnds(ok)) \/ QueryAnswers \/ QueryFails \/ Tick \/ HookEnds
        \/ Goes \/ Release

Spec == Init /\ [][Next]_vars

\* Only an AI's message, or the sprint's, is applied.
OnlyAIs == \A m \in applied : Kind(m) \in {"ai", "sprint", "long"}
\* None is applied to an AI that cannot take it, for a sender no roster was asked about, or by a hook asked to go.
Proper == at = "ok"
\* What the outside bus dropped is in the bus, in a file, told to its recipient, or was a nag.
NothingLost == \A m \in 1..(head - 1) : m \in applied \cup kept \cup told \/ Kind(m) = "nag"
\* What a recipient is told was kept, was.
ToldIsFiled == told \subseteq filed
\* What a helper holds is held for a hook that serves.
HeldByServing == Mode = "ok" => (wire # 0 => hook = "run" /\ addr /\ ~release)
=============================================================================
