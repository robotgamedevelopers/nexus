----------------------------- MODULE OutsideBus -----------------------------
(***************************************************************************)
(* The outside message bus in the engine (app/engine/outside_bus.h,       *)
(* roadmap row 6.1 t-sp-bridge): what joins the bridge (BusBridge.tla),   *)
(* the hooks (BusHooks.tla) and the roster (BusGrants.tla), each checked  *)
(* by its own model, and what is decided only where they meet.            *)
(*                                                                         *)
(* One inbox. The outside bus holds messages 1, 2, ... and its hook       *)
(* offers the first not acknowledged (head). A message is an AI's, one of *)
(* the sprint's, a nag of the sprint's, or from a sender that is no AI    *)
(* (Kind). An AI's and a stranger's wait for a roster read by a query     *)
(* started after they first came (dReq, as BusGrants); then:              *)
(*   a stranger's is kept in a file and acknowledged, never applied;      *)
(*   one applied before is acknowledged (its acknowledgement was lost);   *)
(*   the AI is off duty or stopped (away): withheld, never applied;       *)
(*   else it is applied and acknowledged, or the store fails and it is    *)
(*   withheld. A withheld message ends its hook, and comes again.         *)
(* A roster query that fails takes the inbox's address away: its hook is  *)
(* asked to go (ending), and what it holds is withheld. Tick is the       *)
(* engine's bus tick a while later: a hook that is due starts, a query    *)
(* that is due starts. Release is the server's end: nothing starts after, *)
(* and over, the code's released(), says that every program has ended.    *)
(*                                                                         *)
(* Mode "ok" is the code. The reversed witnesses, each refused:           *)
(*   away      applied though the AI is off duty or stopped               *)
(*   unasked   applied before any roster said who its sender is           *)
(*   released  a delivery of a hook asked to go is applied                *)
(*   forget    over while a hook still runs                               *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxMsg, MaxQueries, Mode

ASSUME Mode \in {"ok", "away", "unasked", "released", "forget"}

VARIABLES hook,      \* its process: "none", "run", "ending" (asked to go)
          refused,   \* the running hook was told no: it ends, and gives nothing more
          wire,      \* the message its helper holds, waiting for the answer (0: none)
          head,      \* the first message the outside bus still holds
          away,      \* the AI is off duty or stopped by the person
          addr,      \* the roster gives the inbox an address
          started, done, fl,  \* queries started, the last that answered whole, one runs
          dId, dReq,          \* the delivery the roster was asked about, and the query it waits for
          applied, kept,      \* messages the bus took, and strangers' kept in files
          last,      \* the last answer: "none", "take", "keep", "withhold"
          at,        \* the moment the last message was applied: "ok", or what was wrong with it
          send,      \* a send runs
          release, over

vars == <<hook, refused, wire, head, away, addr, started, done, fl, dId, dReq, applied, kept, last, at, send, release,
          over>>

Kind(m) == CASE m % 5 = 0 -> "nag" [] m % 5 = 1 -> "ai" [] m % 5 = 2 -> "stranger" [] m % 5 = 3 -> "sprint"
             [] OTHER -> "ai"

TypeOK ==
    /\ hook \in {"none", "run", "ending"} /\ refused \in BOOLEAN
    /\ head \in 1..(MaxMsg + 1) /\ wire \in {0, head}
    /\ away \in BOOLEAN /\ addr \in BOOLEAN
    /\ started \in 0..MaxQueries /\ done \in 0..started /\ fl \in BOOLEAN
    /\ dId \in 0..MaxMsg /\ dReq \in 0..(MaxQueries + 1)
    /\ applied \subseteq 1..MaxMsg /\ kept \subseteq 1..MaxMsg
    /\ last \in {"none", "take", "keep", "withhold"}
    /\ at \in {"ok", "away", "unasked", "released"}
    /\ send \in BOOLEAN /\ release \in BOOLEAN /\ over \in BOOLEAN

Init ==
    /\ hook = "none" /\ refused = FALSE /\ wire = 0 /\ head = 1 /\ away = FALSE /\ addr = FALSE
    /\ started = 0 /\ done = 0 /\ fl = FALSE /\ dId = 0 /\ dReq = 0
    /\ applied = {} /\ kept = {} /\ last = "none" /\ at = "ok" /\ send = FALSE /\ release = FALSE /\ over = FALSE

Take(word) ==
    /\ last' = word
    /\ head' \in {head, head + 1}  \* its acknowledgement may be lost: the outside bus gives it again
    /\ UNCHANGED refused

Withhold == last' = "withhold" /\ refused' = TRUE /\ UNCHANGED head

Moment(asked) ==
    IF release \/ hook # "run" THEN "released"
    ELSE IF away THEN "away" ELSE IF ~asked THEN "unasked" ELSE "ok"

\* The message in the helper's hands, its sender known (or not asked for), is answered.
Judge(asked) ==
    LET k == IF Mode = "unasked" /\ Kind(head) = "stranger" THEN "ai" ELSE Kind(head) IN
    \/ /\ k = "nag" /\ Take("take") /\ UNCHANGED <<applied, kept, at>>
    \/ /\ k = "stranger" /\ Take("keep") /\ kept' = kept \cup {head} /\ UNCHANGED <<applied, at>>
    \/ /\ k \in {"ai", "sprint"} /\ head \in applied /\ Take("take") /\ UNCHANGED <<applied, kept, at>>
    \/ /\ k \in {"ai", "sprint"} /\ head \notin applied /\ away /\ Mode # "away" /\ Withhold
       /\ UNCHANGED <<applied, kept, at>>
    \/ /\ k \in {"ai", "sprint"} /\ head \notin applied /\ (~away \/ Mode = "away")
       /\ \/ Take("take") /\ applied' = applied \cup {head} /\ at' = Moment(asked) /\ UNCHANGED kept
          \/ Withhold /\ UNCHANGED <<applied, kept, at>>   \* the store did not take it

\* What needs no roster: the sprint's, and a stranger's that was kept once.
AtOnce == Kind(head) \in {"nag", "sprint"} \/ head \in kept \/ Mode = "unasked"

Offer ==
    /\ hook = "run" \/ (hook = "ending" /\ Mode = "released")
    /\ ~refused /\ wire = 0 /\ head <= MaxMsg
    /\ IF AtOnce
       THEN Judge(Kind(head) \in {"nag", "sprint"} \/ head \in kept) /\ UNCHANGED <<wire, started, fl, dId, dReq>>
       ELSE /\ hook = "run"
            /\ dId' = head
            /\ dReq' = IF dId = head THEN dReq ELSE started + 1
            /\ IF done >= dReq'
               THEN Judge(TRUE) /\ UNCHANGED <<wire, started, fl>>
               ELSE /\ wire' = head
                    /\ IF ~fl /\ dReq' > started
                       THEN started < MaxQueries /\ started' = started + 1 /\ fl' = TRUE
                       ELSE UNCHANGED <<started, fl>>
                    /\ UNCHANGED <<refused, head, applied, kept, last, at>>
    /\ UNCHANGED <<hook, away, addr, done, send, release>>

\* The hook asked to go or ended is offered nothing; what one asked to go still sends in is withheld, unapplied.
OfferLate ==
    /\ hook = "ending" /\ ~refused /\ wire = 0 /\ head <= MaxMsg /\ Mode # "released"
    /\ last' = "withhold"
    /\ UNCHANGED <<hook, refused, wire, head, away, addr, started, done, fl, dId, dReq, applied, kept, at, send,
                   release>>

QueryAnswers ==
    /\ fl
    /\ IF release
       THEN /\ fl' = FALSE /\ done' = started /\ addr' = TRUE
            /\ UNCHANGED <<refused, wire, head, started, applied, kept, last, at>>
       ELSE /\ addr' = TRUE /\ done' = started
            /\ IF dReq > started
               THEN /\ started < MaxQueries /\ started' = started + 1 /\ fl' = TRUE  \* the one a delivery waits for
                    /\ UNCHANGED <<refused, wire, head, applied, kept, last, at>>
               ELSE /\ fl' = FALSE /\ UNCHANGED started
                    /\ IF wire = 0
                       THEN UNCHANGED <<refused, wire, head, applied, kept, last, at>>
                       ELSE wire' = 0 /\ Judge(TRUE)
    /\ UNCHANGED <<hook, away, dId, dReq, send, release>>

QueryFails ==
    /\ fl
    /\ fl' = FALSE
    /\ addr' = FALSE
    /\ IF release
       THEN UNCHANGED <<hook, wire, last>>
       ELSE /\ hook' = IF hook = "run" THEN "ending" ELSE hook
            /\ wire' = 0
            /\ last' = IF wire = 0 THEN last ELSE "withhold"
    /\ UNCHANGED <<refused, head, away, started, done, dId, dReq, applied, kept, at, send, release>>

Tick ==
    /\ ~release
    /\ ~fl => started < MaxQueries
    /\ hook' = IF hook = "none" /\ addr THEN "run" ELSE hook
    /\ started' = IF fl THEN started ELSE started + 1
    /\ fl' = TRUE
    /\ UNCHANGED <<refused, wire, head, away, addr, done, dId, dReq, applied, kept, last, at, send, release>>

HookEnds ==
    /\ hook # "none"
    /\ hook' = "none" /\ refused' = FALSE /\ wire' = 0
    /\ UNCHANGED <<head, away, addr, started, done, fl, dId, dReq, applied, kept, last, at, send, release>>

Goes ==
    /\ away' = ~away
    /\ UNCHANGED <<hook, refused, wire, head, addr, started, done, fl, dId, dReq, applied, kept, last, at, send,
                   release>>

SendStarts ==
    /\ ~send /\ addr /\ ~release
    /\ send' = TRUE
    /\ UNCHANGED <<hook, refused, wire, head, away, addr, started, done, fl, dId, dReq, applied, kept, last, at,
                   release>>

SendEnds ==
    /\ send
    /\ send' = FALSE
    /\ UNCHANGED <<hook, refused, wire, head, away, addr, started, done, fl, dId, dReq, applied, kept, last, at,
                   release>>

Release ==
    /\ ~release
    /\ release' = TRUE
    /\ hook' = IF hook = "run" THEN "ending" ELSE hook
    /\ IF Mode = "released"
       THEN UNCHANGED <<wire, last>>
       ELSE wire' = 0 /\ last' = IF wire = 0 THEN last ELSE "withhold"
    /\ UNCHANGED <<refused, head, away, addr, started, done, fl, dId, dReq, applied, kept, at, send>>

Step == Offer \/ OfferLate \/ QueryAnswers \/ QueryFails \/ Tick \/ HookEnds \/ Goes \/ SendStarts \/ SendEnds
        \/ Release

Next == Step /\ over' = (release' /\ ((hook' = "none" /\ ~send') \/ Mode = "forget"))

Spec == Init /\ [][Next]_vars

\* Only an AI's message, or the sprint's, is applied.
OnlyAIs == \A m \in applied : Kind(m) \in {"ai", "sprint"}
\* None is applied to an AI that is away, for a sender no roster was asked about, or by a hook asked to go.
Proper == at = "ok"
\* What the outside bus dropped is in the bus, in a file, or was a nag.
NothingLost == \A m \in 1..(head - 1) : m \in applied \/ m \in kept \/ Kind(m) = "nag"
\* The server ends only once its programs have.
OverMeansEnded == over => hook = "none" /\ ~send
\* What a helper holds is held for a hook that serves.
HeldByServing == Mode = "ok" => (wire # 0 => hook = "run" /\ addr /\ ~release)
=============================================================================
