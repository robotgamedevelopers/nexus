-------------------------- MODULE AppUnsentFileTrace --------------------------
(* Trace validation of AppUnsentFile over the real WindowSync, ServerSync and Store (app/sync/tests/unsent_file_walk.cpp).
   The walk gives commands, writes the file or cannot, loses answers, renews the link, ends the window and starts the
   next from the file or from the one before it, and after each step pumps both ends until the link is quiet; it gates
   the commands as engine.cpp gate_commands does. It records the code's own state: the lineage (numbered as first seen),
   the last number, the commands unanswered, what the file has, and how often the server ran each command.

   At a quiet link AppUnsentFile's Send and Hear are done, so its steps fold into those below, and each record keeps:
     Once      no command ran twice;
     Own       a command that is answered ran (one answered as another's would not have);
     NotStuck  where the file cannot be written, a command waits only behind one whose answer was lost. *)
EXTENDS Sequences, Integers, FiniteSets, TLC, AppUnsentFileTraceData

VARIABLES cursor, ok

vars == <<cursor, ok>>

Range(s) == {s[i] : i \in DOMAIN s}

Quiet(r) ==
    /\ \A p \in 1..r.pressed : r.ran[p] <= 1
    /\ \A p \in 1..r.pressed : (p \notin Range(r.pend) /\ p \notin r.lost) => r.ran[p] = 1
    /\ (r.broken /\ r.pend # <<>>) => r.unheard
    /\ ~r.kept => r.file.line # r.line

(* The lineage changes where a window leaves the file, with nothing unheard before it, and to one never used. *)
SameLine(p, r) ==
    \/ r.line = p.line /\ r.lines = p.lines /\ r.kept = p.kept
    \/ /\ r.line = p.lines + 1 /\ r.lines = p.lines + 1
       /\ p.kept /\ ~r.kept /\ r.broken

Same(p, r) == r.file = p.file /\ r.lost = p.lost /\ r.pressed = p.pressed /\ r.last = p.last /\ r.broken = p.broken

Step(p, r) ==
    CASE r.op = "start" -> r.pressed = 0 /\ r.pend = <<>> /\ r.file.line = 0
      [] r.op = "press" -> /\ r.pressed = p.pressed + 1 /\ r.last = p.last + 1
                           /\ r.file = p.file /\ r.lost = p.lost /\ r.broken = p.broken /\ SameLine(p, r)
      [] r.op = "save" -> /\ ~p.broken /\ r.line = p.line /\ r.kept = p.kept /\ r.last = p.last /\ r.pressed = p.pressed
                          /\ r.lost = p.lost
                          /\ r.file = IF p.kept THEN [line |-> p.line, last |-> p.last, pend |-> p.pend]
                                      ELSE [line |-> 0, last |-> 0, pend |-> <<>>]
      [] r.op = "break" -> /\ ~p.broken /\ r.broken /\ r.file = p.file /\ r.lost = p.lost /\ r.last = p.last
                           /\ r.pressed = p.pressed /\ SameLine(p, r)
      [] r.op = "mend" -> p.broken /\ ~r.broken /\ r.file = p.file /\ r.last = p.last /\ r.line = p.line /\ r.kept = p.kept
      [] r.op = "relink" -> Same(p, r) /\ SameLine(p, r) /\ ~r.unheard
      [] r.op = "crash" -> /\ r.file = p.file /\ r.broken = p.broken /\ r.pressed = p.pressed
                           /\ IF p.file.line = 0 THEN r.line = p.lines + 1 /\ r.last = 0
                              ELSE r.line = p.file.line /\ r.last = p.file.last
      [] r.op = "takeover" -> /\ r.last = p.last /\ r.pressed = p.pressed /\ r.lost = p.lost /\ r.broken = p.broken
                              /\ (r.line = p.line /\ (p.kept => ~p.broken)) \/ (r.line > p.lines /\ p.broken)
      [] OTHER -> FALSE

Init == cursor = 1 /\ ok = (Trace[1].op = "start" /\ Quiet(Trace[1]))

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ ok' = (ok /\ Step(Trace[cursor], Trace[cursor + 1]) /\ Quiet(Trace[cursor + 1]))
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches == ok
=============================================================================
