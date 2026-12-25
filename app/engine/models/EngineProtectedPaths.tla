------------------------ MODULE EngineProtectedPaths ------------------------
(* A project's protected paths while commands run in it (app/engine/protected_paths.h ProtectedProject). Each command
   enters before it starts and leaves once its processes have ended; meanwhile it may change a path. *)
EXTENDS Naturals, FiniteSets

CONSTANTS
    Runs,
    Fault  \* "none" | "own_before": each command is held to what it found itself

VARIABLES
    file,    \* {"good","bad","gone"}  what is on the disk; "good" is the person's
    before,  \* [Runs -> the file as it was read for that command]
    inside,  \* the commands that run
    said     \* whether the last to leave was told of a change

vars == <<file, before, inside, said>>
Init == file = "good" /\ before = [r \in Runs |-> "good"] /\ inside = {} /\ said = FALSE

Enter(r) ==
    /\ r \notin inside
    /\ inside' = inside \cup {r}
    /\ before' = [before EXCEPT ![r] = IF inside = {} \/ Fault = "own_before" THEN file ELSE before[CHOOSE o \in inside : TRUE]]
    /\ UNCHANGED <<file, said>>
Change(r, v) ==
    /\ r \in inside
    /\ file' = v
    /\ UNCHANGED <<before, inside, said>>
Leave(r) ==
    /\ r \in inside
    /\ inside' = inside \ {r}
    /\ said' = (file /= before[r])
    /\ file' = before[r]
    /\ UNCHANGED before
\* A stopped command that is not the last looks at nothing: nobody is told, and the last puts it right.
Stopped(r) ==
    /\ r \in inside
    /\ inside /= {r}
    /\ inside' = inside \ {r}
    /\ said' = FALSE
    /\ UNCHANGED <<file, before>>
Next == \E r \in Runs : Enter(r) \/ Leave(r) \/ Stopped(r) \/ \E v \in {"good", "bad", "gone"} : Change(r, v)
Spec == Init /\ [][Next]_vars

TypeOK == file \in {"good", "bad", "gone"} /\ inside \subseteq Runs /\ said \in BOOLEAN
\* When no command runs, the path is the person's.
PutBack == inside = {} => file = "good"
HeldToOne == \A r \in inside : before[r] = "good"
=============================================================================
