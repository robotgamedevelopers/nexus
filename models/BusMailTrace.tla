---------------------------- MODULE BusMailTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real hub and the       *)
(* recipient's real driver supervisor is a behaviour of BusMail.tla. The   *)
(* trace is written by tests/server/bus_mail_walk.cpp (a seeded random     *)
(* walk: ada sends bo messages; bo's account signs in and out; the person  *)
(* queues a prompt for bo and it is taken; bo's driver starts, fails to   *)
(* start, opens turns and ends them) as BusMailTraceData.tla beside this   *)
(* module. Each record names the step and what the code holds after it:   *)
(* the messages held (the store's held receipts not yet given), waiting   *)
(* (the supervisor's state), written in a turn, what each send was        *)
(* answered and what each id says when its sender asks (Hub::busDelivery), *)
(* the failed starts each message met, the time each header says, the     *)
(* account, the person's queue and whether a turn is open. The driver's    *)
(* harness (the startup text, how it ends) is the model's alone here:     *)
(* drivers/rpc's tests check it. A server restart with a turn open         *)
(* (`restart`: the store opened again, a new hub, and the supervisor made  *)
(* again over its state as Drivers::startSession makes it, after           *)
(* Hub::putBackCutTurn; its own turn to go on, which carries no message,   *)
(* run to its end in the same record) is the model's Crash. TraceMatches   *)
(* holds on every state, and the model's invariants are checked on the     *)
(* trace.                                                                  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, BusMailTraceData

VARIABLES sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, busy, turn, steers,
          turns, left, context, clean, notices, crashes, inTurn, cutOnly, i

Q == INSTANCE BusMail WITH Msgs <- TraceMsgs, MaxTurns <- TraceTurns, MaxCrashes <- TraceCrashes, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"     -> Q!Send
      [] r.op = "release"  -> Q!Release
      [] r.op = "open"     -> Q!Open
      [] r.op = "signin"   -> Q!SignIn
      [] r.op = "signout"  -> Q!SignOut
      [] r.op = "queue"    -> Q!Queue
      [] r.op = "drain"    -> Q!Drain
      [] r.op = "wakefail" -> Q!WakeFail
      [] r.op = "end"      -> Q!End
      [] r.op = "restart"  -> Q!Crash
      [] OTHER             -> FALSE

\* The model's recipient is the code's in record r.
Is(r) == /\ sent = r.sent /\ held = r.held /\ waiting = r.waiting /\ delivered = r.delivered /\ lost = {}
         /\ receipt = r.receipt /\ status = r.status /\ wakeFailed = r.wakeFailed /\ stamp = r.stamp
         /\ signedIn = r.signedIn /\ busy = r.busy /\ turn = r.turn /\ steers = r.steers

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<sent, held, waiting, delivered, lost, receipt, status, wakeFailed, stamp, signedIn, busy, turn, steers,
               turns, left, context, clean, notices, crashes, inTurn, cutOnly, i>>

TraceInit == Q!Init /\ signedIn = TraceSignedIn /\ i = 1

\* The code's recipient in record r, after the step.
Becomes(r) == /\ sent' = r.sent /\ held' = r.held /\ waiting' = r.waiting /\ delivered' = r.delivered /\ lost' = {}
              /\ receipt' = r.receipt /\ status' = r.status /\ wakeFailed' = r.wakeFailed /\ stamp' = r.stamp
              /\ signedIn' = r.signedIn /\ busy' = r.busy /\ turn' = r.turn /\ steers' = r.steers

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
NoLoss == Q!NoLoss
NoneTwice == Q!NoneTwice
InOrder == Q!InOrder
OneTurnForTheBacklog == Q!OneTurnForTheBacklog
SentStamped == Q!SentStamped
StatusTrue == Q!StatusTrue
ReceiptTrue == Q!ReceiptTrue
NoneOnlyInACutTurn == Q!NoneOnlyInACutTurn
=============================================================================
