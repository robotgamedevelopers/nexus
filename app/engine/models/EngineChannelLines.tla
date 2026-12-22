-------------------------- MODULE EngineChannelLines --------------------------
\* Model of app/engine/channel_lines.h (ChannelLines over drivers::proto::LineReader), the reader of the link's
\* nexus.mcp channel on the engine's loop. Bytes are abstracted to "x" (any byte but a newline) and "nl"; the reader
\* is the length it holds of the channel's current line. A line of at most MaxLine bytes is delivered whole (an
\* empty one is not delivered); the byte that takes a line past MaxLine closes the channel: nothing of it, and
\* nothing after it, is delivered, and nothing more is held. So the reader never holds more than MaxLine of a
\* channel, whatever a peer sends (v1.0.80's 1 MiB bound on a peer's line, src/driver/protocol.h:32).
\* `lineLen` and `lines` are ghosts: the true length of the line in progress, and the non-empty lines the peer
\* ended while the channel was open. Erase is the channel going (the loop's sweep), and a new one in its place.
EXTENDS Naturals, Sequences

CONSTANTS MaxLine, MaxInput, Fault
\* Fault: "none"; "unbounded" (past the limit it goes on holding the line); "off-by-one" (closes on a line of
\* exactly MaxLine); "after-close" (a closed channel is still read and its lines delivered)

ASSUME MaxLine \in Nat \ {0} /\ MaxInput \in Nat
ASSUME Fault \in {"none", "unbounded", "off-by-one", "after-close"}

VARIABLES partial, closed, out, lineLen, lines, fed
vars == <<partial, closed, out, lineLen, lines, fed>>

Limit == IF Fault = "off-by-one" THEN MaxLine - 1 ELSE MaxLine

Open(s) == ~s.closed \/ Fault = "after-close"

\* One byte, on the state as a record (so a read of any length is a fold of bytes).
Byte(s, c) ==
    IF ~Open(s) THEN s
    ELSE IF c = "nl"
    THEN [s EXCEPT !.partial = 0, !.lineLen = 0,
                   !.out = IF s.partial > 0 THEN Append(@, s.partial) ELSE @,
                   !.lines = IF s.lineLen > 0 /\ ~s.closed THEN Append(@, s.lineLen) ELSE @]
    ELSE IF s.partial >= Limit /\ Fault # "unbounded" /\ ~s.closed
    THEN [s EXCEPT !.closed = TRUE, !.partial = 0, !.lineLen = @ + 1]
    ELSE [s EXCEPT !.partial = @ + 1, !.lineLen = IF s.closed THEN @ ELSE @ + 1]

RECURSIVE Fold(_, _)
Fold(s, chunk) == IF chunk = <<>> THEN s ELSE Fold(Byte(s, chunk[1]), Tail(chunk))

State == [partial |-> partial, closed |-> closed, out |-> out, lineLen |-> lineLen, lines |-> lines]

Init ==
    /\ partial = 0
    /\ closed = FALSE
    /\ out = <<>>
    /\ lineLen = 0
    /\ lines = <<>>
    /\ fed = 0

\* ChannelLines::feed with one read of the channel.
Feed(chunk) ==
    LET t == Fold(State, chunk) IN
    /\ partial' = t.partial
    /\ closed' = t.closed
    /\ out' = t.out
    /\ lineLen' = t.lineLen
    /\ lines' = t.lines
    /\ fed' = fed + Len(chunk)

\* ChannelLines::erase: the channel is gone; a new channel starts from nothing.
Erase ==
    /\ partial' = 0
    /\ closed' = FALSE
    /\ out' = <<>>
    /\ lineLen' = 0
    /\ lines' = <<>>
    /\ UNCHANGED fed

Next ==
    \/ /\ fed < MaxInput
       /\ \E c \in {"x", "nl"} : Feed(<<c>>)
    \/ /\ partial > 0 \/ closed
       /\ Erase

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ partial \in Nat
    /\ closed \in BOOLEAN
    /\ lineLen \in Nat
    /\ \A i \in 1..Len(out) : out[i] \in Nat \ {0}
    /\ \A i \in 1..Len(lines) : lines[i] \in Nat \ {0}

\* The memory bound: never more than MaxLine bytes of a channel held, whatever was sent.
BufferBounded == partial <= MaxLine

\* A closed channel holds nothing.
ClosedHoldsNothing == closed => partial = 0

\* The channel is closed exactly when a line passed the limit: a line of MaxLine is taken, one byte more is not.
ClosedIffPassed == closed <=> lineLen > MaxLine

\* Every line delivered is a whole line the peer ended while the channel was open, in order, and every such line is
\* delivered.
LinesWhole == out = lines
=============================================================================
