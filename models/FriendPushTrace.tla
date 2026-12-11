--------------------------- MODULE FriendPushTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real FriendNotes       *)
(* (src/sync/friend_notes.cpp) is a behaviour of FriendPush.tla. The trace *)
(* is written by tests/model/friend_push_walk.cpp (a seeded random walk)   *)
(* as FriendPushTraceData.tla beside this module.                          *)
(*                                                                         *)
(* The walk plays the hub's part: it keeps each AI's FriendStatus (its     *)
(* turn, its children, the person's stop of it), reads them to            *)
(* FriendNotes::observe                                                    *)
(* after every change with each AI's kinds turned off, turns kinds off     *)
(* with FriendNotes::turnedOff, and gives notes as Hub::giveNotes does:     *)
(* FriendNotes::take with the AI's turn, at a turn about to open or to an  *)
(* AI FriendNotes::toWake names. Its clock is the code's, in ticks of half *)
(* kCoalesceMs.                                                            *)
(*                                                                         *)
(* Each record names the step and the code's state after it: the AIs      *)
(* configured, each AI's turn and children, whether it is stopped (and     *)
(* down, which the walk never breaks), the kinds it has off, the           *)
(* changes held for it (kind and AI, in order), the time the oldest came   *)
(* (0 when none is held), the new AIs waiting to be told it, and the       *)
(* clock. A step no action of the spec takes to the code's state is a     *)
(* deadlock; the model's invariants and action properties are checked on  *)
(* the trace.                                                              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, FriendPushTraceData

VARIABLES present, st, kids, stopped, down, off, held, first, joined, clock, i

Q == INSTANCE FriendPush WITH AIs <- TraceAIs, Starting <- TraceStarting, MaskKinds <- TraceMaskKinds,
                              Window <- TraceWindow, MaxClock <- TraceMaxClock, MaxHeld <- TraceMaxHeld, Stops <- TRUE,
                              None <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "open"  -> Q!Open({}, r.a)
      [] r.op = "close" -> Q!Close({}, r.a)
      [] r.op = "kids"  -> Q!Kids({}, r.a, r.n)
      [] r.op = "stop"  -> Q!Stop({}, r.a)
      [] r.op = "prompt" -> Q!Prompt({}, r.a)
      [] r.op = "add"   -> Q!AddAI({}, r.a)
      [] r.op = "mask"  -> Q!Mask(r.a, r.K)
      [] r.op = "tick"  -> Q!Tick
      [] r.op = "give"  -> Q!Give({}, r.a)
      [] OTHER          -> FALSE

Is(r) ==
    /\ present' = r.present /\ st' = r.st /\ kids' = r.kids /\ stopped' = r.stopped /\ down' = r.down
    /\ off' = r.off /\ held' = r.held
    /\ first' = r.first /\ joined' = r.joined /\ clock' = r.clock

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        /\ present = r.present /\ st = r.st /\ kids = r.kids /\ stopped = r.stopped /\ down = r.down
        /\ off = r.off /\ held = r.held
        /\ first = r.first /\ joined = r.joined /\ clock = r.clock

traceVars == <<present, st, kids, stopped, down, off, held, first, joined, clock, i>>

TraceInit == Q!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
NeverToSelf == Q!NeverToSelf
Filtered == Q!Filtered
HeldBounded == Q!HeldBounded
OnePerFriend == Q!OnePerFriend
Given(r) == off'[r] = off[r] /\ ((joined[r] /= <<>> /\ joined'[r] = <<>>) \/ (held[r] /= <<>> /\ held'[r] = <<>>))
NoMidTurn == [][\A r \in TraceAIs : Given(r) => st[r] = "idle"]_traceVars
Coalesced == [][\A r \in TraceAIs : (off'[r] = off[r] /\ held[r] /= <<>> /\ held'[r] = <<>>) =>
                                        clock >= first[r] + TraceWindow]_traceVars
PipsQuiet == [][\A a \in TraceAIs : (kids'[a] /= kids[a] /\ st[a] = "working") => (held' = held /\ joined' = joined)]_traceVars
NewTurnEnded(r, a) ==
    \E x \in 1..Len(held'[r]) : /\ held'[r][x] = [k |-> "turn-ended", a |-> a]
                                /\ \A j \in 1..Len(held[r]) : held[r][j] /= held'[r][x]
StopNotTurnEnded == [][\A a \in TraceAIs : (stopped[a] \/ stopped'[a]) => \A r \in TraceAIs : ~NewTurnEnded(r, a)]_traceVars
=============================================================================
