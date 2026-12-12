------------------------------- MODULE CoreLock -------------------------------
(***************************************************************************)
(* nexus core's single-owner lock (core/platform/platform.h, Lock;          *)
(* posix.cpp: flock on a file opened O_CLOEXEC and never unlinked;          *)
(* win32.cpp: LockFileEx on a handle that is not inheritable).              *)
(*                                                                         *)
(* The state it owns: the file the lock path names, each process's open    *)
(* descriptor, which open descriptions the OS counts as holding the lock,   *)
(* what each process's Lock believes, and the children that hold a copy    *)
(* of a descriptor. Actions: try_acquire in its two halves (open, then      *)
(* flock or busy), release, a child spawned while holding, its exit, and    *)
(* a process's death and restart.                                          *)
(*                                                                         *)
(* Mode "flock" is the code. The reversed witnesses (witnesses/):           *)
(*   "unlink"  release unlinks the lock file: a process holding a           *)
(*             descriptor on the old file and one on the new both hold      *)
(*             the lock (Mutex fails)                                      *)
(*   "inherit" the descriptor is inherited by a child: the holder dies,     *)
(*             the child keeps the lock, nobody believes it holds it        *)
(*             (NoWedge fails)                                             *)
(*   "dirlock" a mkdir lock: the holder dies and the directory stays        *)
(*             (NoWedge fails)                                             *)
(*   "noflock" opens without flock: two processes both believe they hold   *)
(*             the lock (Mutex fails)                                      *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Procs, Mode, MaxFiles

ASSUME Mode \in {"flock", "unlink", "inherit", "dirlock", "noflock"}

VARIABLES
    file,      \* the file the lock path names: 0 for none
    made,      \* how many files have been made at the path
    opened,    \* opened[p]: the file p's lock descriptor is open on, 0 for none
    held,      \* held[f]: the processes whose open description of f holds the lock
    believes,  \* believes[p]: p's Lock says held
    alive,     \* alive[p]
    child      \* child[p]: a child of p holds a copy of p's lock descriptor

vars == <<file, made, opened, held, believes, alive, child>>

Files == 1..MaxFiles

Init ==
    /\ file = 0
    /\ made = 0
    /\ opened = [p \in Procs |-> 0]
    /\ held = [f \in Files |-> {}]
    /\ believes = [p \in Procs |-> FALSE]
    /\ alive = [p \in Procs |-> TRUE]
    /\ child = [p \in Procs |-> FALSE]

\* try_acquire, first half: open the path, creating the file when the path names none.
Open(p) ==
    /\ alive[p] /\ ~believes[p] /\ opened[p] = 0
    /\ IF file = 0
         THEN /\ made < MaxFiles
              /\ file' = made + 1
              /\ made' = made + 1
         ELSE UNCHANGED <<file, made>>
    /\ opened' = [opened EXCEPT ![p] = file']
    /\ UNCHANGED <<held, believes, alive, child>>

\* try_acquire, second half: flock(LOCK_EX | LOCK_NB). Busy closes the descriptor and refuses.
Flock(p) ==
    /\ alive[p] /\ ~believes[p] /\ opened[p] # 0
    /\ LET f == opened[p] IN
         IF held[f] = {} \/ Mode = "noflock"
           THEN /\ held' = [held EXCEPT ![f] = held[f] \cup {p}]
                /\ believes' = [believes EXCEPT ![p] = TRUE]
                /\ UNCHANGED opened
           ELSE /\ opened' = [opened EXCEPT ![p] = 0]
                /\ UNCHANGED <<held, believes>>
    /\ UNCHANGED <<file, made, alive, child>>

\* release: empty the holder's id, unlock, close (Mode "unlink": and unlink the path).
Release(p) ==
    /\ alive[p] /\ believes[p]
    /\ held' = [held EXCEPT ![opened[p]] = held[opened[p]] \ {p}]
    /\ believes' = [believes EXCEPT ![p] = FALSE]
    /\ opened' = [opened EXCEPT ![p] = 0]
    /\ file' = IF Mode = "unlink" THEN 0 ELSE file
    /\ UNCHANGED <<made, alive, child>>

\* The holder spawns a child. Only an inherited descriptor gives the child a copy; with O_CLOEXEC (or a handle that
\* is not inheritable) nothing changes.
Spawn(p) ==
    /\ Mode = "inherit"
    /\ alive[p] /\ believes[p] /\ ~child[p]
    /\ child' = [child EXCEPT ![p] = TRUE]
    /\ UNCHANGED <<file, made, opened, held, believes, alive>>

\* The child ends: its copy closes, and with it the lock when it was the last copy.
ChildExit(p) ==
    /\ child[p]
    /\ child' = [child EXCEPT ![p] = FALSE]
    /\ held' = IF alive[p] THEN held ELSE [f \in Files |-> held[f] \ {p}]
    /\ UNCHANGED <<file, made, opened, believes, alive>>

\* The process dies, however: the OS closes its descriptors, which releases a lock no child holds a copy of. A
\* directory made by mkdir stays.
Crash(p) ==
    /\ alive[p]
    /\ alive' = [alive EXCEPT ![p] = FALSE]
    /\ believes' = [believes EXCEPT ![p] = FALSE]
    /\ opened' = [opened EXCEPT ![p] = 0]
    /\ held' = IF Mode = "dirlock" \/ child[p] THEN held ELSE [f \in Files |-> held[f] \ {p}]
    /\ UNCHANGED <<file, made, child>>

Restart(p) ==
    /\ ~alive[p]
    /\ alive' = [alive EXCEPT ![p] = TRUE]
    /\ UNCHANGED <<file, made, opened, held, believes, child>>

Next == \E p \in Procs :
    Open(p) \/ Flock(p) \/ Release(p) \/ Spawn(p) \/ ChildExit(p) \/ Crash(p) \/ Restart(p)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ file \in 0..MaxFiles /\ made \in 0..MaxFiles
    /\ opened \in [Procs -> 0..MaxFiles]
    /\ held \in [Files -> SUBSET Procs]
    /\ believes \in [Procs -> BOOLEAN] /\ alive \in [Procs -> BOOLEAN] /\ child \in [Procs -> BOOLEAN]

\* At most one process believes it holds the lock.
Mutex == Cardinality({p \in Procs : believes[p]}) <= 1

\* The OS counts the lock held only for a process that believes it holds it: a death never leaves a lock nobody holds,
\* so the next try_acquire after a crash succeeds.
NoWedge == \A f \in Files : \A p \in held[f] : believes[p]

\* A process that believes it holds the lock holds it on the file the path names.
Holds == \A p \in Procs : believes[p] => (p \in held[opened[p]] /\ (Mode = "unlink" \/ opened[p] = file))
=============================================================================
