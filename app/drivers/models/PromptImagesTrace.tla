-------------------------- MODULE PromptImagesTrace --------------------------
(***************************************************************************)
(* TLC checks that a trace of the real session manager is a behaviour of   *)
(* PromptImages.tla: app/drivers/tests/prompt_images_walk.cpp writes each  *)
(* step and the code's own state after it. The seam: the harness, and who  *)
(* reads the pictures and when, are the walk's.                            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, PromptImagesTraceData

VARIABLES n, pics, q, st, open, job, have, asked, out, gone, down, read, i

M == INSTANCE PromptImages WITH MaxSent <- TraceMaxSent, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "submit" -> M!Submit(r.pic)
      [] r.op = "steer"  -> M!Steer(r.pic)
      [] r.op = "answer" -> M!Answer(r.id)
      [] r.op = "ends"   -> M!Ends
      [] r.op = "stop"   -> M!Stop
      [] r.op = "crash"  -> M!Crash
      [] OTHER           -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN q = r.q /\ st = r.st /\ open = r.open /\ job = r.job /\ out = r.out
             /\ r.right  \* each was written with its own pictures and no other's

traceVars == <<n, pics, q, st, open, job, have, asked, out, gone, down, read, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

NothingLost == M!NothingLost
SentOnce == M!SentOnce
NoneOvertakes == M!NoneOvertakes
NeverUnread == M!NeverUnread
SomeoneReads == M!SomeoneReads
=============================================================================
