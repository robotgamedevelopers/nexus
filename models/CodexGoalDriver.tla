---------------------------- MODULE CodexGoalDriver ----------------------------
(* The Codex bridge orders goal commands and a person's input. pending includes
   the command on the wire. A root notification after that command was issued
   supersedes its eventual reply. A native turn and an ordinary turn/start are
   alternative ways to deliver one input. *)
EXTENDS Naturals, Sequences

VARIABLES pending, newer, shown, sent, native
vars == <<pending, newer, shown, sent, native>>
Values == {"active", "cleared"}
Init == /\ pending = <<>> /\ newer = FALSE /\ shown = "unknown" /\ sent = <<>> /\ native = "idle"

Offer(v) ==
    /\ v \in Values
    /\ pending' = Append(pending, v)
    /\ sent' = IF pending = <<>> THEN <<v>> ELSE <<>>
    /\ UNCHANGED <<newer, shown, native>>

Notice(v) ==
    /\ v \in Values
    /\ shown' = v /\ newer' = (pending # <<>>)
    /\ sent' = <<>> /\ UNCHANGED <<pending, native>>

Answer(ok) ==
    /\ pending # <<>> /\ UNCHANGED native
    /\ pending' = Tail(pending)
    /\ shown' = IF ok /\ ~newer THEN Head(pending) ELSE shown
    /\ newer' = FALSE
    /\ sent' = IF pending' = <<>> THEN <<>> ELSE <<Head(pending')>>

\* Start is the unsolicited root notification consumed by the idle reader. Finish can cross the
\* next input before the reader has consumed it: the driver has an adopted ID, but Codex refuses it.
NativeStart == /\ native = "idle" /\ native' = "active"
               /\ sent' = <<>> /\ UNCHANGED <<pending, newer, shown>>
NativeFinish == /\ native = "active" /\ native' = "finished"
                /\ sent' = <<>> /\ UNCHANGED <<pending, newer, shown>>

Send == /\ pending = <<>>
        /\ sent' = CASE native = "active" -> <<"steer">>
                     [] native = "finished" -> <<"steer", "start">>
                     [] OTHER -> <<"start">>
        /\ native' = "idle" /\ UNCHANGED <<pending, newer, shown>>

Step(op, v) ==
    CASE op = "reset" -> /\ pending' = <<>> /\ newer' = FALSE /\ shown' = "unknown" /\ sent' = <<>> /\ native' = "idle"
      [] op = "offer" -> Offer(v)
      [] op = "notice" -> Notice(v)
      [] op = "answer" -> Answer(v = "accepted")
      [] op = "native-start" -> NativeStart
      [] op = "native-finish" -> NativeFinish
      [] op = "send" -> Send
      [] OTHER -> FALSE

\* Exhaustive small domain in addition to the real driver traces.
Next == (\E v \in Values : (Len(pending) < 2 /\ Offer(v)) \/ Notice(v))
        \/ (\E ok \in BOOLEAN : Answer(ok)) \/ NativeStart \/ NativeFinish \/ Send
Spec == Init /\ [][Next]_vars
InFlightIsCurrent == newer => pending # <<>>
NoStaleRevival == [][(newer /\ Len(pending') < Len(pending)) => shown' = shown]_vars
DeliveryUsesNativeState == [][ /\ (sent' = <<"steer">> => native = "active")
                              /\ (sent' = <<"steer", "start">> => native = "finished")
                              /\ (sent' = <<"start">> => native = "idle")]_vars
=============================================================================
