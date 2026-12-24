------------------------- MODULE AppSessionRecordTrace -------------------------
(* A trace of the real SessionRecords over a real store (AppSessionRecordTraceData.tla, written by                  *)
(* app/drivers/tests/session_record_walk.cpp) is a behaviour of AppSessionRecord.tla. Each record names the step, the *)
(* transcript in memory after it, and what a server would read that opened the store as it was then.                 *)
EXTENDS Naturals, Sequences, AppSessionRecordTraceData

VARIABLES inside, gen, count, ent, mem, same, known, phase, at, top, aside, truth, i

M == INSTANCE AppSessionRecord WITH Items <- {1, 2}, MaxLen <- 3, MaxGen <- TraceMaxGen, Fault <- "none"

Step(r) ==
    CASE r.op = "push"   -> M!Push(r.x)
      [] r.op = "insert" -> M!Insert(r.k, r.x)
      [] r.op = "edit"   -> M!Edit(r.k, r.x)
      [] r.op = "cut"    -> M!Cut(r.k)
      [] r.op = "fresh"  -> M!Fresh
      [] r.op = "commit" -> M!Commit
      [] r.op = "begin"  -> M!Begin
      [] r.op = "piece"  -> M!Piece
      [] r.op = "name"   -> M!Name
      [] r.op = "tidy"   -> M!Tidy
      [] r.op = "refused" -> M!Refused \/ (phase = "idle" /\ UNCHANGED <<inside, gen, count, ent, mem, same, known, phase, at, top, aside, truth>>)
      [] r.op = "aside"  -> M!SetAside
      [] r.op = "open"   -> M!Open
      [] r.op = "older"  -> M!Older(r.x)
      [] OTHER           -> FALSE

traceVars == <<inside, gen, count, ent, mem, same, known, phase, at, top, aside, truth, i>>
TraceInit == M!Init /\ inside = M!Absent /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

Matches == i > 1 => LET r == Trace[i - 1] IN mem = r.mem /\ M!Reads = r.reads /\ gen = r.gen /\ same = r.same
                               /\ (IF aside = <<>> THEN <<>> ELSE [k \in 1..aside[2] |-> ent[aside[1]][k]]) = r.aside
TypeOK == M!TypeOK
Whole == M!Whole
AsideKept == M!AsideKept
SameIsStored == M!SameIsStored
=============================================================================
