------------------------- MODULE VendorUpdateService -------------------------
(***************************************************************************)
(* The server's half of keeping each vendor CLI up to date: the protocol   *)
(* of app/drivers/vendor_update_service.h (Service), bound to the code by  *)
(* app/drivers/tests/vendor_update_service_walk.cpp through               *)
(* VendorUpdateServiceTrace.tla. The book's own steps (when a check is due, *)
(* the canary, the way back) are VendorUpdate.tla's; here a step is a job  *)
(* of a kind, and what matters is the order of the loop's part of it, the  *)
(* start gate, the book kept in the store, and a server stop at any point. *)
(*                                                                         *)
(* Per harness: the book in memory (mem: its phase as the service sees it; *)
(* "none" while the server is down), the book as saved (saved: "updating"  *)
(* when the saved text says a step began, so that it is read back         *)
(* interrupted), the last probe of its program (probe: "pin" when it found *)
(* the copy kept of the version before whole, for a book read back in the  *)
(* middle of a step), the start pin (pin: the old real file, which an      *)
(* install beside never writes, or the kept copy) or hold, and the machine *)
(* (machine: "trial" while it holds a version a step installed and the     *)
(* book has not judged good). The service: its state (svc), the loop's     *)
(* place inside one tick (pc: the step begun, the book saved, the job      *)
(* submitted), its running flag, and the jobs out (jobs: queued, or ended  *)
(* ok or part way, waiting for their end to come back to the loop). The    *)
(* store: whether the book there reads (stored).                           *)
(*                                                                         *)
(* A tick takes one step: for an update or a way back it sets the pin (or  *)
(* holds starts), saves the book as in the step, and only then submits the *)
(* job. The job's work, off the loop, may install (the machine on trial),  *)
(* go back (good again), end, or end part way (an exception: the machine   *)
(* as it was then). Its end comes back to the loop (Done): the book takes   *)
(* the result, the pin or hold lifts, the book is saved. A stop at any     *)
(* point loses everything in memory, and every job (the machine and the    *)
(* store stay); the next start reads the saved book (Open): a step it says *)
(* began is read back interrupted, and goes back at a safe moment.         *)
(*                                                                         *)
(* A save may fail at any point; a job may be refused; a book there that   *)
(* does not read leaves the service broken: no step, no save, until a      *)
(* restart finds it readable (repaired by hand while the server is down).  *)
(*                                                                         *)
(* Not modelled: the book's own judgement (VendorUpdate.tla), turns and    *)
(* quiet moments (VendorUpdate.tla NeverCut), a book read back for another *)
(* program (stranded), other hands changing the program. While broken a    *)
(* start runs the program as it is: an unreadable book says nothing of the *)
(* machine, and that is said loudly (StartsOnGood is for a running         *)
(* service).                                                               *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none": the spec):    *)
(*   submitfirst  the job is submitted before the book is saved as in the  *)
(*                step (SavedBeforeJob)                                    *)
(*   pinlate      the pin or hold is set after the job is submitted: a     *)
(*                start in between runs the version installing             *)
(*                (StartsOnGood)                                           *)
(*   inplacepin   a harness updated in place is pinned to its old real     *)
(*                file, which its updater replaces (StartsOnGood)          *)
(*   freshbook    a book that does not read is replaced by a fresh one     *)
(*                (NoFreshBook)                                            *)
(*   abortlifts   a way back that is refused, not saved, or ends part way, *)
(*                and an update that ends part way, end the step as failed *)
(*                and lift the pin, the machine maybe on trial (the code   *)
(*                before 2026-12-22; StartsOnGood)                         *)
(*   tworun       a tick does not wait for the job out (OneAtATime)        *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Harnesses,   \* the harnesses in use
          Beside,      \* those updated beside the old version through a link (the others in place)
          Fault

ASSUME Beside \subseteq Harnesses
ASSUME Fault \in {"none", "submitfirst", "pinlate", "inplacepin", "freshbook", "abortlifts", "tworun"}

Phases == {"none", "idle", "checking", "waiting", "updating", "recovering", "interrupted"}
Kinds == {"look", "check", "update", "recover"}
Changing == {"update", "recover"}
Free == [h |-> "none", k |-> "none", s |-> "none"]
PCs == {Free} \cup [h : Harnesses, k : Kinds, s : {"begun", "saved", "tosave", "topin"}]
Jobs == [h : Harnesses, k : Kinds \cup {"probe"}, s : {"queued", "ok", "abort"}]

VARIABLES svc,        \* "down", "up", or "broken" (the book did not read)
          stored,     \* the book in the store: "ok" (reads) or "corrupt"
          overwrote,  \* history: a save replaced a book that did not read
          saved,      \* per harness: "updating" when the saved book says a step began, else "idle"
          mem,        \* per harness: the book's phase in memory
          probe,      \* per harness: "none", "nopin", or "pin" (the kept copy found whole)
          pin,        \* per harness: "none", "oldfile" (the real file before the step) or "copy" (the kept copy)
          held,       \* per harness: its starts are held
          pc,         \* the loop's place in a tick's step (Free between ticks)
          running,    \* the service's flag: a job is out
          jobs,       \* the jobs out
          machine     \* per harness: "good", or "trial" (a version a step installed, not judged good)

vars == <<svc, stored, overwrote, saved, mem, probe, pin, held, pc, running, jobs, machine>>

None == [x \in Harnesses |-> "none"]
NoHold == [x \in Harnesses |-> FALSE]

Init == /\ svc = "down"
        /\ stored = "ok"
        /\ overwrote = FALSE
        /\ saved = [x \in Harnesses |-> "idle"]
        /\ mem = None
        /\ probe = None
        /\ pin = None
        /\ held = NoHold
        /\ pc = Free
        /\ running = FALSE
        /\ jobs = {}
        /\ machine = [x \in Harnesses |-> "good"]

\* The book's text as Engine::text() writes it: "updating <from>" in a step or read back in the middle of one.
StoredOf(m) == [x \in Harnesses |-> IF m[x] \in {"updating", "recovering", "interrupted"} THEN "updating" ELSE "idle"]

\* A save writes the whole book (every harness's).
Save(m) == /\ saved' = StoredOf(m)
           /\ overwrote' = (overwrote \/ stored = "corrupt")
           /\ stored' = "ok"
NoSave == UNCHANGED <<saved, stored, overwrote>>
MaySave(m) == Save(m) \/ NoSave

\* What a start of harness x runs (Service::start): "held", "oldfile", "copy", or "run" (the program as it is).
Gate(x) == IF svc # "up" THEN "run"
           ELSE IF held[x] THEN "held"
           ELSE IF pin[x] # "none" THEN pin[x]
           ELSE IF mem[x] \in {"interrupted", "recovering"} THEN (IF probe[x] = "pin" THEN "copy" ELSE "held")
           ELSE "run"
Gates == [x \in Harnesses |-> Gate(x)]

\* The version a start runs: "none" (held), "good", or "trial". The old real file is the version before only for a
\* harness updated beside (an in-place updater writes that very file).
Runs(x) == CASE Gate(x) = "held" -> "none"
             [] Gate(x) = "copy" -> "good"
             [] Gate(x) = "oldfile" /\ x \in Beside -> "good"
             [] OTHER -> machine[x]

---------------------------------------------------------------------------
\* The loop between ticks: a tick looks only when no job is out.
LoopFree == svc = "up" /\ pc = Free /\ (~running \/ Fault = "tworun")

\* A probe of the program (its version, its file, the copy a start may run): no save, nothing changes.
Probe(x) == /\ LoopFree
            /\ mem[x] # "none"
            /\ probe[x] = "none"
            /\ jobs' = jobs \cup {[h |-> x, k |-> "probe", s |-> "queued"]}
            /\ running' = TRUE
            /\ UNCHANGED <<svc, stored, overwrote, saved, mem, probe, pin, held, pc, machine>>

PinUpdate(x) == IF x \in Beside \/ Fault = "inplacepin"
                THEN pin' = [pin EXCEPT ![x] = "oldfile"] /\ held' = held
                ELSE held' = [held EXCEPT ![x] = TRUE] /\ pin' = pin
PinRecover(x) == IF probe[x] = "pin"
                 THEN pin' = [pin EXCEPT ![x] = "copy"] /\ held' = held
                 ELSE held' = [held EXCEPT ![x] = TRUE] /\ pin' = pin
PinFor(x, k) == IF k = "update" THEN PinUpdate(x) ELSE PinRecover(x)

\* The book's next step (Engine::next) and, for one that changes the machine, the pin or hold.
Begin(x, k) ==
    /\ LoopFree
    /\ probe[x] # "none"
    /\ CASE k = "look"    -> mem[x] = "idle" /\ mem' = mem
         [] k = "check"   -> mem[x] = "idle" /\ mem' = [mem EXCEPT ![x] = "checking"]
         [] k = "update"  -> mem[x] = "waiting" /\ mem' = [mem EXCEPT ![x] = "updating"]
         [] k = "recover" -> mem[x] = "interrupted" /\ mem' = [mem EXCEPT ![x] = "recovering"]
    /\ IF k \in Changing /\ Fault # "pinlate" THEN PinFor(x, k) ELSE UNCHANGED <<pin, held>>
    /\ pc' = [h |-> x, k |-> k, s |-> "begun"]
    /\ UNCHANGED <<svc, stored, overwrote, saved, probe, running, jobs, machine>>

\* A step that never ran (its book not saved, or its job refused): the pin or hold lifts. An update changed nothing:
\* it failed. A way back did not go back: its book stays read back in the middle of the step, its probe read again
\* (abortlifts: failed).
FailPath(x, k) ==
    /\ mem' = [mem EXCEPT ![x] = IF k = "recover" /\ Fault # "abortlifts" THEN "interrupted" ELSE "idle"]
    /\ pin' = [pin EXCEPT ![x] = "none"]
    /\ held' = [held EXCEPT ![x] = FALSE]
    /\ probe' = IF k = "recover" /\ Fault # "abortlifts" THEN [probe EXCEPT ![x] = "none"] ELSE probe

\* The book saved as in the step, before the job is submitted; or not saved: the step ends (its own save fails too).
SaveStep ==
    /\ svc = "up" /\ pc.s = "begun" /\ Fault # "submitfirst"
    /\ \/ /\ Save(mem)
          /\ pc' = [pc EXCEPT !.s = "saved"]
          /\ UNCHANGED <<mem, probe, pin, held>>
       \/ /\ NoSave
          /\ FailPath(pc.h, pc.k)
          /\ pc' = Free
    /\ UNCHANGED <<svc, running, jobs, machine>>

\* The job submitted; or refused: the step ends, its book saved (or not).
Submit ==
    /\ svc = "up"
    /\ IF Fault = "submitfirst" THEN pc.s = "begun" ELSE pc.s = "saved"
    /\ \/ /\ jobs' = jobs \cup {[h |-> pc.h, k |-> pc.k, s |-> "queued"]}
          /\ running' = TRUE
          /\ pc' = CASE Fault = "submitfirst" -> [pc EXCEPT !.s = "tosave"]
                     [] Fault = "pinlate" /\ pc.k \in Changing -> [pc EXCEPT !.s = "topin"]
                     [] OTHER -> Free
          /\ UNCHANGED <<mem, probe, pin, held, saved, stored, overwrote>>
       \/ /\ Fault # "submitfirst"
          /\ FailPath(pc.h, pc.k)
          /\ MaySave(mem')
          /\ pc' = Free
          /\ UNCHANGED <<jobs, running>>
    /\ UNCHANGED <<svc, machine>>

\* submitfirst: the book saved after the job is out.
SaveLate ==
    /\ svc = "up" /\ pc.s = "tosave"
    /\ Save(mem)
    /\ pc' = Free
    /\ UNCHANGED <<svc, mem, probe, pin, held, running, jobs, machine>>

\* pinlate: the pin or hold set after the job is out.
PinLate ==
    /\ svc = "up" /\ pc.s = "topin"
    /\ PinFor(pc.h, pc.k)
    /\ pc' = Free
    /\ UNCHANGED <<svc, stored, overwrote, saved, mem, probe, running, jobs, machine>>

---------------------------------------------------------------------------
\* A job's work, off the loop.
Out(j) == svc = "up" /\ j \in jobs /\ j.s = "queued"

\* An update installs: the machine holds a version not yet judged.
Install(j) == /\ Out(j) /\ j.k = "update" /\ machine[j.h] = "good"
              /\ machine' = [machine EXCEPT ![j.h] = "trial"]
              /\ UNCHANGED <<svc, stored, overwrote, saved, mem, probe, pin, held, pc, running, jobs>>

\* An update's way back (the canary refused it) or a way back after a stop: the version before again.
Back(j) == /\ Out(j) /\ j.k \in Changing /\ machine[j.h] = "trial"
           /\ machine' = [machine EXCEPT ![j.h] = "good"]
           /\ UNCHANGED <<svc, stored, overwrote, saved, mem, probe, pin, held, pc, running, jobs>>

\* The work ends: to its end, or part way (it threw): the machine as it is.
WorkEnd(j) == /\ Out(j)
              /\ \E e \in {"ok", "abort"} : jobs' = (jobs \ {j}) \cup {[j EXCEPT !.s = e]}
              /\ UNCHANGED <<svc, stored, overwrote, saved, mem, probe, pin, held, pc, running, machine>>

\* Its end on the loop.
Done(j) ==
    /\ svc = "up" /\ pc = Free /\ j \in jobs /\ j.s # "queued"
    /\ jobs' = jobs \ {j}
    /\ running' = FALSE
    /\ LET x == j.h IN
       CASE j.k = "probe" ->
              /\ IF j.s = "ok"
                 THEN \E r \in (IF mem[x] = "interrupted" THEN {"pin", "nopin"} ELSE {"nopin"}) :
                          probe' = [probe EXCEPT ![x] = r]
                 ELSE probe' = probe
              /\ NoSave
              /\ UNCHANGED <<mem, pin, held, machine>>
         [] j.k = "look" ->
              /\ MaySave(mem)
              /\ UNCHANGED <<mem, probe, pin, held, machine>>
         [] j.k = "check" ->
              /\ \E p \in (IF j.s = "ok" THEN {"idle", "waiting"} ELSE {"idle"}) : mem' = [mem EXCEPT ![x] = p]
              /\ MaySave(mem')
              /\ UNCHANGED <<probe, pin, held, machine>>
         [] OTHER ->
              \* An update or a way back: to its end, the book takes the result (the machine good: kept, judged, or
              \* gone back); part way, the machine may hold the version tried: read back as after a stop.
              /\ IF j.s = "ok"
                 THEN mem' = [mem EXCEPT ![x] = "idle"] /\ machine' = [machine EXCEPT ![x] = "good"]
                 ELSE /\ mem' = [mem EXCEPT ![x] = IF Fault = "abortlifts" THEN "idle" ELSE "interrupted"]
                      /\ UNCHANGED machine
              /\ pin' = [pin EXCEPT ![x] = "none"]
              /\ held' = [held EXCEPT ![x] = FALSE]
              /\ probe' = [probe EXCEPT ![x] = "none"]
              /\ MaySave(mem')
    /\ UNCHANGED <<svc, pc>>

---------------------------------------------------------------------------
\* The server stops at any point: memory and the jobs out are gone; the machine and the store stay.
Stop == /\ svc # "down"
        /\ svc' = "down"
        /\ mem' = None /\ probe' = None /\ pin' = None /\ held' = NoHold
        /\ pc' = Free /\ running' = FALSE /\ jobs' = {}
        /\ UNCHANGED <<stored, overwrote, saved, machine>>

\* The server starts and reads the saved book (Service::open).
Open == /\ svc = "down"
        /\ IF stored = "corrupt" /\ Fault # "freshbook"
           THEN svc' = "broken" /\ UNCHANGED mem
           ELSE /\ svc' = "up"
                /\ mem' = IF stored = "corrupt"
                          THEN [x \in Harnesses |-> "idle"]
                          ELSE [x \in Harnesses |-> IF saved[x] = "updating" THEN "interrupted" ELSE "idle"]
        /\ UNCHANGED <<stored, overwrote, saved, probe, pin, held, pc, running, jobs, machine>>

\* The book in the store stops reading while the server is down, or is repaired by hand.
Corrupt == /\ svc = "down" /\ stored = "ok" /\ stored' = "corrupt"
           /\ UNCHANGED <<svc, overwrote, saved, mem, probe, pin, held, pc, running, jobs, machine>>
Repair == /\ svc = "down" /\ stored = "corrupt" /\ stored' = "ok"
          /\ UNCHANGED <<svc, overwrote, saved, mem, probe, pin, held, pc, running, jobs, machine>>

Next == \/ \E x \in Harnesses : Probe(x) \/ \E k \in Kinds : Begin(x, k)
        \/ SaveStep \/ Submit \/ SaveLate \/ PinLate
        \/ \E j \in jobs : Install(j) \/ Back(j) \/ WorkEnd(j) \/ Done(j)
        \/ Stop \/ Open \/ Corrupt \/ Repair

Spec == Init /\ [][Next]_vars

---------------------------------------------------------------------------
TypeOK == /\ svc \in {"down", "up", "broken"}
          /\ stored \in {"ok", "corrupt"}
          /\ overwrote \in BOOLEAN
          /\ saved \in [Harnesses -> {"idle", "updating"}]
          /\ mem \in [Harnesses -> Phases]
          /\ probe \in [Harnesses -> {"none", "nopin", "pin"}]
          /\ pin \in [Harnesses -> {"none", "oldfile", "copy"}]
          /\ held \in [Harnesses -> BOOLEAN]
          /\ pc \in PCs
          /\ running \in BOOLEAN
          /\ jobs \subseteq Jobs
          /\ machine \in [Harnesses -> {"good", "trial"}]

\* One job at a time over every harness (as v1.0.80), and the service knows it is out.
OneAtATime == Cardinality(jobs) <= 1 /\ (jobs # {} => running)

\* A job that may change the machine runs only while the saved book says its step began, and the machine holds a
\* version not judged good only while it does: after any stop the book is read back interrupted whenever the machine
\* may have changed.
SavedBeforeJob == /\ \A j \in jobs : j.k \in Changing => saved[j.h] = "updating"
                  /\ \A x \in Harnesses : machine[x] = "trial" => saved[x] = "updating"

\* A start never runs a version under trial: the old file (beside), the kept copy, or it is held.
StartsOnGood == svc = "up" => \A x \in Harnesses : Runs(x) # "trial"

\* A book that does not read is never replaced, and no service runs on one it did not read.
NoFreshBook == ~overwrote /\ (svc = "up" => stored = "ok")
=============================================================================
