----------------------- MODULE HeadsDown -----------------------
EXTENDS Naturals, Sequences
CONSTANT Fault
VARIABLE s

(* One hold on one session, starting either stopped or running. Numbers
   identify prompts in typing order. A minute is a wall-clock increment.
   A crash is the cut between two durable commits. Recovery reconstructs
   the timer from the applied key and its absolute deadline. A tick while
   down is represented by a crash immediately followed by that tick.

   The idle path joins the queued prompts in the same commit as the report.
   When a driver is busy, the report and the ended marker still commit
   together. The FIFO then waits for the next opportunity to start a turn.
   These two paths have the same observable ordering. *)

Initial == [phase |-> "fresh", wall |-> 0, deadline |-> 0, marker |-> 0,
            stopped |-> FALSE, typed |-> 0, queue |-> <<>>, released |-> <<>>,
            reports |-> 0, ordered |-> TRUE, last |-> "reset"]
Init == s = Initial
Prompts(x) == [i \in 1..x.typed |-> i]
Pending(x) == x.phase \in {"hold", "ready"}

Arm(x) == [x EXCEPT !.phase = "hold", !.deadline = x.wall + 2, !.marker = 1]
TypePrompt(x) ==
    [x EXCEPT !.typed = @ + 1, !.queue = Append(@, x.typed + 1),
              !.stopped = IF Fault = "wake" THEN FALSE ELSE @]

Stop(x) ==
    [x EXCEPT !.stopped = TRUE, !.deadline = 0,
              !.phase = IF @ = "fresh" THEN "fresh" ELSE "cancelled",
              !.marker = IF @ = 0 THEN 0 ELSE 2,
              !.queue = IF Fault = "keep" THEN @ ELSE <<>>]

\* A report count is the number of durable report lines for this hold.
\* With a missing end marker a restart will rediscover the old armed key.
Report(x) ==
    [x EXCEPT !.reports = @ + 1, !.phase = "ready",
              !.marker = IF Fault = "repeat" THEN @ ELSE 2,
              !.deadline = IF Fault = "repeat" THEN @ ELSE 0]

Release(x) ==
    [x EXCEPT !.phase = "done", !.queue = <<>>,
              !.stopped = x.stopped /\ x.queue = <<>>,
              !.released = x.queue,
              !.ordered = x.queue = <<>> \/ x.reports > 0]

Expire(x,busy) ==
    IF busy /\ x.queue # <<>> THEN Report(x)
    ELSE IF Fault = "late" /\ x.queue # <<>>
         THEN [Report(Release(x)) EXCEPT !.phase = "done"]
         ELSE Release(Report(x))

Tick(x,busy) ==
    IF x.phase # "hold" THEN x
    ELSE LET y == [x EXCEPT !.wall = @ + 1] IN
         IF y.wall >= y.deadline THEN Expire(y,busy)
         ELSE IF Fault = "early" THEN [y EXCEPT !.released = x.queue]
              ELSE y

Recover(x) ==
    IF x.marker # 1 THEN x
    ELSE IF x.wall >= x.deadline THEN Expire(x,FALSE)
         ELSE [x EXCEPT !.phase = "hold"]

Enabled(x,a) ==
    CASE a = "arm" -> x.phase = "fresh"
      [] a = "enqueue" -> x.phase = "hold" /\ x.typed < 3
      [] a = "stop" -> x.phase = "fresh" \/ Pending(x)
      [] a = "off" -> x.phase = "hold"
      [] a = "busyTick" -> x.phase = "hold" /\ x.wall + 1 >= x.deadline
      [] a = "release" -> x.phase = "ready" /\ Fault # "stuck"
      [] OTHER -> a \in {"tick","swap","crash","reset"}

Run(x,a) ==
    LET y == CASE a = "reset" -> Initial
               [] a = "arm" -> Arm(x)
               [] a = "enqueue" -> TypePrompt(x)
               [] a = "stop" -> Stop(x)
               [] a = "off" -> Expire(x,FALSE)
               [] a = "release" -> Release(x)
               [] a = "swap" -> IF Fault = "forget" THEN [x EXCEPT !.queue = <<>>] ELSE x
               [] a = "crash" -> Recover(x)
               [] OTHER -> Tick(x,a = "busyTick")
    IN [y EXCEPT !.last = a]

\* Reset only separates independent code traces. It cannot discharge a
\* pending request in the spec. A due tick and a driver becoming available
\* have weak fairness. No assumption obliges the person to type or stop.
Act(a) == Enabled(s,a) /\ s' = Run(s,a)
Next == \E a \in {"arm","enqueue","stop","off","tick","busyTick","release","swap","crash"} : Act(a)
Clock == s.phase = "hold" /\ (Act("tick") \/ Act("busyTick"))
Spec == Init /\ [][Next]_s /\ WF_s(Clock) /\ WF_s(Act("release"))

Hold == s.phase = "hold" =>
    /\ s.marker = 1 /\ s.wall < s.deadline
    /\ s.queue = Prompts(s) /\ s.released = <<>> /\ s.reports = 0
StopClears == s.phase = "cancelled" =>
    /\ s.stopped /\ s.marker = 2 /\ s.deadline = 0
    /\ s.queue = <<>> /\ s.released = <<>>
HeldTypingKeepsStop == [][s'.last = "enqueue" => s'.stopped = s.stopped]_s
OneReport ==
    /\ s.reports <= 1
    /\ s.phase \in {"ready","done"} => s.reports = 1
Order ==
    /\ s.ordered
    /\ s.phase = "done" => s.released = Prompts(s) /\ s.queue = <<>>
    /\ s.phase = "ready" => s.queue = Prompts(s) /\ s.released = <<>>
SwapCarries == [][s'.last = "swap" => s' = [s EXCEPT !.last = "swap"]]_s
Progress == Pending(s) ~> (s.phase \in {"done","cancelled"})
================================================================
