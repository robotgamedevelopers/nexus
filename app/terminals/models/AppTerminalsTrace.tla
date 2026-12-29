-------------------------- MODULE AppTerminalsTrace --------------------------
(* Trace validation of AppTerminals over the real TerminalBook, TerminalCentre, TerminalServerLink, TerminalWindowLink
   and terminal_fate (app/terminals/tests/terminals_walk.cpp, which writes AppTerminalsTraceData.tla): TLC checks that
   the trace is a behaviour of the model. After every step the walk records the code's own state: the run, which
   terminals the book holds and how, how many of each window's actions the server applied and the window still holds,
   what each shell was given, and what each tab shows. An action the window sent again and the server had applied
   changes nothing the code shows, so the model takes those by itself (Again), as it does the window's putting what it
   holds on its link, which the walk's windows do at once (Goes). *)
EXTENDS Integers, Sequences, TLC, AppTerminalsTraceData

VARIABLES epoch, term, applied, outbox, acked, cursor, went, knows, linked, sends, delivered, kept, made, seen, seenEp, l

T == INSTANCE AppTerminals WITH
    Clients <- TraceClients, Slots <- TraceSlots, Sizes <- {1, 2}, MaxSends <- TraceMaxSends, MaxRestarts <- TraceRestarts, MostKept <- TraceMostKept, Bug <- "none"

modelVars == <<epoch, term, applied, outbox, acked, cursor, went, knows, linked, sends, delivered, kept, made, seen, seenEp>>
traceVars == <<epoch, term, applied, outbox, acked, cursor, went, knows, linked, sends, delivered, kept, made, seen, seenEp, l>>

Matches(k) ==
    LET s == Trace[k] IN
    /\ epoch = s.epoch
    /\ \A x \in TraceSlots :
           /\ (s.live[x] = "kept") <=> (term[x].state = "kept")
           /\ IF s.live[x] \in {"none", "kept"} THEN ~T!Live(x)
              ELSE T!Live(x) /\ term[x].state = s.live[x] /\ term[x].size = s.size[x]
           /\ delivered[x] = s.delivered[x]
    /\ \A c \in TraceClients :
           /\ applied[c] = s.applied[c]
           /\ linked[c] = s.linked[c]
           /\ Len(outbox[c]) - acked[c] = s.held[c]
           /\ seen[c] = s.seen[c]
           /\ seenEp[c] = s.seenEp[c]

TraceMatches == Matches(l)

TraceInit == l = 1 /\ T!Init

Again(c) == l < Len(Trace) /\ cursor[c] < applied[c] /\ T!Deliver(c) /\ UNCHANGED l

Goes(c) == l < Len(Trace) /\ T!Goes(c) /\ UNCHANGED l

TraceNext ==
    /\ l < Len(Trace)
    /\ \A c \in TraceClients : linked[c] => went[c] = Len(outbox[c])
    /\ l' = l + 1
    /\ LET s == Trace[l + 1] IN
       CASE s.op = "create"  -> T!Create(s.c)
         [] s.op = "input"   -> T!Input(s.c, s.x)
         [] s.op = "resize"  -> T!Resize(s.c, s.x, s.z)
         [] s.op = "close"   -> T!Close(s.c, s.x, s.z)
         [] s.op = "reopen"  -> T!Reopen(s.c)
         [] s.op = "expire"  -> T!Expire(s.x)
         \* The book's id says which slot a create took; the model may take any free one.
         [] s.op = "deliver" -> /\ cursor[s.c] >= applied[s.c]
                                /\ T!Deliver(s.c)
                                /\ s.x # 0 => term'[s.x].state = "running" /\ term'[s.x].ep = epoch
         [] s.op = "ack"     -> T!Ack(s.c)
         [] s.op = "exit"    -> T!Exit(s.x)
         [] s.op = "detach"  -> T!Detach(s.c)
         [] s.op = "attach"  -> T!Attach(s.c)
         [] s.op = "restart" -> T!Restart
         [] s.op = "sync"    -> T!Sync(s.c)
         [] s.op = "dismiss" -> T!Dismiss(s.c, s.x)
         [] OTHER            -> FALSE

\* A step the model cannot take: the state stays and the record moves on, so TraceMatches judges the next record. Every
\* step the walk records changes what Matches compares, so a step the model cannot take never matches by staying.
Stuck == l < Len(Trace) /\ ~ENABLED TraceNext /\ ~ENABLED (\E c \in TraceClients : Again(c) \/ Goes(c))
Stay == (l = Len(Trace) \/ Stuck) /\ l' = (IF l < Len(Trace) THEN l + 1 ELSE l) /\ UNCHANGED modelVars

TraceSpec == TraceInit /\ [][TraceNext \/ (\E c \in TraceClients : Again(c) \/ Goes(c)) \/ Stay]_traceVars

InputOnceInOrder == T!InputOnceInOrder
InputOnlyToItsRun == T!InputOnlyToItsRun
CreateOnce == T!CreateOnce
ModelSpec == T!SafeSpec
NoInputUnlessRunning == T!NoInputUnlessRunning
DetachKeepsRunning == T!DetachKeepsRunning
RestartShown == T!RestartShown
ReopenedLives == T!ReopenedLives
NewestFirst == T!NewestFirst
=============================================================================
