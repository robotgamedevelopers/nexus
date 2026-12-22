--------------------------- MODULE EngineLineBuffer ---------------------------
\* Model of app/engine/line_buffer.h (LineBuffer), the per-channel line buffer of the SSP nexus.mcp channel.
\* Bytes are abstracted to "x" (any byte but a newline) and "nl"; the buffer is its held length. A line of at most
\* MaxLine bytes before its newline is given whole; a longer one is given as too long, with its first HeadBytes, and
\* while it is passed over the buffer holds only those. So the buffer never holds more than MaxLine, whatever a peer
\* sends (v1.0.80's bound: drivers/rpc/nexus_rpc/project_tools.py, asyncio limit 2**20, next_line).
\* `lineLen` and `lines` are ghosts: the true length of the line in progress, and of each line ended so far.
EXTENDS Naturals, Sequences

CONSTANTS MaxLine, HeadBytes, MaxInput, Fault
\* Fault: "none"; "unbounded" (keeps the bytes it passes over); "tail" (answers too long at the limit and then reads
\* the rest of the line as a new one); "off-by-one" (refuses a line of exactly MaxLine); "close" (answers too long at
\* the limit and closes the channel: nothing after it is answered, as #2217 first did; v1 keeps the connection)

ASSUME MaxLine \in Nat \ {0} /\ HeadBytes \in Nat /\ MaxInput \in Nat
ASSUME Fault \in {"none", "unbounded", "tail", "off-by-one", "close"}

VARIABLES partial, dropping, closed, out, lineLen, lines, fed
vars == <<partial, dropping, closed, out, lineLen, lines, fed>>

Kept == IF HeadBytes < MaxLine THEN HeadBytes ELSE MaxLine
Limit == IF Fault = "off-by-one" THEN MaxLine - 1 ELSE MaxLine

LineEv(n) == [kind |-> "line", len |-> n]
LongEv(n) == [kind |-> "overlong", len |-> n]

\* One byte, on the state as a record (so a chunk is a fold of bytes).
Byte(s, c) ==
    IF s.closed
    THEN [s EXCEPT !.lineLen = (IF c = "nl" THEN 0 ELSE @ + 1),
                   !.lines = (IF c = "nl" THEN Append(@, s.lineLen) ELSE @)]
    ELSE IF c = "nl"
    THEN [s EXCEPT !.partial = 0, !.dropping = FALSE, !.lineLen = 0,
                   !.out = Append(@, IF s.dropping THEN LongEv(s.partial) ELSE LineEv(s.partial)),
                   !.lines = Append(@, s.lineLen)]
    ELSE IF s.dropping
    THEN [s EXCEPT !.lineLen = @ + 1, !.partial = (IF Fault = "unbounded" THEN @ + 1 ELSE @)]
    ELSE IF s.partial >= Limit
    THEN (IF Fault = "tail"
          THEN [s EXCEPT !.out = Append(@, LongEv(Kept)), !.partial = 1, !.lineLen = @ + 1]
          ELSE IF Fault = "close"
          THEN [s EXCEPT !.out = Append(@, LongEv(Kept)), !.closed = TRUE, !.partial = 0, !.lineLen = @ + 1]
          ELSE [s EXCEPT !.dropping = TRUE, !.partial = Kept, !.lineLen = @ + 1])
    ELSE [s EXCEPT !.partial = @ + 1, !.lineLen = @ + 1]

RECURSIVE Fold(_, _)
Fold(s, chunk) == IF chunk = <<>> THEN s ELSE Fold(Byte(s, chunk[1]), Tail(chunk))

State == [partial |-> partial, dropping |-> dropping, closed |-> closed, out |-> out, lineLen |-> lineLen,
          lines |-> lines]

SetState(s) ==
    /\ partial' = s.partial
    /\ dropping' = s.dropping
    /\ closed' = s.closed
    /\ out' = s.out
    /\ lineLen' = s.lineLen
    /\ lines' = s.lines

Init ==
    /\ partial = 0
    /\ dropping = FALSE
    /\ closed = FALSE
    /\ out = <<>>
    /\ lineLen = 0
    /\ lines = <<>>
    /\ fed = 0

\* LineBuffer::feed with a chunk of any length.
FeedChunk(chunk) ==
    /\ SetState(Fold(State, chunk))
    /\ fed' = fed + Len(chunk)

\* LineBuffer::reset: the channel closed or the peer restarted; the line in progress is forgotten, nothing given.
Reset ==
    /\ partial' = 0
    /\ dropping' = FALSE
    /\ closed' = FALSE
    /\ lineLen' = 0
    /\ UNCHANGED <<out, lines, fed>>

Next ==
    \/ /\ fed < MaxInput
       /\ \E c \in {"x", "nl"} : FeedChunk(<<c>>)
    \/ /\ partial > 0 \/ dropping
       /\ Reset

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ partial \in Nat
    /\ dropping \in BOOLEAN
    /\ closed \in BOOLEAN
    /\ lineLen \in Nat
    /\ \A i \in 1..Len(out) : out[i].kind \in {"line", "overlong"} /\ out[i].len \in Nat
    /\ \A i \in 1..Len(lines) : lines[i] \in Nat

\* The memory bound: never more than MaxLine bytes held, whatever was sent.
BufferBounded == partial <= MaxLine

\* While a line too long is passed over, only its head is held.
DroppingHoldsHead == dropping => partial = Kept

\* Exactly one answer per newline.
EventPerNewline == Len(out) = Len(lines)

\* A line is refused exactly when it is longer than MaxLine: one of MaxLine is taken, one byte more is not.
LongLinesRefused ==
    \A i \in 1..Len(out) : i <= Len(lines) => ((out[i].kind = "overlong") <=> (lines[i] > MaxLine))

\* A line taken is given whole, and a line refused carries its head.
EventsCarryTheirBytes ==
    \A i \in 1..Len(out) : i <= Len(lines) =>
        /\ out[i].kind = "line" => out[i].len = lines[i]
        /\ out[i].kind = "overlong" => out[i].len = Kept

\* Without a reset, what is held is the line in progress (or its head).
HeldIsTheLine == ~dropping => partial = lineLen
=============================================================================
