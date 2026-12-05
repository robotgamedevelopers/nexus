---- MODULE WEndedWorkTwice_TTrace_1796477939 ----
EXTENDS Sequences, TLCExt, Toolbox, WEndedWorkTwice, Naturals, TLC

_expression ==
    LET WEndedWorkTwice_TEExpression == INSTANCE WEndedWorkTwice_TEExpression
    IN WEndedWorkTwice_TEExpression!expression
----

_trace ==
    LET WEndedWorkTwice_TETrace == INSTANCE WEndedWorkTwice_TETrace
    IN WEndedWorkTwice_TETrace!trace
----

_inv ==
    ~(
        TLCGet("level") = Len(_TETrace)
        /\
        toldSeen = ([a |-> 1])
        /\
        alive = ([a |-> FALSE])
        /\
        endsSeen = ([a |-> 1])
        /\
        ends = (1)
        /\
        restored = ({"a"})
        /\
        up = (TRUE)
        /\
        stops = (0)
        /\
        toldUnknown = ([a |-> 0])
        /\
        seen = ([a |-> 1])
        /\
        live = ([a |-> FALSE])
        /\
        unknown = ([a |-> 0])
        /\
        endsUnseen = ([a |-> 0])
    )
----

_init ==
    /\ seen = _TETrace[1].seen
    /\ live = _TETrace[1].live
    /\ restored = _TETrace[1].restored
    /\ unknown = _TETrace[1].unknown
    /\ alive = _TETrace[1].alive
    /\ endsSeen = _TETrace[1].endsSeen
    /\ endsUnseen = _TETrace[1].endsUnseen
    /\ up = _TETrace[1].up
    /\ toldSeen = _TETrace[1].toldSeen
    /\ ends = _TETrace[1].ends
    /\ toldUnknown = _TETrace[1].toldUnknown
    /\ stops = _TETrace[1].stops
----

_next ==
    /\ \E i,j \in DOMAIN _TETrace:
        /\ \/ /\ j = i + 1
              /\ i = TLCGet("level")
        /\ seen  = _TETrace[i].seen
        /\ seen' = _TETrace[j].seen
        /\ live  = _TETrace[i].live
        /\ live' = _TETrace[j].live
        /\ restored  = _TETrace[i].restored
        /\ restored' = _TETrace[j].restored
        /\ unknown  = _TETrace[i].unknown
        /\ unknown' = _TETrace[j].unknown
        /\ alive  = _TETrace[i].alive
        /\ alive' = _TETrace[j].alive
        /\ endsSeen  = _TETrace[i].endsSeen
        /\ endsSeen' = _TETrace[j].endsSeen
        /\ endsUnseen  = _TETrace[i].endsUnseen
        /\ endsUnseen' = _TETrace[j].endsUnseen
        /\ up  = _TETrace[i].up
        /\ up' = _TETrace[j].up
        /\ toldSeen  = _TETrace[i].toldSeen
        /\ toldSeen' = _TETrace[j].toldSeen
        /\ ends  = _TETrace[i].ends
        /\ ends' = _TETrace[j].ends
        /\ toldUnknown  = _TETrace[i].toldUnknown
        /\ toldUnknown' = _TETrace[j].toldUnknown
        /\ stops  = _TETrace[i].stops
        /\ stops' = _TETrace[j].stops

\* Uncomment the ASSUME below to write the states of the error trace
\* to the given file in Json format. Note that you can pass any tuple
\* to `JsonSerialize`. For example, a sub-sequence of _TETrace.
    \* ASSUME
    \*     LET J == INSTANCE Json
    \*         IN J!JsonSerialize("WEndedWorkTwice_TTrace_1796477939.json", _TETrace)

=============================================================================

 Note that you can extract this module `WEndedWorkTwice_TEExpression`
  to a dedicated file to reuse `expression` (the module in the 
  dedicated `WEndedWorkTwice_TEExpression.tla` file takes precedence 
  over the module `WEndedWorkTwice_TEExpression` below).

---- MODULE WEndedWorkTwice_TEExpression ----
EXTENDS Sequences, TLCExt, Toolbox, WEndedWorkTwice, Naturals, TLC

expression == 
    [
        \* To hide variables of the `WEndedWorkTwice` spec from the error trace,
        \* remove the variables below.  The trace will be written in the order
        \* of the fields of this record.
        seen |-> seen
        ,live |-> live
        ,restored |-> restored
        ,unknown |-> unknown
        ,alive |-> alive
        ,endsSeen |-> endsSeen
        ,endsUnseen |-> endsUnseen
        ,up |-> up
        ,toldSeen |-> toldSeen
        ,ends |-> ends
        ,toldUnknown |-> toldUnknown
        ,stops |-> stops
        
        \* Put additional constant-, state-, and action-level expressions here:
        \* ,_stateNumber |-> _TEPosition
        \* ,_seenUnchanged |-> seen = seen'
        
        \* Format the `seen` variable as Json value.
        \* ,_seenJson |->
        \*     LET J == INSTANCE Json
        \*     IN J!ToJson(seen)
        
        \* Lastly, you may build expressions over arbitrary sets of states by
        \* leveraging the _TETrace operator.  For example, this is how to
        \* count the number of times a spec variable changed up to the current
        \* state in the trace.
        \* ,_seenModCount |->
        \*     LET F[s \in DOMAIN _TETrace] ==
        \*         IF s = 1 THEN 0
        \*         ELSE IF _TETrace[s].seen # _TETrace[s-1].seen
        \*             THEN 1 + F[s-1] ELSE F[s-1]
        \*     IN F[_TEPosition - 1]
    ]

=============================================================================



Parsing and semantic processing can take forever if the trace below is long.
 In this case, it is advised to uncomment the module below to deserialize the
 trace from a generated binary file.

\*
\*---- MODULE WEndedWorkTwice_TETrace ----
\*EXTENDS IOUtils, WEndedWorkTwice, TLC
\*
\*trace == IODeserialize("WEndedWorkTwice_TTrace_1796477939.bin", TRUE)
\*
\*=============================================================================
\*

---- MODULE WEndedWorkTwice_TETrace ----
EXTENDS WEndedWorkTwice, TLC

trace == 
    <<
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {"a"},up |-> TRUE,stops |-> 0,toldUnknown |-> [a |-> 0],seen |-> [a |-> 0],live |-> [a |-> FALSE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 0]]),
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> TRUE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {"a"},up |-> TRUE,stops |-> 0,toldUnknown |-> [a |-> 0],seen |-> [a |-> 0],live |-> [a |-> TRUE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 0]]),
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 1],ends |-> 1,restored |-> {"a"},up |-> TRUE,stops |-> 0,toldUnknown |-> [a |-> 0],seen |-> [a |-> 1],live |-> [a |-> FALSE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 0]]),
    ([toldSeen |-> [a |-> 1],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 1],ends |-> 1,restored |-> {"a"},up |-> TRUE,stops |-> 0,toldUnknown |-> [a |-> 0],seen |-> [a |-> 1],live |-> [a |-> FALSE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 0]])
    >>
----


=============================================================================

---- CONFIG WEndedWorkTwice_TTrace_1796477939 ----
CONSTANTS
    S = { "a" }
    MaxStops = 1
    MaxEnds = 1
    Clears <- Never

INVARIANT
    _inv

CHECK_DEADLOCK
    \* CHECK_DEADLOCK off because of PROPERTY or INVARIANT above.
    FALSE

INIT
    _init

NEXT
    _next

CONSTANT
    _TETrace <- _trace

ALIAS
    _expression
=============================================================================
\* Generated on Sat Dec 05 08:39:14 EST 2026