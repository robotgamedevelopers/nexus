---- MODULE WEndedWorkGuessed_TTrace_1796478018 ----
EXTENDS Sequences, TLCExt, Toolbox, WEndedWorkGuessed, Naturals, TLC

_expression ==
    LET WEndedWorkGuessed_TEExpression == INSTANCE WEndedWorkGuessed_TEExpression
    IN WEndedWorkGuessed_TEExpression!expression
----

_trace ==
    LET WEndedWorkGuessed_TETrace == INSTANCE WEndedWorkGuessed_TETrace
    IN WEndedWorkGuessed_TETrace!trace
----

_inv ==
    ~(
        TLCGet("level") = Len(_TETrace)
        /\
        toldSeen = ([a |-> 0])
        /\
        alive = ([a |-> FALSE])
        /\
        endsSeen = ([a |-> 0])
        /\
        ends = (0)
        /\
        restored = ({"a"})
        /\
        up = (TRUE)
        /\
        stops = (1)
        /\
        toldUnknown = ([a |-> 0])
        /\
        seen = ([a |-> 1])
        /\
        live = ([a |-> FALSE])
        /\
        unknown = ([a |-> 0])
        /\
        endsUnseen = ([a |-> 1])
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
    \*         IN J!JsonSerialize("WEndedWorkGuessed_TTrace_1796478018.json", _TETrace)

=============================================================================

 Note that you can extract this module `WEndedWorkGuessed_TEExpression`
  to a dedicated file to reuse `expression` (the module in the 
  dedicated `WEndedWorkGuessed_TEExpression.tla` file takes precedence 
  over the module `WEndedWorkGuessed_TEExpression` below).

---- MODULE WEndedWorkGuessed_TEExpression ----
EXTENDS Sequences, TLCExt, Toolbox, WEndedWorkGuessed, Naturals, TLC

expression == 
    [
        \* To hide variables of the `WEndedWorkGuessed` spec from the error trace,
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
\*---- MODULE WEndedWorkGuessed_TETrace ----
\*EXTENDS IOUtils, WEndedWorkGuessed, TLC
\*
\*trace == IODeserialize("WEndedWorkGuessed_TTrace_1796478018.bin", TRUE)
\*
\*=============================================================================
\*

---- MODULE WEndedWorkGuessed_TETrace ----
EXTENDS WEndedWorkGuessed, TLC

trace == 
    <<
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {"a"},up |-> TRUE,stops |-> 0,toldUnknown |-> [a |-> 0],seen |-> [a |-> 0],live |-> [a |-> FALSE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 0]]),
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> TRUE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {"a"},up |-> TRUE,stops |-> 0,toldUnknown |-> [a |-> 0],seen |-> [a |-> 0],live |-> [a |-> TRUE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 0]]),
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {"a"},up |-> FALSE,stops |-> 1,toldUnknown |-> [a |-> 0],seen |-> [a |-> 0],live |-> [a |-> TRUE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 1]]),
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {},up |-> TRUE,stops |-> 1,toldUnknown |-> [a |-> 0],seen |-> [a |-> 0],live |-> [a |-> TRUE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 1]]),
    ([toldSeen |-> [a |-> 0],alive |-> [a |-> FALSE],endsSeen |-> [a |-> 0],ends |-> 0,restored |-> {"a"},up |-> TRUE,stops |-> 1,toldUnknown |-> [a |-> 0],seen |-> [a |-> 1],live |-> [a |-> FALSE],unknown |-> [a |-> 0],endsUnseen |-> [a |-> 1]])
    >>
----


=============================================================================

---- CONFIG WEndedWorkGuessed_TTrace_1796478018 ----
CONSTANTS
    S = { "a" }
    MaxStops = 1
    MaxEnds = 0
    RestoreSaysUnknown <- Never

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
\* Generated on Sat Dec 05 08:40:27 EST 2026