--------------------- MODULE VendorUpdateServiceTrace ---------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real Service           *)
(* (app/drivers/vendor_update_service.h, with a real Engine, over a fake   *)
(* machine, store and job coordinator) is a behaviour of                  *)
(* VendorUpdateService.tla. The trace is written by                        *)
(* app/drivers/tests/vendor_update_service_walk.cpp as                     *)
(* VendorUpdateServiceTraceData.tla. Each record is the state after one   *)
(* step: the service (down, up, broken; its running flag), each harness's  *)
(* book in memory (Engine::book: its phase, read back interrupted), the    *)
(* saved book (the store's text: an "updating" line), what a start runs    *)
(* (Service::start), the loop's place inside a tick (seen from the hooks:  *)
(* the save of a step begun, its submit), the jobs out, and the machine    *)
(* (whether a harness's program answers a version not judged good). The    *)
(* probe and the pin are the model's own: what they do is seen through the *)
(* start gate. A record no step of the spec reaches is a deadlock.         *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run: the    *)
(* job coordinator (each job's work on a thread of its own, its end handed *)
(* back to the loop, a job that throws part way), the store (a save that   *)
(* fails, a book that stops reading while the server is down), the vendor  *)
(* (versions, the install, the canary's verdict) and the stop (the Service *)
(* destroyed, its jobs dropped, the stored text and the machine kept).     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, VendorUpdateServiceTraceData

VARIABLES svc, stored, overwrote, saved, mem, probe, pin, held, pc, running, jobs, machine, i

H == INSTANCE VendorUpdateService WITH Harnesses <- TraceHarnesses, Beside <- TraceBeside, Fault <- "none"

ASSUME Len(Trace) >= 1

\* The code's state in record r, after a step.
IsNext(r) ==
    /\ svc' = r.svc /\ stored' = r.stored /\ overwrote' = r.overwrote /\ saved' = r.saved /\ mem' = r.mem
    /\ pc' = r.pc /\ running' = r.running /\ jobs' = r.jobs /\ machine' = r.machine
    /\ (H!Gates)' = r.gate

Is(r) ==
    /\ svc = r.svc /\ stored = r.stored /\ overwrote = r.overwrote /\ saved = r.saved /\ mem = r.mem
    /\ pc = r.pc /\ running = r.running /\ jobs = r.jobs /\ machine = r.machine
    /\ H!Gates = r.gate

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<svc, stored, overwrote, saved, mem, probe, pin, held, pc, running, jobs, machine, i>>

TraceInit == H!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ H!Next /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == H!TypeOK
OneAtATime == H!OneAtATime
SavedBeforeJob == H!SavedBeforeJob
StartsOnGood == H!StartsOnGood
NoFreshBook == H!NoFreshBook
=============================================================================
