--------------------------- MODULE ClientConfig ---------------------------
\* A client's complete ui-layer.json replacements (policy/native/src/lib.rs).
\* Two accepted values and one that the window refuses. A template may have
\* read the old settings before an intervening edit. A successful replacement
\* goes on the undo stack exactly once. Only successful publications are
\* modeled here. The relay and the two files' crash behavior are separate.
EXTENDS Naturals, Sequences

CONSTANT Fault
VARIABLES current, history, accepted, previous, op, stale
vars == <<current, history, accepted, previous, op, stale>>
Good == {0, 1}
Init == /\ current = 0 /\ history = <<>>
        /\ accepted = TRUE /\ previous = 0 /\ op = "start" /\ stale = FALSE

Request(kind, value, expected) ==
    LET outOfDate == expected # current
        publish == /\ (kind = "apply" \/ Fault = "check-writes")
                   /\ (value \in Good \/ Fault = "skip-validator")
                   /\ (~outOfDate \/ Fault = "ignore-base")
    IN /\ Len(history) < 3
       /\ op' = kind /\ previous' = current /\ stale' = outOfDate
       /\ accepted' = publish
       /\ current' = IF publish THEN value ELSE current
       /\ history' = IF publish THEN <<current>> \o history ELSE history

Undo == /\ history # <<>>
        /\ current' = Head(history)
        /\ history' = Tail(history)
        /\ previous' = current /\ op' = "undo"
        /\ stale' = FALSE /\ accepted' = TRUE

Next == \/ \E k \in {"check", "apply"}, v \in {0, 1, 2}, e \in Good : Request(k, v, e)
        \/ Undo
Spec == Init /\ [][Next]_vars
Valid == current \in Good
CheckOnly == op = "check" => ~accepted /\ current = previous
Fresh == stale => ~accepted /\ current = previous
UndoRestores == [][op' = "undo" /\ vars' # vars => current' = Head(history)]_vars
=============================================================================
