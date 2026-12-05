------------------------------ MODULE BusMail ------------------------------
(***************************************************************************)
(* Messages between AIs, as one recipient is given them (AIs living in     *)
(* Nexus, 2026-12-01: "messages between AIs are delivered in a way the    *)
(* receiver can trust and the sender can check").                          *)
(*                                                                         *)
(* Messages 1..Msgs are sent to one recipient, in that order: the order of *)
(* their sends at the hub. Each is, at any time, in exactly one place:     *)
(*   held       Nexus holds it (Hub::sendBus): the recipient's account is *)
(*              signed out, the person's prompts are queued ahead of it,  *)
(*              or older held mail waits ahead of it. Durable: its        *)
(*              transcript entry and its held receipt in the store.       *)
(*   waiting    given to the recipient's driver supervisor (state_.waiting)*)
(*              for its next turn.                                         *)
(*   delivered  written to the driver in a turn: the prompt of a turn, or  *)
(*              steered into the running one. Never written again.         *)
(* The state the sender can ask for by the message's id (Hub::busDelivery) *)
(* is `status`: "queued" (held or waiting) or "delivered", and beside it   *)
(* `wakeFailed`, the messages a failed start of the recipient's driver    *)
(* has met, which stay waiting and go on when it starts.                  *)
(*                                                                         *)
(* A turn that opens takes every message that waits, oldest first          *)
(* (Supervisor::batchBus); the bound on a turn's size (four of the hub's  *)
(* text limit) is not modelled: each message here fits. A message steered *)
(* into a running turn goes in only when nothing waits ahead of it         *)
(* (Supervisor::bus). The recipient's harness ends after each turn, as the *)
(* rpc driver's does (drivers/rpc reap); a harness that ends unclean, a    *)
(* crash or a kill, tells the AI at its next load that its tasks were     *)
(* stopped by a restart (agy's notice). The AI's startup text goes once    *)
(* to a conversation (drivers/rpc backends owe_instructions).              *)
(*                                                                         *)
(* Fault names the code before 2026-12-01, one bug each, for its reversed  *)
(* witness (models/witnesses/WBusMail*.cfg):                               *)
(*   "drop"       a native send to a signed-out or busy recipient refused, *)
(*                and gone (Emma): NoLoss                                  *)
(*   "busyError"  a send held for a busy recipient answered with an error  *)
(*                though it was kept (Emma): ReceiptTrue                   *)
(*   "overtake"   a message steered in ahead of older ones waiting (Emma):  *)
(*                InOrder                                                  *)
(*   "oneByOne"   one turn for each message that waited (Emma: "Waiting   *)
(*                27"): OneTurnForTheBacklog                               *)
(*   "arrival"    the header without the time it was sent (Emma):          *)
(*                SentStamped                                              *)
(*   "everyTurn"  the startup text with every prompt (Johnny): ContextOnce *)
(*   "kill"       the harness killed after every turn that ended well     *)
(*                (Emma): NoticeOnlyAfterRestart                           *)
(*   "untracked"  a receipt that said accepted and nothing after (Stella): *)
(*                StatusTrue                                               *)
(*   "keepCut"    the code before 2026-12-05 (cold audit): a restart that  *)
(*                cut a turn left its messages delivered, though          *)
(*                "delivered" was recorded when their write was decided   *)
(*                (Hub::busWritten, in the store's batch) and the bytes go *)
(*                to the driver only after the flush; a server that died  *)
(*                between the two left them unread while their senders    *)
(*                were told DELIVERED: NoneOnlyInACutTurn                 *)
(*                                                                         *)
(* A restart (Crash) cuts the open turn: each message written in it goes   *)
(* back to wait, ahead of what waits and in its order, and its id says     *)
(* queued until it is written again (Hub::putBackCutTurn, called by        *)
(* Drivers::startSession before the supervisor recovers the cut turn).     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Msgs, MaxTurns, MaxCrashes, Fault

Faults == {"none", "drop", "busyError", "overtake", "oneByOne", "arrival", "everyTurn", "kill", "untracked", "keepCut"}
ASSUME Fault \in Faults /\ Msgs \in Nat /\ MaxTurns \in Nat /\ MaxCrashes \in Nat

VARIABLES
    sent,        \* how many have been sent
    held, waiting, delivered,   \* sequences of message numbers, oldest first
    lost,        \* messages refused and gone
    receipt,     \* message -> what the sender was answered: "queued", "delivered", "error"
    status,      \* message -> what its id says when asked: "queued", "delivered"
    wakeFailed,  \* messages a failed start of the driver met while they waited
    stamp,       \* message -> what its header says of time: "sent" or "arrival"
    signedIn, busy,             \* the recipient's account, and the person's prompts queued
    turn, steers, turns,        \* a turn open, whether it takes messages in, how many have opened
    left,        \* messages that still waited just after the last turn opened with messages
    context,     \* how many times the startup text has gone to the conversation
    clean,       \* the harness's last end was clean
    notices, crashes,
    inTurn,      \* the messages written in the open turn, in order (a suffix of delivered)
    cutOnly      \* the messages written only in turns a restart cut, not written again since

vars == <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, busy, turn, steers,
          turns, left, context, clean, notices, crashes, inTurn, cutOnly>>

Range(s) == {s[i] : i \in DOMAIN s}
Sent == 1..sent
Status == {"none", "queued", "delivered"}

TypeOK ==
    /\ sent \in 0..Msgs
    /\ held \in Seq(1..Msgs) /\ waiting \in Seq(1..Msgs) /\ delivered \in Seq(1..Msgs)
    /\ lost \subseteq 1..Msgs /\ wakeFailed \subseteq 1..Msgs
    /\ receipt \in [1..Msgs -> {"none", "queued", "delivered", "error"}]
    /\ status \in [1..Msgs -> Status]
    /\ stamp \in [1..Msgs -> {"none", "sent", "arrival"}]
    /\ signedIn \in BOOLEAN /\ busy \in BOOLEAN /\ turn \in BOOLEAN /\ steers \in BOOLEAN
    /\ turns \in 0..MaxTurns /\ left \in 0..Msgs /\ context \in Nat /\ clean \in BOOLEAN
    /\ notices \in Nat /\ crashes \in 0..MaxCrashes
    /\ inTurn \in Seq(1..Msgs) /\ cutOnly \subseteq 1..Msgs

Init ==
    /\ sent = 0 /\ held = <<>> /\ waiting = <<>> /\ delivered = <<>> /\ lost = {}
    /\ receipt = [m \in 1..Msgs |-> "none"] /\ status = [m \in 1..Msgs |-> "none"]
    /\ wakeFailed = {} /\ stamp = [m \in 1..Msgs |-> "none"]
    /\ signedIn \in BOOLEAN /\ busy = FALSE /\ turn = FALSE /\ steers = FALSE /\ turns = 0 /\ left = 0
    /\ context = 0 /\ clean = TRUE /\ notices = 0 /\ crashes = 0
    /\ inTurn = <<>> /\ cutOnly = {}

\* The header a message is written with: the time it was sent.
Stamped(ms) == [m \in 1..Msgs |-> IF m \in Range(ms) THEN (IF Fault = "arrival" THEN "arrival" ELSE "sent")
                                  ELSE stamp[m]]

\* What the store records when messages are written in a turn (Hub::busWritten).
Written(ms) == IF Fault = "untracked" THEN status ELSE [m \in 1..Msgs |-> IF m \in Range(ms) THEN "delivered" ELSE status[m]]

\* Message m goes to the supervisor: into the running turn when its driver takes it and nothing waits ahead of it,
\* else at the end of what waits (Supervisor::bus).
Admit(m) ==
    IF turn /\ steers /\ (waiting = <<>> \/ Fault = "overtake")
    THEN /\ delivered' = Append(delivered, m) /\ UNCHANGED waiting
         /\ status' = Written(<<m>>)
         /\ stamp' = Stamped(<<m>>)
         /\ inTurn' = Append(inTurn, m) /\ cutOnly' = cutOnly \ {m}
    ELSE /\ waiting' = Append(waiting, m) /\ UNCHANGED delivered
         /\ status' = [status EXCEPT ![m] = "queued"]
         /\ UNCHANGED <<stamp, inTurn, cutOnly>>

\* A Nexus AI sends the next message (Hub::sendBus). It is held when the recipient cannot take it now, or when held mail
\* waits ahead of it; the sender is told so, as a receipt, not an error. The sender is answered after the hub's step:
\* a message given to an idle driver opens its turn in that same step (Open, next), so its receipt may already say
\* delivered.
Send ==
    /\ sent < Msgs
    /\ LET m == sent + 1 IN
       /\ sent' = m
       /\ IF ~signedIn \/ busy \/ held # <<>>
          THEN IF Fault = "drop" /\ held = <<>>
               THEN /\ lost' = lost \cup {m} /\ receipt' = [receipt EXCEPT ![m] = "error"]
                    /\ UNCHANGED <<held, waiting, delivered, status, stamp, inTurn, cutOnly>>
               ELSE /\ held' = Append(held, m)
                    /\ receipt' = [receipt EXCEPT ![m] = IF Fault = "busyError" /\ busy THEN "error" ELSE "queued"]
                    /\ status' = [status EXCEPT ![m] = "queued"]
                    /\ UNCHANGED <<lost, waiting, delivered, stamp, inTurn, cutOnly>>
          ELSE /\ Admit(m) /\ UNCHANGED <<held, lost>>
               /\ \E told \in IF turn /\ steers /\ (waiting = <<>> \/ Fault = "overtake") THEN {"delivered"}
                                ELSE IF ~turn /\ waiting = <<>> THEN {"queued", "delivered"} ELSE {"queued"} :
                      receipt' = [receipt EXCEPT ![m] = told]
    /\ UNCHANGED <<wakeFailed, signedIn, busy, turn, steers, turns, left, context, clean, notices, crashes>>

\* The oldest held message goes on once the recipient can take it (Hub::deliverHeld).
Release ==
    /\ held # <<>> /\ signedIn /\ ~busy
    /\ held' = Tail(held)
    /\ Admit(Head(held))
    /\ UNCHANGED <<sent, lost, receipt, wakeFailed, signedIn, busy, turn, steers, turns, left, context, clean, notices,
                   crashes>>

SignIn == /\ ~signedIn /\ signedIn' = TRUE
          /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, busy, turn, steers,
                         turns, left, context, clean, notices, crashes, inTurn, cutOnly>>
SignOut == /\ signedIn /\ ~turn /\ signedIn' = FALSE
           /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, busy, turn, steers,
                          turns, left, context, clean, notices, crashes, inTurn, cutOnly>>
\* The person queues prompts, and later they are taken (each its own turn, not modelled: they are not messages).
Queue == /\ ~busy /\ busy' = TRUE
         /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, turn, steers,
                        turns, left, context, clean, notices, crashes, inTurn, cutOnly>>
Drain == /\ busy /\ busy' = FALSE
         /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, turn, steers,
                        turns, left, context, clean, notices, crashes, inTurn, cutOnly>>

\* A turn opens with what waits: every message, oldest first, in one prompt (Supervisor::batchBus). The harness is
\* started for it and loads the conversation: after an unclean end it tells the AI its tasks were stopped. The startup
\* text goes with the first prompt of the conversation.
Open ==
    /\ ~turn /\ waiting # <<>> /\ signedIn /\ turns < MaxTurns
    /\ LET k == IF Fault = "oneByOne" THEN 1 ELSE Len(waiting)
           taken == SubSeq(waiting, 1, k) IN
       /\ delivered' = delivered \o taken
       /\ waiting' = SubSeq(waiting, k + 1, Len(waiting))
       /\ left' = Len(waiting) - k
       /\ status' = Written(taken)
       /\ stamp' = Stamped(taken)
       /\ inTurn' = taken /\ cutOnly' = cutOnly \ Range(taken)
    /\ turn' = TRUE /\ steers' \in BOOLEAN /\ turns' = turns + 1
    /\ context' = IF context = 0 \/ Fault = "everyTurn" THEN context + 1 ELSE context
    /\ notices' = IF clean THEN notices ELSE notices + 1
    /\ UNCHANGED <<sent, held, lost, receipt, wakeFailed, signedIn, busy, clean, crashes>>

\* The driver could not be started for what waits: each message met is marked, and stays waiting for the next start.
WakeFail ==
    /\ ~turn /\ waiting # <<>> /\ ~(Range(waiting) \subseteq wakeFailed)
    /\ wakeFailed' = wakeFailed \cup Range(waiting)
    /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, stamp, signedIn, busy, turn, steers, turns, left,
                   context, clean, notices, crashes, inTurn, cutOnly>>

\* A running turn stops taking messages in (it settled, or the harness has not taken those written yet), or takes them
\* again (the harness took them).
Toggle == /\ turn /\ steers' = ~steers
          /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, busy, turn,
                         turns, left, context, clean, notices, crashes, inTurn, cutOnly>>

\* The turn ends well, and the harness is ended: cleanly, given the time it needs.
End == /\ turn /\ turn' = FALSE /\ clean' = (Fault # "kill") /\ inTurn' = <<>>
       /\ UNCHANGED <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, busy, steers,
                      turns, left, context, notices, crashes, cutOnly>>

\* A real restart or crash: the open turn is cut and the harness ends unclean. What was written in the cut turn may
\* never have reached the driver (written to the store before the flush, given to the driver after it): it goes back to
\* wait, ahead of what waits, and is queued again until a turn writes it again (Hub::putBackCutTurn).
Crash == /\ crashes < MaxCrashes /\ crashes' = crashes + 1 /\ turn' = FALSE /\ clean' = FALSE
         /\ cutOnly' = cutOnly \cup Range(inTurn) /\ inTurn' = <<>>
         /\ IF Fault = "keepCut"
            THEN UNCHANGED <<waiting, delivered, status>>
            ELSE /\ delivered' = SubSeq(delivered, 1, Len(delivered) - Len(inTurn))
                 /\ waiting' = inTurn \o waiting
                 /\ status' = [m \in 1..Msgs |-> IF m \in Range(inTurn) THEN "queued" ELSE status[m]]
         /\ UNCHANGED <<sent, held, lost, receipt, wakeFailed, stamp, signedIn, busy, steers, turns, left, context,
                        notices>>

Next == Send \/ Release \/ SignIn \/ SignOut \/ Queue \/ Drain \/ Open \/ WakeFail \/ Toggle \/ End \/ Crash

Spec == Init /\ [][Next]_vars

\* ---- the rules ----

\* Every message sent is in exactly one place, and the places together are the sends in order: none lost, none twice,
\* order kept for the recipient.
NoLoss == \A m \in Sent : m \in Range(held) \cup Range(waiting) \cup Range(delivered)
NoneTwice == LET all == delivered \o waiting \o held IN
             \A i, j \in DOMAIN all : i # j => all[i] # all[j]
InOrder == LET all == delivered \o waiting \o held IN \A i, j \in DOMAIN all : i < j => all[i] < all[j]
\* A turn that opens takes the whole backlog.
OneTurnForTheBacklog == left = 0
\* Every message given to the AI says when it was sent.
SentStamped == \A m \in Range(delivered) : stamp[m] = "sent"
\* The startup text goes to a conversation once.
ContextOnce == context <= 1
\* The AI is told of a restart only after one.
NoticeOnlyAfterRestart == notices <= crashes
\* What a message's id says is where it is; a receipt is an error only for a message that is gone.
StatusTrue == \A m \in Sent \ lost : status[m] = IF m \in Range(delivered) THEN "delivered" ELSE "queued"
ReceiptTrue == \A m \in Sent : receipt[m] = "error" => m \in lost
\* No message stands delivered that was written only in a turn a restart cut: it waits to be written again.
NoneOnlyInACutTurn == \A m \in cutOnly : m \notin Range(delivered)
=============================================================================
