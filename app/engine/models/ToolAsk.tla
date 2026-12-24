------------------------------- MODULE ToolAsk -------------------------------
\* The asks an AI's nexus_ask_secret waits for (app/engine/tool_asks.h ToolAsks), one session's: v1.0.80's
\* models/RpcAskSecret.tla, without its features line, which v2 has no use for (the server and the tool are one program).
\*
\* A call that is refused (malformed, no turn open, another ask open) changes nothing: it is no step here. What the
\* person's card does is app/signin/models/Secrets.tla's: here an answer comes at any time, or never.
EXTENDS Naturals, FiniteSets

CONSTANTS MaxAsk, MaxTurns, Bug     \* Bug: "none", or the fault a witness plants

VARIABLES turn, turns,      \* a turn is open; how many have been
          asks,             \* the last ask's number
          asking,           \* the ask the tool waits for, 0 for none
          held,             \* the asks the person has not answered yet
          got,              \* <<the answer's ask, the ask it resolved>>
          dropped           \* the asks that heard "refused: cancelled" at their turn's end
vars == <<turn, turns, asks, asking, held, got, dropped>>

TypeOK ==
    /\ turn \in BOOLEAN /\ turns \in 0..MaxTurns /\ asks \in 0..MaxAsk /\ asking \in 0..asks
    /\ held \subseteq 1..asks /\ got \subseteq (1..asks) \X (1..asks) /\ dropped \subseteq 1..asks

Init == turn = FALSE /\ turns = 0 /\ asks = 0 /\ asking = 0 /\ held = {} /\ got = {} /\ dropped = {}

Open ==
    /\ ~turn /\ turns < MaxTurns
    /\ turn' = TRUE /\ turns' = turns + 1
    /\ UNCHANGED <<asks, asking, held, got, dropped>>

Close ==
    /\ turn
    /\ turn' = FALSE
    /\ IF asking # 0 /\ Bug # "kept_at_end"
       THEN dropped' = dropped \cup {asking} /\ asking' = 0
       ELSE UNCHANGED <<dropped, asking>>
    /\ UNCHANGED <<turns, asks, held, got>>

Ask ==
    /\ turn /\ asking = 0 /\ asks < MaxAsk
    /\ asks' = asks + 1 /\ asking' = asks + 1 /\ held' = held \cup {asks + 1}
    /\ UNCHANGED <<turn, turns, got, dropped>>

Answer(n) ==
    /\ n \in held
    /\ held' = held \ {n}
    /\ IF asking # 0 /\ (asking = n \/ Bug = "any_answer")
       THEN got' = got \cup {<<n, asking>>} /\ asking' = 0
       ELSE UNCHANGED <<got, asking>>
    /\ UNCHANGED <<turn, turns, asks, dropped>>

Next == Open \/ Close \/ Ask \/ \E n \in 1..MaxAsk : Answer(n)
Spec == Init /\ [][Next]_vars

\* An ask is open only inside an open turn.
OpenInTurn == asking # 0 => turn
\* An answer resolves only its own ask.
AnswerOwnAsk == \A p \in got : p[1] = p[2]
\* An ask resolves once: by its answer or by its turn's end, never both.
ResolvedOnce == /\ {p[2] : p \in got} \cap dropped = {}
                /\ asking \notin ({p[2] : p \in got} \cup dropped)
=============================================================================
