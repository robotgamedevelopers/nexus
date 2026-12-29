------------------------------- MODULE PairLink -------------------------------
(***************************************************************************)
(* The link between core's two children (app/engine/pair_link.h), over     *)
(* core's ordered relay. Either end may find that it cannot go on with it  *)
(* (End), at any moment, both at once too. Each byte of the sync carries   *)
(* here the number of the link it was sent on, which the code has not:     *)
(* what the code must do is never take one of another link (Took).         *)
(*                                                                         *)
(*   sUp sAsked sGen   the server's end: a link, the window's open heard,  *)
(*                     the links it has made                               *)
(*   wUp wGen          the window's end, and the links it has known        *)
(*   toS toW           the relay each way: Close, Open, or a link's number    *)
(*   ends              how often an end was unable to go on (bounds it)    *)
(*   mixed             a byte of another link was taken                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxEnds, MaxQueue, Fault  \* Fault: "none", "no_open" (the server makes a link without the window's open),
                                    \* "exits" (an end that cannot go on makes no new link)

VARIABLES sUp, sAsked, sGen, wUp, wGen, toS, toW, ends, mixed

Close == 1000
Open == 1001

vars == <<sUp, sAsked, sGen, wUp, wGen, toS, toW, ends, mixed>>

Init ==
    /\ sUp = TRUE /\ sAsked = FALSE /\ sGen = 1
    /\ wUp = TRUE /\ wGen = 1
    /\ toS = <<>> /\ toW = <<>> /\ ends = 0 /\ mixed = FALSE

Room(q) == Len(q) < MaxQueue

SaySync ==
    \/ sUp /\ Room(toW) /\ toW' = Append(toW, sGen) /\ UNCHANGED <<sUp, sAsked, sGen, wUp, wGen, toS, ends, mixed>>
    \/ wUp /\ Room(toS) /\ toS' = Append(toS, wGen) /\ UNCHANGED <<sUp, sAsked, sGen, wUp, wGen, toW, ends, mixed>>

ServerEnds ==
    /\ sUp /\ ends < MaxEnds
    /\ sUp' = FALSE /\ sAsked' = FALSE /\ ends' = ends + 1
    /\ toW' = Append(toW, Close)
    /\ UNCHANGED <<sGen, wUp, wGen, toS, mixed>>

WindowEnds ==
    /\ wUp /\ ends < MaxEnds
    /\ wUp' = FALSE /\ ends' = ends + 1
    /\ toS' = toS \o <<Close, Open>>
    /\ UNCHANGED <<sUp, sAsked, sGen, wGen, toW, mixed>>

\* A window that does not keep to it: it asks for another link and says nothing of the end of this one.
WindowJumps ==
    /\ wUp /\ ends < MaxEnds
    /\ wUp' = FALSE /\ ends' = ends + 1
    /\ toS' = Append(toS, Open)
    /\ UNCHANGED <<sUp, sAsked, sGen, wGen, toW, mixed>>

ServerHears ==
    /\ toS # <<>>
    /\ LET m == Head(toS) IN
       /\ toS' = Tail(toS)
       /\ CASE m = Close ->
                 IF sUp THEN sUp' = FALSE /\ sAsked' = FALSE /\ toW' = Append(toW, Close) /\ UNCHANGED mixed
                 ELSE UNCHANGED <<sUp, sAsked, toW, mixed>>
            [] m = Open ->      \* said of a link that is up, it lets go of it
                 /\ sAsked' = TRUE /\ sUp' = FALSE /\ UNCHANGED mixed
                 /\ toW' = IF sUp THEN Append(toW, Close) ELSE toW
            [] OTHER -> mixed' = (mixed \/ (sUp /\ m # sGen)) /\ UNCHANGED <<sUp, sAsked, toW>>
    /\ UNCHANGED <<sGen, wUp, wGen, ends>>

\* The rest is over.
ServerMakes ==
    /\ ~sUp /\ (sAsked \/ Fault = "no_open") /\ Fault # "exits"
    /\ sUp' = TRUE /\ sAsked' = FALSE /\ sGen' = sGen + 1
    /\ toW' = Append(toW, Open)
    /\ UNCHANGED <<wUp, wGen, toS, ends, mixed>>

WindowHears ==
    /\ toW # <<>>
    /\ LET m == Head(toW) IN
       /\ toW' = Tail(toW)
       /\ CASE m = Close ->
                 IF wUp THEN wUp' = FALSE /\ toS' = Append(toS, Open) /\ UNCHANGED <<wGen, mixed>>
                 ELSE UNCHANGED <<wUp, wGen, toS, mixed>>
            [] m = Open ->
                 IF wUp THEN UNCHANGED <<wUp, wGen, toS, mixed>>
                 ELSE wUp' = TRUE /\ wGen' = wGen + 1 /\ UNCHANGED <<toS, mixed>>
            [] OTHER -> mixed' = (mixed \/ (wUp /\ m # wGen)) /\ UNCHANGED <<wUp, wGen, toS>>
    /\ UNCHANGED <<sUp, sAsked, sGen, ends>>

Next == SaySync \/ ServerEnds \/ WindowEnds \/ WindowJumps \/ ServerHears \/ ServerMakes \/ WindowHears
Spec == Init /\ [][Next]_vars /\ WF_vars(ServerHears) /\ WF_vars(WindowHears) /\ WF_vars(ServerMakes)

Took == ~mixed
Linked == sUp /\ wUp
\* Whatever ended it, there is a link again: with ends bounded, for good.
ComesBack == <>[]Linked
=============================================================================
