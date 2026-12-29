---------------------------- MODULE AppUnsentFile ----------------------------
(* The window's file of its commands, and a window that cannot write it: app/sync/window_sync.cpp flush_pending_commands,
   allow_checkpointed_commands, leave_checkpoint, on_link_reconnected, restore_handover; app/engine/engine.cpp
   gate_commands, checkpoint_composers, save_handover, open; app/engine/composer_checkpoint.h; and the server's record of
   each lineage, app/sync/server_sync.cpp enter_epoch_unlocked, apply_watermark_unlocked, write_dedup_unlocked.

   A command has a number in its window's lineage (client_epoch). The server runs a lineage's numbers once each, in order,
   and answers one it has had with what it said then. So a window that starts from a file must find in it every number its
   lineage gave out: a command is sent only once the file has it (kept). Where the file cannot be written (broken) that
   would hold every command back for ever. The window then leaves it: once every command that the server may have run, or that the file has, is
   answered, it takes a lineage that no file has, and what it sends is in none until the file
   can be written again (Rejoin). A write that says it failed but replaced the file is a write: the writer reads it back.

   A window may end at any time (Crash) and the next starts from the file as it is, or hand over to the next (TakeOver);
   answers may be lost with their link (Relink).

   Properties:
     Once      no command runs twice;
     Own       no command is answered as one before it that had its number (such a prompt would be lost unsaid);
     NotStuck  a command that waits can go on: something can be sent, heard, saved or left.

   Fault selects a broken variant the witnesses must refuse:
     "wait"      the file is never left (NotStuck): what v2 did;
     "sameline"  the window sends on under the lineage the file has (Own);
     "unheard"   it leaves with a command unanswered that the server may have run (Once);
     "infile"    it leaves with a command unsent that the file has (Once);
     "tellfile"  once it can write again, the file is given a lineage whose commands do not wait for it (Own);
     "handsold"  a window hands over under a lineage whose file does not know what was answered (Once). *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS MaxPress, MaxLines, MaxBreaks, Fault

VARIABLES line, last, pend, kept, floor, broken, file, srv, ran, pressed, lines, breaks, crossed

vars == <<line, last, pend, kept, floor, broken, file, srv, ran, pressed, lines, breaks, crossed>>

Presses == 1..MaxPress
None == [line |-> 0, last |-> 0, floor |-> 0, pend |-> <<>>]
NoRecord == [last |-> 0, drained |-> 0, by |-> <<>>]

TypeOK ==
    /\ line \in 1..MaxLines /\ lines \in 1..MaxLines /\ last \in 0..MaxPress
    /\ pend \in Seq([n: Presses, p: Presses, out: BOOLEAN, ever: BOOLEAN])
    /\ kept \in BOOLEAN /\ floor \in 0..MaxPress /\ broken \in BOOLEAN /\ crossed \in BOOLEAN
    /\ ran \in [Presses -> 0..2] /\ pressed \in 0..MaxPress /\ breaks \in 0..MaxBreaks

Init ==
    /\ line = 1 /\ lines = 1 /\ last = 0 /\ pend = <<>> /\ kept = TRUE /\ floor = 0 /\ broken = FALSE
    /\ file = None
    /\ srv = [l \in 1..MaxLines |-> NoRecord]
    /\ ran = [p \in Presses |-> 0] /\ pressed = 0 /\ breaks = 0 /\ crossed = FALSE

Max(a, b) == IF a > b THEN a ELSE b
Min(a, b) == IF a < b THEN a ELSE b

(* Every number below the lowest unanswered one has its answer. *)
Acked == IF pend = <<>> THEN last ELSE pend[1].n - 1
FileLast == IF file.line = line THEN file.last ELSE 0
(* What the window tells the server was answered: no more than the file knows, where one is kept. *)
Floor == IF kept THEN Min(Acked, floor) ELSE Acked
(* Unanswered commands that must be answered under their own lineage: the server may have run them, or the file has them
   and the next to start from it sends them. *)
Tied(i) == pend[i].ever \/ pend[i].n <= FileLast

Press ==
    /\ pressed < MaxPress
    /\ pressed' = pressed + 1 /\ last' = last + 1
    /\ pend' = Append(pend, [n |-> last + 1, p |-> pressed + 1, out |-> FALSE, ever |-> FALSE])
    /\ UNCHANGED <<line, kept, floor, broken, file, srv, ran, lines, breaks, crossed>>

(* The lowest command not out goes, after a hello that says what was answered; the server judges it at once. When it runs
   one it writes this lineage's record, and drops any other whose every answer was reported. *)
Lowest(i) == ~pend[i].out /\ \A k \in 1..(i - 1) : pend[k].out
MaySend(i) == ~kept \/ pend[i].n <= FileLast \/ (broken /\ pend[i].ever)

Send ==
    \E i \in DOMAIN pend :
        /\ Lowest(i) /\ MaySend(i)
        /\ LET c == pend[i]
               old == srv[line]
               at == Max(old.last, Floor)
               runs == c.n = at + 1
               by == [n \in 1..Max(at, c.n) |-> IF n = c.n /\ runs THEN c.p ELSE IF n \in DOMAIN old.by THEN old.by[n] ELSE 0]
               rec == [last |-> Max(at, c.n), drained |-> Max(old.drained, Floor), by |-> by]
           IN /\ ran' = [ran EXCEPT ![c.p] = IF runs THEN Min(@ + 1, 2) ELSE @]
              /\ crossed' = (crossed \/ (~runs /\ by[c.n] # c.p))
              /\ srv' = [l \in DOMAIN srv |->
                            IF l = line THEN rec
                            ELSE IF runs /\ srv[l].drained >= srv[l].last THEN NoRecord ELSE srv[l]]
        /\ pend' = [pend EXCEPT ![i].out = TRUE, ![i].ever = TRUE]
    /\ UNCHANGED <<line, last, kept, floor, broken, file, pressed, lines, breaks>>

(* A hello, or the watermark by itself, says what was answered: the server need not keep it. *)
Report ==
    /\ srv[line].drained < Floor
    /\ srv' = [srv EXCEPT ![line].last = Max(@, Floor), ![line].drained = Floor,
                          ![line].by = [n \in 1..Max(srv[line].last, Floor) |-> IF n \in DOMAIN @ THEN @[n] ELSE 0]]
    /\ UNCHANGED <<line, last, pend, kept, floor, broken, file, ran, pressed, lines, breaks, crossed>>

Hear ==
    \E i \in DOMAIN pend :
        /\ pend[i].out
        /\ pend' = SubSeq(pend, 1, i - 1) \o SubSeq(pend, i + 1, Len(pend))
    /\ UNCHANGED <<line, last, kept, floor, broken, file, srv, ran, pressed, lines, breaks, crossed>>

(* The link ends with its answers; what is unanswered goes again. *)
Relink ==
    /\ \E i \in DOMAIN pend : pend[i].out
    /\ pend' = [i \in DOMAIN pend |-> [pend[i] EXCEPT !.out = FALSE]]
    /\ UNCHANGED <<line, last, kept, floor, broken, file, srv, ran, pressed, lines, breaks, crossed>>

Snapshot == [line |-> line, last |-> last, floor |-> Acked, pend |-> [i \in DOMAIN pend |-> [n |-> pend[i].n, p |-> pend[i].p]]]

Save ==
    /\ ~broken
    /\ file' = IF kept \/ Fault = "tellfile" THEN Snapshot ELSE None
    /\ file' # file
    /\ floor' = IF kept THEN Acked ELSE floor
    /\ UNCHANGED <<line, last, pend, kept, broken, srv, ran, pressed, lines, breaks, crossed>>

Break == /\ ~broken /\ breaks < MaxBreaks /\ broken' = TRUE /\ breaks' = breaks + 1
         /\ UNCHANGED <<line, last, pend, kept, floor, file, srv, ran, pressed, lines, crossed>>
Mend == /\ broken /\ broken' = FALSE
        /\ UNCHANGED <<line, last, pend, kept, floor, file, srv, ran, pressed, lines, breaks, crossed>>

Leave ==
    /\ Fault # "wait"
    /\ kept /\ broken
    /\ \A i \in DOMAIN pend : Tied(i) => (Fault = "unheard" /\ pend[i].ever) \/ (Fault = "infile" /\ ~pend[i].ever)
    /\ kept' = FALSE
    /\ IF Fault = "sameline" THEN UNCHANGED <<line, lines>> ELSE lines < MaxLines /\ lines' = lines + 1 /\ line' = lines + 1
    /\ pend' = [i \in DOMAIN pend |-> [pend[i] EXCEPT !.out = FALSE]]
    /\ UNCHANGED <<last, floor, broken, file, srv, ran, pressed, breaks, crossed>>

(* The file could be written again (without this lineage: Save), and commands wait for it from here on. *)
Rejoin ==
    /\ ~kept /\ ~broken /\ file.line # line
    /\ kept' = TRUE /\ floor' = Acked
    /\ UNCHANGED <<line, last, pend, broken, file, srv, ran, pressed, lines, breaks, crossed>>

(* The next window, from the file: a lineage of its own where it has none. *)
Crash ==
    /\ IF file.line = 0
       THEN /\ lines < MaxLines /\ lines' = lines + 1 /\ line' = lines + 1
            /\ last' = 0 /\ pend' = <<>>
       ELSE /\ UNCHANGED lines /\ line' = file.line /\ last' = file.last
            /\ pend' = [i \in DOMAIN file.pend |->
                            [n |-> file.pend[i].n, p |-> file.pend[i].p, out |-> FALSE, ever |-> TRUE]]
    /\ kept' = TRUE /\ floor' = file.floor
    /\ UNCHANGED <<broken, file, srv, ran, pressed, breaks, crossed>>

(* Or from this one, which hands on what it has: its file written first, or left. *)
TakeOver ==
    /\ kept => (~broken /\ file = Snapshot) \/ Fault = "handsold"
    /\ pend' = [i \in DOMAIN pend |-> [pend[i] EXCEPT !.out = FALSE, !.ever = TRUE]]
    /\ kept' = TRUE /\ floor' = Acked
    /\ UNCHANGED <<line, last, broken, file, srv, ran, pressed, lines, breaks, crossed>>

Next == Press \/ Send \/ Report \/ Hear \/ Relink \/ Save \/ Break \/ Mend \/ Leave \/ Rejoin \/ Crash \/ TakeOver

Spec == Init /\ [][Next]_vars

Once == \A p \in Presses : ran[p] <= 1
Own == ~crossed
(* At the bound of lineages a window has no other to take: the bound's, not the code's. *)
NotStuck == (pend # <<>> /\ lines < MaxLines) => ENABLED (Send \/ Hear \/ Save \/ Leave)
=============================================================================
