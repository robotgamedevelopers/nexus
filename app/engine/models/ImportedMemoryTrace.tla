------------------------ MODULE ImportedMemoryTrace ------------------------
EXTENDS ImportedMemory, ImportedMemoryTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"   -> Open(r.arg)
      [] r.op = "home"   -> SetHome(r.arg)
      [] r.op = "carry"  -> Carry(r.arg, r.to, FALSE)
      [] r.op = "empty-out" -> Carry(r.arg, r.to, TRUE)
      [] r.op = "away"   -> GoAway(r.arg)
      [] r.op = "back"   -> ComeBack(r.arg)
      [] r.op = "write"  -> Write
      [] r.op = "give"   -> Give(r.arg)
      [] r.op = "make"   -> MakeHome(r.arg)
      [] r.op = "other"  -> Other(r.arg)
      [] r.op = "remake" -> Remake
      [] r.op = "remove" -> Remove
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ (Trace[cursor'].op = "give" \/ UNCHANGED theirs)
         /\ Step(Trace[cursor']) /\ Records
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ staged = r.staged
    /\ there = r.there
    /\ place = r.place
    /\ away = r.away
    /\ theirs = r.theirs
    /\ mark = r.mark
    /\ used = r.used
    /\ said = r.said
=============================================================================
