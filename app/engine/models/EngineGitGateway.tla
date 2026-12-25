-------------------------- MODULE EngineGitGateway --------------------------
(* The connections of walled AIs' git (app/engine/git_gateway.h, git_grant.h): each comes, names its AI or does not, waits
   its turn among that AI's, is decided, and is refused with one word or given to one program that speaks from then on. *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Conns, Ais,
    Width,  \* how many of one AI's are decided or run at once
    Fault   \* "none" | "stranger" | "no_width" | "late_word" | "stop_leaves"

VARIABLES
    state,   \* [Conns -> "none","unnamed","waiting","deciding","running","over"]
    owner,   \* [Conns -> Ais \cup {"nobody"}]
    said,    \* [Conns -> SUBSET {"refusal","program"}]  who has spoken on it
    lane,    \* [Ais -> Seq(Conns)]  its waiting ones, in the order they came
    stopped  \* SUBSET Ais

vars == <<state, owner, said, lane, stopped>>
Busy(a) == {c \in Conns : owner[c] = a /\ state[c] \in {"deciding", "running"}}
Init ==
    /\ state = [c \in Conns |-> "none"]
    /\ owner = [c \in Conns |-> "nobody"]
    /\ said = [c \in Conns |-> {}]
    /\ lane = [a \in Ais |-> <<>>]
    /\ stopped = {}

Come(c) ==
    /\ state[c] = "none"
    /\ state' = [state EXCEPT ![c] = "unnamed"]
    /\ UNCHANGED <<owner, said, lane, stopped>>
\* A token of the server's, a whole line.
Name(c, a) ==
    /\ state[c] = "unnamed"
    /\ state' = [state EXCEPT ![c] = "waiting"]
    /\ owner' = [owner EXCEPT ![c] = a]
    /\ lane' = [lane EXCEPT ![a] = Append(@, c)]
    /\ UNCHANGED <<said, stopped>>
\* No such token, no such line: told so. Too long, or too late: ended with no word.
Stranger(c, told) ==
    /\ state[c] = "unnamed"
    /\ state' = [state EXCEPT ![c] = IF Fault = "stranger" THEN "running" ELSE "over"]
    /\ said' = [said EXCEPT ![c] = IF told THEN {"refusal"} ELSE {}]
    /\ UNCHANGED <<owner, lane, stopped>>
\* The loop's: the oldest of an AI that has room. A stopped AI's is refused there and then.
Start(a) ==
    /\ lane[a] /= <<>>
    /\ Fault = "no_width" \/ Cardinality(Busy(a)) < Width
    /\ LET c == Head(lane[a]) IN
       /\ state' = [state EXCEPT ![c] = IF a \in stopped THEN "over" ELSE "deciding"]
       /\ said' = [said EXCEPT ![c] = IF a \in stopped THEN {"refusal"} ELSE {}]
    /\ lane' = [lane EXCEPT ![a] = Tail(@)]
    /\ UNCHANGED <<owner, stopped>>
Refuse(c) ==
    /\ state[c] = "deciding"
    /\ state' = [state EXCEPT ![c] = "over"]
    /\ said' = [said EXCEPT ![c] = {"refusal"}]
    /\ UNCHANGED <<owner, lane, stopped>>
Run(c) ==
    /\ state[c] = "deciding"
    /\ state' = [state EXCEPT ![c] = "running"]
    /\ said' = [said EXCEPT ![c] = {"program"}]
    /\ UNCHANGED <<owner, lane, stopped>>
\* However it ends, it was the program's: no word of the server's follows.
End(c) ==
    /\ state[c] = "running"
    /\ state' = [state EXCEPT ![c] = "over"]
    /\ said' = [said EXCEPT ![c] = IF Fault = "late_word" THEN @ \cup {"refusal"} ELSE @]
    /\ UNCHANGED <<owner, lane, stopped>>
Stop(a) ==
    /\ a \notin stopped
    /\ stopped' = stopped \cup {a}
    /\ state' = [c \in Conns |-> IF c \in Busy(a) /\ Fault /= "stop_leaves" THEN "over" ELSE state[c]]
    /\ UNCHANGED <<owner, said, lane>>
Resume(a) == a \in stopped /\ stopped' = stopped \ {a} /\ UNCHANGED <<state, owner, said, lane>>
Next ==
    \/ \E c \in Conns : Come(c) \/ Refuse(c) \/ Run(c) \/ End(c) \/ (\E told \in BOOLEAN : Stranger(c, told)) \/ (\E a \in Ais : Name(c, a))
    \/ \E a \in Ais : Start(a) \/ Stop(a) \/ Resume(a)
Fair ==
    /\ \A a \in Ais : WF_vars(Start(a))
    /\ \A c \in Conns : WF_vars(Refuse(c) \/ Run(c)) /\ WF_vars(End(c))
Spec == Init /\ [][Next]_vars /\ Fair

TypeOK ==
    /\ \A c \in Conns : state[c] \in {"none", "unnamed", "waiting", "deciding", "running", "over"} /\ owner[c] \in Ais \cup {"nobody"}
    /\ \A a \in Ais : \A i \in 1..Len(lane[a]) : state[lane[a][i]] = "waiting" /\ owner[lane[a][i]] = a
OnlyTheNamedRun == \A c \in Conns : state[c] \in {"waiting", "deciding", "running"} => owner[c] /= "nobody"
AtMostItsWidth == \A a \in Ais : Cardinality(Busy(a)) <= Width
OneVoice == \A c \in Conns : Cardinality(said[c]) <= 1
NoneRunsStopped == \A a \in stopped : Busy(a) = {}
\* One that named itself is refused, served or stopped; another AI's never hold it up.
EachEnds == \A c \in Conns : (state[c] = "waiting") ~> (state[c] = "over")
=============================================================================
