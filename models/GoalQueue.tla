--------------------------- MODULE GoalQueue ---------------------------
EXTENDS Naturals, Sequences, TLC

(***************************************************************************)
(* A bounded window on a working supervisor. Identical "/goal clear" text  *)
(* enters as a person's native command or as literal text. The oracle uses *)
(* its origin, never its spelling. A group is the original prompts sharing *)
(* one driver message. A turn can give untaken steers back ahead of the    *)
(* send queue. An explicit take or a successful steering turn can arm a join. *)
(* Cap counts original inputs per episode. The next episode starts on idle. *)
(***************************************************************************)
CONSTANTS Cap, Fault
VARIABLE s

Lit == <<"literal">>
Goal == <<"goal">>
Interrupted == <<"interrupted">>
Initial == [waiting |-> <<>>, queued |-> <<>>, written |-> <<>>, opened |-> <<Lit>>,
            joining |-> FALSE, stopping |-> FALSE, issued |-> 0, expectedGoals |-> 0, wire |-> <<>>]
Init == s = Initial
Wire(k, g) == <<[kind |-> k, group |-> g]>>
One(k, n) == [op |-> k, arg |-> n]
Kinds == {"wait", "queue", "steer"}

Enabled(x, a) ==
   CASE a.op \in Kinds -> /\ x.issued < Cap /\ x.opened # <<>> /\ a.arg \in 0..1
     [] a.op = "take" -> x.opened # <<>> /\ x.queued # <<>> /\ ~x.stopping
     [] a.op = "done" -> x.opened # <<>> /\ a.arg \in 0..(2^Len(x.written)-1)
     [] a.op = "cold" -> x.opened # <<>>
     [] a.op = "swap" -> TRUE
     [] a.op = "reset" -> x.opened = <<>>
     [] OTHER -> FALSE

GoalCount(gs) == Len(SelectSeq(gs, LAMBDA group : group = Goal))

Add(x, k, g) ==
    LET z == [x EXCEPT !.issued = @ + 1, !.expectedGoals = @ + GoalCount(<<g>>), !.wire = <<>>]
    IN CASE k = "wait" \/ (k = "steer" /\ x.stopping) -> [z EXCEPT !.waiting = Append(@, g)]
         [] k = "queue" -> [z EXCEPT !.queued = Append(@, g)]
         [] OTHER       -> [z EXCEPT !.written = Append(@, g), !.wire = Wire("steer",g)]

(* The leading literal run can join. A command occupies one message. *)
Count(q, join) ==
    IF ~join \/ Head(q) = Goal THEN 1
    ELSE IF Fault = "flatten" THEN Len(q)
    ELSE LET ends == {i \in 1..Len(q) : q[i] = Goal}
         IN IF ends = {} THEN Len(q) ELSE (CHOOSE i \in ends : \A j \in ends : i <= j) - 1
Prefix(q,n) == [i \in 1..n |-> q[i][1]]
Rest(q,n) == SubSeq(q,n+1,Len(q))

Take(x) ==
    IF x.waiting # <<>> THEN [x EXCEPT !.joining = TRUE, !.stopping = TRUE, !.wire = <<>>]
    ELSE LET n == Count(x.queued,TRUE)
             g == Prefix(x.queued,n)
             left == Rest(x.queued,n)
         IN [x EXCEPT !.queued = left, !.joining = left # <<>>,
                !.written = Append(@, g), !.wire = Wire("steer",g)]

Finish(x, mask) ==
    LET held == SelectSeq([i \in DOMAIN x.written |-> i],
                          LAMBDA j : (mask \div 2^(j-1)) % 2 = 0)
        returned == [i \in DOMAIN held |-> x.written[held[i]]]
        w == (IF Fault = "unmarkReturn" THEN [i \in DOMAIN returned |->
                 IF returned[i] = Goal THEN Lit ELSE returned[i]] ELSE returned) \o x.waiting
        consumedGoals == GoalCount(x.written) - GoalCount(returned)
        (* This walk advertises steering and completes with Ok. As in
           Supervisor::message, arm the join before close serves waiting
           prompts. Stopping can retain an explicit join but cannot arm one. *)
        join == x.joining \/ (Fault # "explicitOnly" /\ ~x.stopping /\ Len(x.queued) > 1)
        z == [x EXCEPT !.written = <<>>, !.waiting = w, !.stopping = FALSE, !.wire = <<>>,
                       !.joining = join,
                       !.expectedGoals = @ - GoalCount(x.opened) - consumedGoals]
    IN IF w # <<>> THEN [z EXCEPT !.opened = <<Head(w)>>, !.waiting = Tail(w),
                                   !.wire = Wire("send",Head(w))]
       ELSE IF x.queued # <<>> THEN
            LET n == Count(x.queued,join)
                g == Prefix(x.queued,n)
                left == Rest(x.queued,n)
            IN [z EXCEPT !.opened = <<g>>, !.queued = left, !.joining = @ /\ left # <<>>,
                         !.wire = Wire("send",g)]
       ELSE [z EXCEPT !.opened = <<>>, !.joining = FALSE]

Run(x,a) ==
    CASE a.op \in Kinds -> Add(x,a.op,IF a.arg = 1 THEN Goal ELSE Lit)
      [] a.op = "take" -> Take(x)
      [] a.op = "done" -> Finish(x,a.arg)
      [] a.op = "cold" -> [x EXCEPT !.opened = <<Interrupted>>, !.written = <<>>,
                            !.joining = FALSE, !.stopping = FALSE, !.wire = Wire("send",Interrupted),
                            !.expectedGoals = @ - GoalCount(x.opened) - GoalCount(x.written)]
      [] a.op = "swap" -> [x EXCEPT !.wire = <<>>]
      [] OTHER -> [Initial EXCEPT !.wire = Wire("send",Lit)]

Actions == {One(k,n) : k \in Kinds, n \in 0..1}
           \cup {One(k,0) : k \in {"take","swap","cold","reset"}}
           \cup {One("done",n) : n \in 0..(2^Cap-1)}
Next == \E a \in Actions : Enabled(s,a) /\ s' = Run(s,a)
Spec == Init /\ [][Next]_s

(* Arrival, completion, harness acknowledgement and cut independently account
   for outstanding explicit commands. An untaken steer still has an owner. *)
GoalsAccounted == s.expectedGoals = GoalCount(s.queued) + GoalCount(s.waiting) +
                                     GoalCount(s.written) + GoalCount(s.opened)
AtomicGoal == \A gs \in {s.waiting, s.queued, s.written, s.opened} :
                \A i \in DOMAIN gs : \A j \in DOMAIN gs[i] : gs[i][j] = "goal" => gs[i] = Goal
=============================================================================
