----------------------- MODULE HeadsDown -----------------------
EXTENDS Naturals, Sequences
CONSTANT Fault
VARIABLE s

(* One session. Two clock ticks to expiry, at most three numbered prompts.
   After expiry the normal supervisor takes the oldest prompt for a turn.
   A second tick while that driver starts must never produce a second report.
   An episode ends after a stop or expiry, then the next one starts fresh. *)
Initial == [mode |-> "fresh", left |-> 0, queue |-> <<>>, released |-> 0, reports |-> 0]
Init == s = Initial
Enabled(x,a) ==
    CASE a = "arm" -> x.mode \in {"fresh", "hold"}
      [] a = "enqueue" -> x.mode = "hold" /\ Len(x.queue) < 3
      [] a = "tick" -> TRUE
      [] a = "stop" -> x.mode = "hold"
      [] a = "reset" -> x.mode \in {"expired","stopped"}
      [] OTHER -> FALSE
Run(x,a) ==
    CASE a = "reset" -> Initial
      [] a = "arm" -> IF x.mode = "fresh" THEN [x EXCEPT !.mode = "hold", !.left = 2] ELSE x
      [] a = "enqueue" -> [x EXCEPT !.queue = Append(@, Len(@)+1)]
      [] a = "stop" -> [Initial EXCEPT !.mode = "stopped",
                        !.queue = IF Fault = "keep" THEN x.queue ELSE <<>>]
      [] x.left = 2 -> [x EXCEPT !.left = 1]
      [] x.left = 1 -> [x EXCEPT !.mode = "expired", !.left = 0, !.reports = 1,
                       !.released = IF x.queue = <<>> THEN 0 ELSE Head(x.queue),
                       !.queue = IF @ = <<>> THEN <<>> ELSE Tail(@)]
      [] OTHER -> IF x.mode = "expired" /\ Fault = "repeat" THEN [x EXCEPT !.reports = 2] ELSE x
Next == \E a \in {"arm","enqueue","tick","stop","reset"} : Enabled(s,a) /\ s' = Run(s,a)
Spec == Init /\ [][Next]_s
StopClears == s.mode = "stopped" => s.queue = <<>> /\ s.left = 0 /\ s.reports = 0 /\ s.released = 0
OneReport == s.reports = (IF s.mode = "expired" THEN 1 ELSE 0)
Held == s.mode = "hold" => s.left \in 1..2 /\ s.released = 0
================================================================
