-------------------------- MODULE AppPrompt --------------------------
EXTENDS Naturals, Sequences

\* One serial drainer, consecutive command ids, one session. Queue
\* projection is an independent input from the driver, not a claim.
CONSTANT Fault
Empty == [pending |-> <<>>, active |-> 0, retry |-> FALSE, claims |-> <<>>, reports |-> <<>>, queue |-> <<>>]

\* A reopen loses the live claim. After a failed callback the row
\* survives, but the engine must recover it before draining again.
Allowed(s, op) ==
    /\ (op = "claim" => s.active = 0)
    /\ (op = "complete" => s.active # 0 /\ ~s.retry)
    /\ (op = "fail" => s.active # 0)

\* Record the debt once, even if recovery itself fails repeatedly.
Owed(s, op, history) ==
    IF op \in {"fail", "recover"} /\ s.active # 0 /\ ~s.retry
    THEN Append(history, s.active) ELSE history

Step(s, op, id, prompts) ==
    CASE op = "enqueue" -> [s EXCEPT !.pending = Append(@, id)]
      [] op = "claim" ->
           IF s.pending = <<>> THEN s
           ELSE LET i == IF Fault = "newest" THEN s.pending[Len(s.pending)] ELSE Head(s.pending)
                IN [s EXCEPT !.pending = IF Fault = "newest" THEN SubSeq(@, 1, Len(@)-1) ELSE Tail(@),
                             !.active = i, !.claims = Append(@, i)]
      [] op = "complete" -> [s EXCEPT !.active = 0]
      [] op = "fail" -> [s EXCEPT !.retry = TRUE]
      [] op = "recover" ->
           IF s.active = 0 THEN s
           ELSE [s EXCEPT !.active = 0, !.retry = FALSE,
                          !.reports = IF Fault = "silent" THEN @ ELSE Append(@, s.active),
                          !.pending = IF Fault = "replay" THEN <<s.active>> \o @ ELSE @]
      [] op = "publish" ->
           IF Fault = "stale" /\ prompts = <<>> THEN s ELSE [s EXCEPT !.queue = prompts]

VARIABLES state, sent, desired, owed
vars == <<state, sent, desired, owed>>
Init == state = Empty /\ sent = 0 /\ desired = <<>> /\ owed = <<>>

Next ==
    \/ /\ sent < 4
       /\ sent' = sent + 1
       /\ state' = Step(state, "enqueue", sent', <<>>)
       /\ UNCHANGED <<desired, owed>>
    \/ /\ \E op \in {"claim", "complete", "recover", "fail"} :
              /\ Allowed(state, op)
              /\ owed' = Owed(state, op, owed)
              /\ state' = Step(state, op, 0, <<>>)
       /\ UNCHANGED <<sent, desired>>
    \/ /\ desired' \in {<<>>, <<1>>, <<1,2>>, <<2,1>>, <<1,1,2>>}
       /\ state' = Step(state, "publish", 0, desired')
       /\ UNCHANGED <<sent, owed>>

Fifo == \A i \in DOMAIN state.claims : state.claims[i] = i
NoReplay == Len(state.claims) + Len(state.pending) = sent
Projection == state.queue = desired
Accounted == owed = (IF state.retry THEN Append(state.reports, state.active) ELSE state.reports)
Reports == \A i \in DOMAIN state.reports :
    /\ state.reports[i] \in 1..Len(state.claims)
    /\ i > 1 => state.reports[i-1] < state.reports[i]
======================================================================
