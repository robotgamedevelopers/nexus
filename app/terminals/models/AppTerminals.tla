---------------------------- MODULE AppTerminals ----------------------------
(* The server's terminals (app/terminals): a terminal is a shell the server runs; windows (Clients) create, type into,
   resize and close it through their numbered actions, link and unlink at will, and see it through the states the
   server sends. v1.0.80's models/ServerTerminals.tla, carried, with v2's link (terminal_link.h) in place of mosh and
   the store's counter:

     - a window holds each action until the server says it was applied (acked), and on a new link sends every one it
       holds again (cursor goes back to acked), since it cannot know which arrived;
     - the server counts, for its run alone, how many of each window's actions it applied, and takes the next one only;
     - a restart loses the count with the terminals; the window learns of the new run from the welcome on its next
       link, and never sends the new run an action it had sent the old one: it drops all but the creates it had not sent
       at all, which are for whichever run they reach, and numbers those from 1 again.

   What it keeps: each window's keys reach a shell once each and in order, across lost links (InputOnceInOrder); a
   shell is given only input typed for its own run (InputOnlyToItsRun) and only while it runs (NoInputUnlessRunning);
   one create makes at most one terminal in all the server's runs (CreateOnce); a window unlinking changes no terminal
   (DetachKeepsRunning); a terminal lost to a restart is shown so, never dropped silently (RestartShown,
   RestartNeverSilent); a shell's end reaches every window that stays linked (ExitShown); every action of a window that
   stays linked is applied (ActionsApplied).

   Undo close: a close may keep the shell running, shown to no window (kept), until a reopen shows that same terminal
   again or its time is past (Expire). A kept terminal is given no input, and nothing reopens one that has gone
   (ReopenedLives).

   A terminal's identity is its slot and the epoch it was made in: the code's ids hold the epoch in their high 32
   bits, so a slot of another epoch is another terminal.

   Bug names the reversed witness's fault, "none" for the code's behaviour. *)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Clients, Slots, Sizes, MaxSends, MaxRestarts, MostKept, Bug

States == {"none", "running", "ended", "kept", "closed", "lost"}
Seen == {"absent", "running", "ended", "restarted"}

VARIABLES
    epoch,      \* the run of the server
    term,       \* per slot: its state, the epoch it was made in, its screen's size
    applied,    \* per window: how many of its actions this run applied
    outbox,     \* per window: the actions it holds for the run it knows, in number order from 1
    acked,      \* per window: how many of them it knows were applied
    cursor,     \* per window: how many of them have gone to the server on this link
    went,       \* per window: how many of them ever went to the run it knows
    knows,      \* per window: the run its last welcome named
    linked,     \* per window: its link is up and welcomed
    sends,      \* per window: how many actions it ever made (the bound); each create and key is one of these numbers
    delivered,  \* per slot: the input its shell was given, in order: [c, key, ep]
    kept,       \* the slots of the kept terminals, in the order they were closed
    made,       \* every terminal made: [c, key] of its create, in order
    seen,       \* per window, per slot: what its tab shows
    seenEp      \* per window, per slot: the epoch of the terminal its tab shows

vars == <<epoch, term, applied, outbox, acked, cursor, went, knows, linked, sends, delivered, kept, made, seen, seenEp>>
server == <<epoch, term, applied, delivered, kept, made>>
tabs == <<seen, seenEp>>

Live(s) == term[s].state \in {"running", "ended"} /\ term[s].ep = epoch

TypeOK ==
    /\ epoch \in 0..MaxRestarts
    /\ term \in [Slots -> [state : States, ep : 0..MaxRestarts, size : Sizes \cup {1}]]
    /\ \A c \in Clients :
           /\ sends[c] \in 0..MaxSends
           /\ 0 <= acked[c] /\ acked[c] <= cursor[c] /\ cursor[c] <= Len(outbox[c]) /\ Len(outbox[c]) <= sends[c]
           /\ went[c] <= Len(outbox[c]) /\ (linked[c] => cursor[c] <= went[c])
           /\ knows[c] \in 0..epoch
           /\ (linked[c] => knows[c] = epoch)
           /\ (knows[c] = epoch => acked[c] <= applied[c] /\ applied[c] <= Len(outbox[c]))
    /\ {kept[i] : i \in 1..Len(kept)} = {s \in Slots : term[s].state = "kept"} /\ Len(kept) <= MostKept
    /\ \A i, j \in 1..Len(kept) : i # j => kept[i] # kept[j]
    /\ seen \in [Clients -> [Slots -> Seen]]
    /\ seenEp \in [Clients -> [Slots -> 0..MaxRestarts]]

Init ==
    /\ epoch = 0
    /\ term = [s \in Slots |-> [state |-> "none", ep |-> 0, size |-> 1]]
    /\ applied = [c \in Clients |-> 0]
    /\ outbox = [c \in Clients |-> <<>>]
    /\ acked = [c \in Clients |-> 0]
    /\ cursor = [c \in Clients |-> 0]
    /\ went = [c \in Clients |-> 0]
    /\ knows = [c \in Clients |-> 0]
    /\ linked = [c \in Clients |-> TRUE]
    /\ sends = [c \in Clients |-> 0]
    /\ delivered = [s \in Slots |-> <<>>]
    /\ kept = <<>>
    /\ made = <<>>
    /\ seen = [c \in Clients |-> [s \in Slots |-> "absent"]]
    /\ seenEp = [c \in Clients |-> [s \in Slots |-> 0]]

\* ---- The window: it holds what it did, linked or not, and sends it in order ----

Do(c, a) ==
    /\ sends[c] < MaxSends
    /\ sends' = [sends EXCEPT ![c] = @ + 1]
    /\ outbox' = [outbox EXCEPT ![c] = Append(@, a)]
    /\ UNCHANGED <<server, acked, cursor, went, knows, linked, tabs>>

Create(c) == Do(c, [kind |-> "create", slot |-> 0, ep |-> 0, key |-> sends[c] + 1, size |-> 0])

\* Input only from a tab that shows the terminal running; linked or not.
Input(c, s) ==
    /\ seen[c][s] = "running" /\ seenEp[c][s] = knows[c]
    /\ Do(c, [kind |-> "input", slot |-> s, ep |-> seenEp[c][s], key |-> sends[c] + 1, size |-> 0])

Resize(c, s, z) ==
    /\ seen[c][s] \in {"running", "ended"} /\ seenEp[c][s] = knows[c]
    /\ Do(c, [kind |-> "resize", slot |-> s, ep |-> seenEp[c][s], key |-> 0, size |-> z])

\* `k`: the most the window has kept for a reopen, this one with them (the code's keep_most); 0 ends the shell.
Close(c, s, k) ==
    /\ seen[c][s] \in {"running", "ended"} /\ seenEp[c][s] = knows[c]
    /\ Do(c, [kind |-> "close", slot |-> s, ep |-> seenEp[c][s], key |-> 0, size |-> k])

Reopen(c) == MostKept > 0 /\ Do(c, [kind |-> "reopen", slot |-> 0, ep |-> 0, key |-> 0, size |-> 0])

\* ---- The server: TerminalServerLink::take, TerminalCentre::apply, TerminalBook::apply ----

\* A slot a create may take: never one used in this run (the code's ids within a run only rise).
Free == {s \in Slots : term[s].state = "none" \/ (term[s].state \in {"closed", "lost"} /\ term[s].ep # epoch)}

Closed(t, s) == [t EXCEPT ![s].state = "closed"]
Without(q, s) == SelectSeq(q, LAMBDA x : x # s)

Effect(c, a) ==
    CASE a.kind = "create" ->
            IF Free = {} THEN UNCHANGED <<term, delivered, kept, made>>  \* outside the instance: the code has no bound
            ELSE /\ \E s \in Free :
                       /\ term' = [term EXCEPT ![s] = [state |-> "running", ep |-> epoch, size |-> 1]]
                       /\ delivered' = [delivered EXCEPT ![s] = <<>>]
                       /\ made' = Append(made, [c |-> c, key |-> a.key])
                 /\ UNCHANGED kept
      [] a.kind = "input" ->
            /\ IF /\ term[a.slot].ep = epoch /\ (a.ep = epoch \/ Bug = "any_epoch")
                  /\ (term[a.slot].state = "running" \/ (Bug = "input_after_end" /\ Live(a.slot)))
               THEN delivered' = [delivered EXCEPT ![a.slot] = Append(@, [c |-> c, key |-> a.key, ep |-> a.ep])]
               ELSE UNCHANGED delivered                         \* refused: ended, closed or another run's
            /\ UNCHANGED <<term, kept, made>>
      [] a.kind = "resize" ->
            /\ IF Live(a.slot) /\ a.ep = epoch THEN term' = [term EXCEPT ![a.slot].size = a.size] ELSE UNCHANGED term
            /\ UNCHANGED <<delivered, kept, made>>
      [] a.kind = "close" ->
            /\ IF ~(Live(a.slot) /\ a.ep = epoch) THEN UNCHANGED <<term, kept>>
               ELSE IF a.size = 0 \/ term[a.slot].state # "running" THEN term' = Closed(term, a.slot) /\ UNCHANGED kept
               ELSE LET q == Append(kept, a.slot)
                        n == IF Len(q) > a.size THEN Len(q) - a.size ELSE 0     \* past the most, the oldest go with it
                        gone == {q[i] : i \in 1..n} IN
                    /\ term' = [s \in Slots |-> IF s \in gone THEN [term[s] EXCEPT !.state = "closed"]
                                                ELSE IF s = a.slot THEN [term[s] EXCEPT !.state = "kept"] ELSE term[s]]
                    /\ kept' = SubSeq(q, n + 1, Len(q))
            /\ UNCHANGED <<delivered, made>>
      [] a.kind = "reopen" ->
            /\ IF Bug = "reopen_gone" /\ \E s \in Slots : term[s].state = "closed" /\ term[s].ep = epoch
               THEN /\ \E s \in Slots : /\ term[s].state = "closed" /\ term[s].ep = epoch
                                        /\ term' = [term EXCEPT ![s].state = "running"]
                    /\ UNCHANGED kept
               ELSE IF kept = <<>> THEN UNCHANGED <<term, kept>>         \* refused: none is kept
               ELSE LET s == IF Bug = "reopen_oldest" THEN Head(kept) ELSE kept[Len(kept)] IN
                    term' = [term EXCEPT ![s].state = "running"] /\ kept' = Without(kept, s)
            /\ UNCHANGED <<delivered, made>>

\* The window puts what it holds on the link, at once unless the link is full.
Goes(c) ==
    /\ linked[c]
    /\ went[c] < Len(outbox[c])
    /\ went' = [went EXCEPT ![c] = Len(outbox[c])]
    /\ UNCHANGED <<server, outbox, acked, cursor, knows, linked, sends, tabs>>

\* The next action reaches the server. The server applies it if it is the next of this window's, and otherwise it was
\* applied on an earlier link: nothing.
Deliver(c) ==
    /\ linked[c]
    /\ cursor[c] < went[c]
    /\ cursor' = [cursor EXCEPT ![c] = @ + 1]
    /\ LET n == cursor[c] + 1 IN
       IF n = applied[c] + 1
       THEN applied' = [applied EXCEPT ![c] = n] /\ Effect(c, outbox[c][n])
       ELSE /\ UNCHANGED applied
            /\ IF Bug = "replay" THEN Effect(c, outbox[c][n]) ELSE UNCHANGED <<term, delivered, kept, made>>
    /\ UNCHANGED <<epoch, outbox, acked, went, knows, linked, sends, tabs>>

\* The server's word of what it applied reaches the window, which holds those no longer and does not send them again.
Ack(c) ==
    /\ linked[c]
    /\ acked[c] < applied[c]
    /\ acked' = [acked EXCEPT ![c] = applied[c]]
    /\ cursor' = [cursor EXCEPT ![c] = IF @ < applied[c] THEN applied[c] ELSE @]
    /\ UNCHANGED <<server, outbox, went, knows, linked, sends, tabs>>

\* A shell ends (it exits, or is killed): Ended, with its line.
Exit(s) ==
    /\ term[s].state = "running"
    /\ term' = [term EXCEPT ![s].state = "ended"]
    /\ UNCHANGED <<epoch, applied, outbox, acked, cursor, went, knows, linked, sends, delivered, kept, made, tabs>>

\* A kept terminal's time is past, or its shell ends: it goes.
Expire(s) ==
    /\ term[s].state = "kept"
    /\ term' = Closed(term, s)
    /\ kept' = Without(kept, s)
    /\ UNCHANGED <<epoch, applied, outbox, acked, cursor, went, knows, linked, sends, delivered, made, tabs>>

Detach(c) ==
    /\ linked[c]
    /\ linked' = [linked EXCEPT ![c] = FALSE]
    /\ IF Bug = "detach_kills"
       THEN term' = [s \in Slots |-> IF term[s].state = "running" THEN [term[s] EXCEPT !.state = "ended"] ELSE term[s]]
       ELSE UNCHANGED term
    /\ UNCHANGED <<epoch, applied, outbox, acked, cursor, went, knows, sends, delivered, kept, made, tabs>>

IsCreate(a) == a.kind = "create"

\* A new link: hello and welcome (TerminalWindowLink::welcome).
Attach(c) ==
    /\ ~linked[c]
    /\ linked' = [linked EXCEPT ![c] = TRUE]
    /\ knows' = [knows EXCEPT ![c] = epoch]
    /\ went' = [went EXCEPT ![c] = IF knows[c] = epoch THEN @ ELSE 0]
    /\ IF knows[c] = epoch
       THEN /\ cursor' = [cursor EXCEPT ![c] = acked[c]]
            /\ UNCHANGED <<outbox, acked>>
       ELSE /\ outbox' = [outbox EXCEPT ![c] = IF Bug \in {"resend_to_new_run", "any_epoch"} THEN @
                                                       ELSE SelectSeq(SubSeq(@, went[c] + 1, Len(@)), IsCreate)]
            /\ acked' = [acked EXCEPT ![c] = 0]
            /\ cursor' = [cursor EXCEPT ![c] = 0]
    /\ UNCHANGED <<server, sends, tabs>>

\* The server stops and starts again: every shell ends with it, its counts go, the next run is another epoch, every
\* link drops.
Restart ==
    /\ epoch < MaxRestarts
    /\ epoch' = epoch + 1
    /\ term' = [s \in Slots |-> IF term[s].state \in {"running", "ended", "kept"} THEN [term[s] EXCEPT !.state = "lost"]
                                ELSE term[s]]
    /\ applied' = [c \in Clients |-> 0]
    /\ linked' = [c \in Clients |-> FALSE]
    /\ kept' = <<>>
    /\ UNCHANGED <<outbox, acked, cursor, went, knows, sends, delivered, made, tabs>>

\* ---- The window takes the state the server sends (terminal_view.h terminal_fate) ----
\* One tab per slot: a tab that shows a terminal lost to a restart keeps showing so until the window dismisses it.

SeenOf(c, s) ==
    IF seen[c][s] = "restarted" THEN "restarted"
    ELSE IF seen[c][s] \in {"running", "ended"} /\ seenEp[c][s] # epoch
         THEN IF Bug = "restart_silent" THEN "absent" ELSE IF Bug = "restart_kept" THEN seen[c][s] ELSE "restarted"
    ELSE IF Live(s) THEN IF Bug = "exit_hidden" THEN "running" ELSE term[s].state
    ELSE "absent"

SeenEpOf(c, s) == IF seen[c][s] = "absent" /\ Live(s) THEN epoch ELSE seenEp[c][s]

Sync(c) ==
    /\ linked[c]
    /\ seen' = [seen EXCEPT ![c] = [s \in Slots |-> SeenOf(c, s)]]
    /\ seenEp' = [seenEp EXCEPT ![c] = [s \in Slots |-> SeenEpOf(c, s)]]
    /\ tabs' # tabs
    /\ UNCHANGED <<server, outbox, acked, cursor, went, knows, linked, sends>>

\* The window closes a tab that shows a terminal lost to a restart: nothing goes to the server.
Dismiss(c, s) ==
    /\ seen[c][s] = "restarted"
    /\ seen' = [seen EXCEPT ![c][s] = "absent"]
    /\ UNCHANGED <<server, outbox, acked, cursor, went, knows, linked, sends, seenEp>>

Next ==
    \/ \E c \in Clients :
        \/ Create(c) \/ Reopen(c) \/ Goes(c) \/ Deliver(c) \/ Ack(c) \/ Detach(c) \/ Attach(c) \/ Sync(c)
        \/ \E s \in Slots : Input(c, s) \/ Dismiss(c, s) \/ (\E k \in 0..MostKept : Close(c, s, k)) \/ \E z \in Sizes : Resize(c, s, z)
    \/ \E s \in Slots : Exit(s) \/ Expire(s)
    \/ Restart

Fairness == \A c \in Clients : WF_vars(Goes(c)) /\ WF_vars(Bug # "apply_stalls" /\ Deliver(c)) /\ WF_vars(Sync(c))

\* A constraint for the instance with many actions: a window holds at most two at a time (the others hold all of theirs).
FewHeld == \A c \in Clients : Len(outbox[c]) - acked[c] <= 2

Spec == Init /\ [][Next]_vars /\ Fairness
SafeSpec == Init /\ [][Next]_vars

\* ---- Properties ----

InputOnceInOrder ==
    \A s \in Slots : \A i, j \in 1..Len(delivered[s]) :
        (i < j /\ delivered[s][i].c = delivered[s][j].c) => delivered[s][i].key < delivered[s][j].key

InputOnlyToItsRun ==
    \A s \in Slots : \A i \in 1..Len(delivered[s]) : delivered[s][i].ep = term[s].ep

CreateOnce == \A i, j \in 1..Len(made) : i # j => made[i] # made[j]

\* A reopen brings back the one closed last of those kept.
NewestFirst ==
    [][\A s \in Slots : (term[s].state = "kept" /\ term'[s].state = "running") => s = kept[Len(kept)]]_vars

ReopenedLives ==
    [][\A s \in Slots : (term[s].state \in {"closed", "ended", "lost"} /\ term'[s].state = "running")
                         => term'[s].ep # term[s].ep]_vars

NoInputUnlessRunning ==
    [][\A s \in Slots : Len(delivered'[s]) > Len(delivered[s]) =>
           /\ term[s].state = "running" /\ term'[s] = term[s]
           /\ Len(delivered'[s]) = Len(delivered[s]) + 1]_vars

DetachKeepsRunning ==
    [][(\E c \in Clients : linked[c] /\ ~linked'[c]) /\ epoch' = epoch => term' = term]_vars

RestartShown ==
    [][\A c \in Clients : \A s \in Slots :
           (seen[c][s] \in {"running", "ended"} /\ seen'[c][s] = "absent") => seenEp[c][s] = epoch]_vars

ExitShown ==
    \A c \in Clients : \A s \in Slots :
        (term[s].state = "ended" /\ term[s].ep = epoch /\ linked[c]) ~>
            (seen[c][s] \in {"ended", "restarted"} \/ term[s].state # "ended" \/ term[s].ep # epoch \/ ~linked[c])

RestartNeverSilent ==
    \A c \in Clients : \A s \in Slots :
        (seen[c][s] \in {"running", "ended"} /\ seenEp[c][s] # epoch /\ linked[c]) ~>
            (seen[c][s] = "restarted" \/ ~linked[c])

ActionsApplied ==
    \A c \in Clients : (linked[c] /\ applied[c] < Len(outbox[c])) ~> (applied[c] = Len(outbox[c]) \/ ~linked[c])

=============================================================================
