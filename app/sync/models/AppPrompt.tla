-------------------------- MODULE AppPrompt --------------------------
EXTENDS Naturals, Sequences

\* One serial drainer, consecutive command ids, one session. Queue
\* projection is an independent input from the driver, not a claim.
CONSTANT Fault
Empty == [pending |-> <<>>, active |-> 0, claims |-> <<>>, reports |-> <<>>, queue |-> <<>>]

Step(s, op, id, prompts) ==
    CASE op = "enqueue" -> [s EXCEPT !.pending = Append(@, id)]
      [] op = "claim" ->
           IF s.pending = <<>> THEN s
           ELSE LET i == IF Fault = "newest" THEN s.pending[Len(s.pending)] ELSE Head(s.pending)
                IN [s EXCEPT !.pending = IF Fault = "newest" THEN SubSeq(@, 1, Len(@)-1) ELSE Tail(@),
                             !.active = i, !.claims = Append(@, i)]
      [] op = "complete" -> [s EXCEPT !.active = 0]
      [] op = "fail" -> s
      [] op = "recover" ->
           IF s.active = 0 THEN s
           ELSE [s EXCEPT !.active = 0, !.reports = Append(@, s.active),
                          !.pending = IF Fault = "replay" THEN <<s.active>> \o @ ELSE @]
      [] op = "publish" ->
           IF Fault = "stale" /\ prompts = <<>> THEN s ELSE [s EXCEPT !.queue = prompts]

VARIABLES state, sent, desired
vars == <<state, sent, desired>>
Init == state = Empty /\ sent = 0 /\ desired = <<>>

Next ==
    \/ /\ sent < 4
       /\ sent' = sent + 1
       /\ state' = Step(state, "enqueue", sent', <<>>)
       /\ UNCHANGED desired
    \/ /\ \E op \in {"claim", "complete", "recover", "fail"} :
              /\ (op = "claim") => (state.active = 0)
              /\ state' = Step(state, op, 0, <<>>)
       /\ UNCHANGED <<sent, desired>>
    \/ /\ desired' \in {<<>>, <<1>>, <<1,2>>, <<2,1>>, <<1,1,2>>}
       /\ state' = Step(state, "publish", 0, desired')
       /\ UNCHANGED sent

Fifo == \A i \in DOMAIN state.claims : state.claims[i] = i
NoReplay == Len(state.claims) + Len(state.pending) = sent
Projection == state.queue = desired
Reports == \A i \in DOMAIN state.reports :
    /\ state.reports[i] \in 1..Len(state.claims)
    /\ i > 1 => state.reports[i-1] < state.reports[i]
======================================================================
