---------------------------- MODULE Housekeeping ----------------------------
(***************************************************************************)
(* nexus keeps house (src/server/housekeeping.h nexus::housekeeping::Run   *)
(* and Schedule, docs/housekeeping.md). A run starts on the timer, when a  *)
(* disk runs low, or when asked; it scans the managed directories once and *)
(* lists what may go, then judges each listed directory again and removes  *)
(* it (or, in a dry run, says it would; a clone the settings only list is  *)
(* listed). Meanwhile the world goes on: processes start and stop working  *)
(* in directories, files are written, time passes, clones get commits,     *)
(* removed build trees are built again, disks fill.                        *)
(*                                                                         *)
(* The hard property is RemovesOnlySafe: a directory is removed only when, *)
(* at that step, it is under a managed root, of a class that is made again *)
(* (or a clean, pushed clone with clones on), untouched for the quiet time *)
(* and in no process's use. The scan's list is not enough: what was listed *)
(* may be in use by the time its turn comes (WHouseNoRecheck).             *)
(*                                                                         *)
(*   gone     the directories removed (a Remake brings one back)           *)
(*   busy     a process works in it (working directory, open file, program)*)
(*   quiet    untouched for the quiet time (only time passing makes it so)*)
(*   dirty    a clone with uncommitted, stashed or unpushed work           *)
(*   phase    idle, scan (a run started) or claim (judging its list)       *)
(*   pending  what the scan listed and is not judged yet                   *)
(*   dry      the run only says what would go                              *)
(*   low      a disk is low: a run is owed                                 *)
(*   last     what the last step said (a history variable, for the trace   *)
(*            and RemovalSaid; no action reads it)                         *)
(*                                                                         *)
(* Build output, node_modules, a cache past its size, TLC states, an ssh  *)
(* job whose exit came home and nexus's temporary directories are one kind *)
(* here, Regenerable (the code's classes, src/server/housekeeping.cpp      *)
(* classify, are its unit tests'); a source tree, an AI's memory or cairns *)
(* are "source": no class at all.                                          *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, TLC

CONSTANTS Dirs,          \* the directories
          Kind,          \* [Dirs -> {"build", "cache", "temp", "clone", "source"}]
          Managed,       \* [Dirs -> BOOLEAN]: strictly inside a managed root, in no keep
          ClonesRemove   \* housekeeping.remove.clones (off by default: clones are listed only)

Regenerable == {"build", "cache", "temp"}
Reasons == {"timer", "pressure", "asked"}
Whats == {"none", "start", "removed", "would", "listed", "kept"}

VARIABLES gone, busy, quiet, dirty, phase, pending, dry, low, last

vars == <<gone, busy, quiet, dirty, phase, pending, dry, low, last>>
world == <<gone, busy, quiet, dirty>>
run == <<phase, pending, dry, low>>

TypeOK ==
    /\ gone \subseteq Dirs
    /\ busy \in [Dirs -> BOOLEAN]
    /\ quiet \in [Dirs -> BOOLEAN]
    /\ dirty \in [Dirs -> BOOLEAN]
    /\ phase \in {"idle", "scan", "claim"}
    /\ pending \subseteq Dirs
    /\ dry \in BOOLEAN
    /\ low \in BOOLEAN
    /\ last \in [d : Dirs \cup {"none"}, what : Whats]

None == [d |-> "none", what |-> "none"]

Init ==
    /\ gone = {}
    /\ busy = [d \in Dirs |-> FALSE]
    /\ quiet = [d \in Dirs |-> FALSE]
    /\ dirty = [d \in Dirs |-> FALSE]
    /\ phase = "idle"
    /\ pending = {}
    /\ dry = FALSE
    /\ low = FALSE
    /\ last = None

\* The judgement, as housekeeping::judge makes it (its order of checks): there, under a root, untouched, not in use;
\* then by class.
Free(d) == d \notin gone /\ Managed[d] /\ quiet[d] /\ ~busy[d]
CloneOK(d) == Kind[d] = "clone" /\ ~dirty[d]
Eligible(d) == Free(d) /\ (Kind[d] \in Regenerable \/ (CloneOK(d) /\ ClonesRemove))
Listable(d) == Free(d) /\ CloneOK(d) /\ ~ClonesRemove

-----------------------------------------------------------------------------
(* The world *)

\* A process starts working in d, or stops.
Use(d) == d \notin gone /\ ~busy[d] /\ busy' = [busy EXCEPT ![d] = TRUE] /\ UNCHANGED <<gone, quiet, dirty, last>> /\ UNCHANGED run
Leave(d) == busy[d] /\ busy' = [busy EXCEPT ![d] = FALSE] /\ UNCHANGED <<gone, quiet, dirty, last>> /\ UNCHANGED run
\* A file in d is written: it is not quiet.
Touch(d) == d \notin gone /\ quiet' = [quiet EXCEPT ![d] = FALSE] /\ UNCHANGED <<gone, busy, dirty, last>> /\ UNCHANGED run
\* Time passes: some directories become quiet (q, the ones quiet after); none becomes touched by time alone.
Age(q) == q # quiet /\ (\A d \in Dirs : quiet[d] => q[d]) /\ quiet' = q /\ UNCHANGED <<gone, busy, dirty, last>> /\ UNCHANGED run
\* A clone gets work nobody pushed, or it is pushed.
Dirty(d) == d \notin gone /\ Kind[d] = "clone" /\ ~dirty[d] /\ dirty' = [dirty EXCEPT ![d] = TRUE]
    /\ UNCHANGED <<gone, busy, quiet, last>> /\ UNCHANGED run
Clean(d) == dirty[d] /\ dirty' = [dirty EXCEPT ![d] = FALSE] /\ UNCHANGED <<gone, busy, quiet, last>> /\ UNCHANGED run
\* A removed directory is made again (a build tree built again): new, so not quiet.
Remake(d) == d \in gone /\ gone' = gone \ {d} /\ quiet' = [quiet EXCEPT ![d] = FALSE]
    /\ UNCHANGED <<busy, dirty, last>> /\ UNCHANGED run
\* A disk runs low.
Fill == ~low /\ low' = TRUE /\ UNCHANGED <<gone, busy, quiet, dirty, phase, pending, dry, last>>

World ==
    \/ \E d \in Dirs : Use(d) \/ Leave(d) \/ Touch(d) \/ Dirty(d) \/ Clean(d) \/ Remake(d)
    \/ \E q \in [Dirs -> BOOLEAN] : Age(q)
    \/ Fill

-----------------------------------------------------------------------------
(* A run *)

\* Schedule::due and the person's `housekeep`: on the timer, when a disk is low (only then), or asked; dry or not.
Start(r, b) ==
    /\ phase = "idle"
    /\ r \in Reasons /\ b \in BOOLEAN
    /\ r = "pressure" => low
    /\ phase' = "scan"
    /\ dry' = b
    /\ last' = [d |-> "none", what |-> "start"]
    /\ UNCHANGED <<pending, low>> /\ UNCHANGED world

\* Run::scan: what may go now, listed once, with E the eligibility it lists by and L what it lists only.
ScanBy(E(_), L(_)) ==
    /\ phase = "scan"
    /\ pending' = {d \in Dirs : E(d) \/ L(d)}
    /\ phase' = "claim"
    /\ last' = None
    /\ UNCHANGED <<dry, low>> /\ UNCHANGED world

\* Run::claim: the next listed directory judged again now, then removed, said (dry), listed, or kept.
ClaimBy(E(_), L(_), d) ==
    /\ phase = "claim"
    /\ d \in pending
    /\ pending' = pending \ {d}
    /\ IF E(d)
          THEN IF dry
                  THEN last' = [d |-> d, what |-> "would"] /\ UNCHANGED gone
                  ELSE last' = [d |-> d, what |-> "removed"] /\ gone' = gone \cup {d}
          ELSE /\ last' = [d |-> d, what |-> IF L(d) THEN "listed" ELSE "kept"]
               /\ UNCHANGED gone
    /\ UNCHANGED <<busy, quiet, dirty, phase, dry, low>>

\* The run ends when nothing is left to judge; a low disk is answered (Schedule::ended; the next look sees it again).
Finish ==
    /\ phase = "claim"
    /\ pending = {}
    /\ phase' = "idle"
    /\ low' = FALSE
    /\ last' = None
    /\ UNCHANGED <<pending, dry>> /\ UNCHANGED world

Scan == ScanBy(Eligible, Listable)
Claim(d) == ClaimBy(Eligible, Listable, d)

NextWith(S, C(_), St(_, _)) ==
    \/ World
    \/ \E r \in Reasons, b \in BOOLEAN : St(r, b)
    \/ S
    \/ \E d \in Dirs : C(d)
    \/ Finish

Next == NextWith(Scan, Claim, Start)

Fairness ==
    /\ WF_vars(\E b \in BOOLEAN : Start("pressure", b))
    /\ WF_vars(Scan)
    /\ WF_vars(\E d \in Dirs : Claim(d))
    /\ WF_vars(Finish)

Spec == Init /\ [][Next]_vars /\ Fairness

-----------------------------------------------------------------------------
(* Properties *)

\* The hard one: a directory is removed only when, at that step, it is managed, of a class made again (or a clean
\* clone with clones on), untouched for the quiet time, and in no process's use.
RemovesOnlySafe ==
    [][\A d \in Dirs : (d \notin gone /\ d \in gone') =>
        /\ Managed[d]
        /\ quiet[d]
        /\ ~busy[d]
        /\ (Kind[d] \in Regenerable \/ (Kind[d] = "clone" /\ ClonesRemove /\ ~dirty[d]))]_vars

\* Nothing outside the managed directories is ever gone, nor a source tree; nor a clone while clones are listed only.
NothingOutside == \A d \in gone : Managed[d]
NeverSource == \A d \in gone : Kind[d] # "source"
ListOnlyKeepsClones == ~ClonesRemove => \A d \in gone : Kind[d] # "clone"

\* A dry run removes nothing.
DryRemovesNothing == [][(dry /\ phase # "idle") => gone' \subseteq gone]_vars

\* Every removal is said, by its own line.
RemovalSaid == [][\A d \in Dirs : (d \notin gone /\ d \in gone') => last' = [d |-> d, what |-> "removed"]]_vars

\* A low disk is answered: a run starts and ends.
PressureAnswered == low ~> ~low

\* TLC tells states apart by the model's variables: no action reads `last`, and no property reads it unprimed.
ModelView == <<gone, busy, quiet, dirty, phase, pending, dry, low>>

=============================================================================
