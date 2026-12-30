---------------------------- MODULE HarnessSteers ----------------------------
(***************************************************************************)
(* Another AI's messages written into a turn of Codex, Grok or Muse, and   *)
(* the turn's end (app/drivers/harness_own_turn.cpp take_call_answer and   *)
(* settle_turn_end; give_back.h; the session manager's queue). As v1's rpc *)
(* driver (drivers/rpc/nexus_rpc/driver.py steered_end, models/            *)
(* TurnStop.tla): the harness answers every steer, taken or refused; it    *)
(* refuses one that comes when its turn is over; and the turn is over for  *)
(* nexus only when every answer is read.                                   *)
(*                                                                         *)
(* pipe is what the harness has written and nexus has not read: the end of *)
(* its turn, and the answers, in order.                                    *)
(*                                                                         *)
(* Kept out: whose words a steer is (give_back.h, crossings_test.cpp), the *)
(* person's stop, and a driver that ends (cut with its turn, as v1).       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS MaxMail, Fault

VARIABLES
    n,        \* messages that have come, 1..n
    k,        \* turns opened; the last is open while open
    open,     \* nexus's turn is open
    ends,     \* the turn's end is read and waits for answers (held_end_)
    runs,     \* the harness runs turn k
    flight,   \* messages written into turn k whose answer nexus has not read (steer_texts_)
    due,      \* of those, the ones the harness has not answered
    back,     \* messages refused, to be given back at the turn's end (refused_untaken_)
    waits,    \* messages that came when the harness's turn was over: never written into it (pending_steers)
    queue,    \* the session's queue
    pipe,     \* lines written and not read: <<"end", k>>, <<"yes", m>>, <<"no", m>>
    given,    \* history: how often the harness took each message in, as a steer or as a prompt
    unsure,   \* history: messages given back because no answer came in time
    hurt      \* history: a turn was closed by something that was not its own end

vars == <<n, k, open, ends, runs, flight, due, back, waits, queue, pipe, given, unsure, hurt>>

Mail == 1..MaxMail

Init ==
    /\ n = 0 /\ k = 1 /\ open = TRUE /\ ends = FALSE /\ runs = TRUE
    /\ flight = {} /\ due = {} /\ back = {} /\ waits = <<>> /\ queue = <<>> /\ pipe = <<>>
    /\ given = [m \in Mail |-> 0] /\ unsure = {} /\ hurt = FALSE

\* A message is the next turn's prompt; the harness has it with the prompt.
OpenWith(q) ==
    IF q = <<>>
    THEN /\ open' = FALSE /\ queue' = <<>> /\ UNCHANGED <<k, runs, given>>
    ELSE /\ open' = TRUE /\ queue' = Tail(q) /\ k' = k + 1 /\ runs' = TRUE
         /\ given' = [given EXCEPT ![Head(q)] = @ + 1]

RECURSIVE Sorted(_)
Sorted(s) == IF s = {} THEN <<>> ELSE LET m == CHOOSE x \in s : \A y \in s : x <= y IN <<m>> \o Sorted(s \ {m})

\* The turn closes: what was refused goes first, in the order it was sent, whichever was refused first (take_untaken_steers);
\* then what was never written, then the queue.
Close(b) == ends' = FALSE /\ back' = {} /\ waits' = <<>> /\ OpenWith(Sorted(b) \o waits \o queue)

MailComes ==
    /\ n < MaxMail /\ n' = n + 1
    /\ UNCHANGED <<ends, pipe, unsure, hurt, back>>
    /\ IF open /\ ends
       THEN waits' = Append(waits, n + 1) /\ UNCHANGED <<flight, due, k, open, runs, queue, given>>
       ELSE /\ UNCHANGED waits
            /\ IF open
               THEN flight' = flight \cup {n + 1} /\ due' = due \cup {n + 1} /\ UNCHANGED <<k, open, runs, queue, given>>
               ELSE OpenWith(<<n + 1>>) /\ UNCHANGED <<flight, due>>

HarnessTakes(m) ==
    /\ m \in due /\ runs
    /\ due' = due \ {m} /\ pipe' = Append(pipe, <<"yes", m>>) /\ given' = [given EXCEPT ![m] = @ + 1]
    /\ UNCHANGED <<n, k, open, ends, runs, flight, back, waits, queue, unsure, hurt>>

HarnessRefuses(m) ==
    /\ m \in due
    /\ due' = due \ {m} /\ pipe' = Append(pipe, <<"no", m>>)
    /\ UNCHANGED <<n, k, open, ends, runs, flight, back, waits, queue, given, unsure, hurt>>

HarnessEnds ==
    /\ runs /\ runs' = FALSE /\ pipe' = Append(pipe, <<"end", k>>)
    /\ UNCHANGED <<n, k, open, ends, flight, due, back, waits, queue, given, unsure, hurt>>

ReadEnd ==
    /\ pipe # <<>> /\ Head(pipe)[1] = "end" /\ pipe' = Tail(pipe)
    /\ UNCHANGED <<n, flight, due, unsure, hurt>>
    /\ IF flight = {} \/ Fault \in {"endsatonce", "refusalfails"}
       THEN Close(back)
       ELSE ends' = TRUE /\ UNCHANGED <<k, open, runs, back, waits, queue, given>>

ReadAnswer ==
    /\ pipe # <<>> /\ Head(pipe)[1] \in {"yes", "no"} /\ pipe' = Tail(pipe)
    /\ LET m == Head(pipe)[2]
           b == IF Head(pipe)[1] = "no" /\ m \in flight /\ Fault # "endsatonce" THEN back \cup {m} ELSE back IN
       /\ flight' = flight \ {m}
       /\ UNCHANGED <<n, due, unsure>>
       /\ IF ends /\ flight' = {}
          THEN Close(b) /\ UNCHANGED hurt
          ELSE IF Fault = "refusalfails" /\ Head(pipe)[1] = "no" /\ open
          THEN hurt' = TRUE /\ Close(b)
          ELSE back' = b /\ UNCHANGED <<k, open, ends, runs, waits, queue, given, hurt>>

\* No answer in time (kClaudeSteerAckTimeoutMs): what is not answered goes back too. The harness may have it.
GiveUp ==
    /\ ends /\ flight # {}
    /\ unsure' = unsure \cup flight /\ flight' = {}
    /\ Close(back \cup flight)
    /\ UNCHANGED <<n, due, pipe, hurt>>

Next == \/ MailComes \/ HarnessEnds \/ ReadEnd \/ ReadAnswer \/ GiveUp
        \/ \E m \in Mail : HarnessTakes(m) \/ HarnessRefuses(m)

Spec == Init /\ [][Next]_vars

InSeq(m, s) == \E i \in 1..Len(s) : s[i] = m

TypeOK ==
    /\ n \in 0..MaxMail /\ flight \subseteq 1..n /\ due \subseteq 1..n
    /\ open \in BOOLEAN /\ ends \in BOOLEAN /\ runs \in BOOLEAN

\* A message is with the harness, on its way, or waits for a turn: never gone.
NothingLost == \A m \in 1..n : given[m] > 0 \/ m \in flight \/ m \in back \/ InSeq(m, waits) \/ InSeq(m, queue)
\* And given once, but for one the harness did not answer in time.
GivenOnce == \A m \in Mail : given[m] <= (IF m \in unsure THEN 2 ELSE 1)
\* An answer to a steer ends no turn but the one whose end waits for it.
NoTurnHurt == ~hurt
\* Nothing waits at rest.
RestIsEmpty == ~open => queue = <<>> /\ back = {} /\ waits = <<>> /\ flight = {}
EndWaitsForAnswers == ends => open /\ ~runs /\ flight # {}
=============================================================================
