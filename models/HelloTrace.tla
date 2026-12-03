---------------------------- MODULE HelloTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real decision on    *)
(* two Hellos (src/sync/formats.h refusalOfWindow, refusalOfServer,        *)
(* refusalIn, sideToUpdate and linkFormat, as src/server/server.cpp and   *)
(* src/link/client.cpp call them) is a behaviour of Hello.tla.            *)
(*                                                                         *)
(* tests/sync/hello_walk.cpp drives the code with a seeded random walk     *)
(* and writes HelloTraceData.tla beside this module. It defines the       *)
(* releases the walk plays, from the code's own Hellos (TraceProto,       *)
(* TraceWFloor, TraceSFloor: a build of formats 3, 4, 5 and 6 as they     *)
(* were, the 6 from before Hello.schema with a window's floor of 1, and   *)
(* this build's kWindowHello and kHello), and Trace: one record per       *)
(* step, the state after it: w and s from the walk's deploys, and         *)
(* outcome, side, said and format from the code (said is the end the      *)
(* refusal's line names, read back through refusalIn as the window gets   *)
(* the server's line).                                                    *)
(*                                                                         *)
(* The spec takes the builds before this one as they were, and this      *)
(* build (the last release) as the design law says it must be: its        *)
(* window's floor is the first format that carries out all it sends      *)
(* (Law's WFloor = Acts: TraceActs, the code's kActsFormat, at or below    *)
(* its own format), not as the data says, so code that drifts from the   *)
(* law decides other than the spec and is rejected. Its server's floor   *)
(* is the data's (kMinPeer), which the law bounds: never above its own   *)
(* format nor the format of the release before it (SwapLinks).           *)
(*                                                                         *)
(* Each record after the first must be one step of Hello's Next from the  *)
(* one before, or no change at all. The decision's safety properties are  *)
(* checked on the trace; NoSilentDrop and NeededOnly are the instances'   *)
(* (the code holds no kinds per release).                                 *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, HelloTraceData

VARIABLES w, s, outcome, side, said, format, l

Last == CHOOSE r \in TraceReleases : \A q \in TraceReleases : q <= r
ASSUME TraceActs <= TraceProto[Last]
ASSUME TraceSFloor[Last] <= TraceProto[Last] /\ TraceSFloor[Last] <= TraceProto[Last - 1]
LawWFloor == [r \in TraceReleases |-> IF r = Last THEN TraceActs ELSE TraceWFloor[r]]
LawSFloor == TraceSFloor

D == INSTANCE Hello WITH Releases <- TraceReleases, Proto <- TraceProto, WFloor <- LawWFloor,
    SFloor <- LawSFloor, Adds <- [r \in TraceReleases |-> {}]

specVars == <<w, s, outcome, side, said, format>>
traceVars == <<w, s, outcome, side, said, format, l>>

Is(k) ==
    LET t == Trace[k] IN
    /\ w = t.w
    /\ s = t.s
    /\ outcome = t.outcome
    /\ side = t.side
    /\ said = t.said
    /\ format = t.format

TraceMatches == Is(l)

Becomes(k) ==
    LET t == Trace[k] IN
    /\ w' = t.w
    /\ s' = t.s
    /\ outcome' = t.outcome
    /\ side' = t.side
    /\ said' = t.said
    /\ format' = t.format

TraceInit == l = 1 /\ D!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ D!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == D!TypeOK
NamesOlder == D!NamesOlder
Agreed == D!Agreed
SameLinks == D!SameLinks
OlderFormat == D!OlderFormat
LinkWithinBounds == D!LinkWithinBounds
SwapLinks == D!SwapLinks
=============================================================================
