-------------------------------- MODULE CoreReap --------------------------------
(***************************************************************************)
(* nexus core's Process (core/platform/platform.h): spawn a child in a     *)
(* group of its own, read its exit status once, kill its group only while  *)
(* the child is ours, and leave no zombie when the Process is dropped.     *)
(*                                                                         *)
(* Per child slot: its state (none; running, meaning spawned and not yet   *)
(* reaped, alive or a zombie; reaped; dropped), whether its input was      *)
(* closed (it will then exit by itself), whether its group was killed,     *)
(* the status read, how many times it was read, and whether its process id *)
(* has been taken by another process since it was reaped. Actions: spawn,  *)
(* end (close its input), kill_group, poll that finds it running, reap     *)
(* (wait, or poll that finds it ended) with the status the OS gives, a     *)
(* kill_group refused, drop (the Process destroyed), and the OS giving a   *)
(* reaped child's id to another process.                                   *)
(*                                                                         *)
(* Mode "core" is the code. The reversed witnesses (witnesses/):            *)
(*   "killreaped" kill_group after the reap: the id may name a stranger     *)
(*                by then (NoStrangerKilled fails)                         *)
(*   "nowait"     drop without kill and wait: a zombie, and its group,     *)
(*                outlive the Process (NoZombie fails)                     *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Children, Mode, MaxLives

ASSUME Mode \in {"core", "killreaped", "nowait"}

VARIABLES
    state,     \* state[c]: "none", "running", "reaped" or "dropped"
    ended,     \* ended[c]: its input is closed; it exits by itself
    killed,    \* killed[c]: kill_group reached its group while it was ours
    status,    \* status[c]: "none", "exit" or "killed": what the reap read
    reads,     \* reads[c]: how many times a status was read this life
    reused,    \* reused[c]: since the reap, its id names another process
    lives,     \* lives[c]: how many children the slot has had
    zombies,   \* children dropped unreaped
    stranger   \* a kill reached a process that was not ours

vars == <<state, ended, killed, status, reads, reused, lives, zombies, stranger>>

Init ==
    /\ state = [c \in Children |-> "none"]
    /\ ended = [c \in Children |-> FALSE]
    /\ killed = [c \in Children |-> FALSE]
    /\ status = [c \in Children |-> "none"]
    /\ reads = [c \in Children |-> 0]
    /\ reused = [c \in Children |-> FALSE]
    /\ lives = [c \in Children |-> 0]
    /\ zombies = {}
    /\ stranger = FALSE

Spawn(c) ==
    /\ state[c] \in {"none", "reaped", "dropped"} /\ lives[c] < MaxLives
    /\ state' = [state EXCEPT ![c] = "running"]
    /\ ended' = [ended EXCEPT ![c] = FALSE]
    /\ killed' = [killed EXCEPT ![c] = FALSE]
    /\ status' = [status EXCEPT ![c] = "none"]
    /\ reads' = [reads EXCEPT ![c] = 0]
    /\ reused' = [reused EXCEPT ![c] = FALSE]
    /\ lives' = [lives EXCEPT ![c] = lives[c] + 1]
    /\ zombies' = zombies \ {c}
    /\ UNCHANGED stranger

End(c) ==
    /\ state[c] = "running" /\ ~ended[c]
    /\ ended' = [ended EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, killed, status, reads, reused, lives, zombies, stranger>>

\* kill(-pid, SIGKILL) (TerminateJobObject on Windows). Unreaped, the id is still the child's own.
KillGroup(c) ==
    /\ state[c] = "running" \/ (Mode = "killreaped" /\ state[c] = "reaped")
    /\ IF state[c] = "running"
         THEN /\ killed' = [killed EXCEPT ![c] = TRUE]
              /\ UNCHANGED stranger
         ELSE /\ stranger' = (stranger \/ reused[c])
              /\ UNCHANGED killed
    /\ UNCHANGED <<state, ended, status, reads, reused, lives, zombies>>

\* kill_group, poll or wait on a child that is not ours: refused (closed), nothing changes.
Refused(c) ==
    /\ state[c] # "running"
    /\ UNCHANGED vars

\* poll: the child has not ended yet.
PollRunning(c) ==
    /\ state[c] = "running"
    /\ UNCHANGED vars

\* What the OS can report: killed if its group was killed, its own exit if its input was closed (either, when both).
Statuses(c) == (IF killed[c] THEN {"killed"} ELSE {}) \cup (IF ended[c] THEN {"exit"} ELSE {})

\* waitpid (WaitForSingleObject and GetExitCodeProcess): the status, read once.
Reap(c, s) ==
    /\ state[c] = "running"
    /\ s \in Statuses(c)
    /\ state' = [state EXCEPT ![c] = "reaped"]
    /\ status' = [status EXCEPT ![c] = s]
    /\ reads' = [reads EXCEPT ![c] = reads[c] + 1]
    /\ UNCHANGED <<ended, killed, reused, lives, zombies, stranger>>

\* The Process is destroyed: an unreaped child's group is killed and the child reaped (Mode "nowait": left).
Drop(c) ==
    /\ state[c] \in {"running", "reaped"}
    /\ state' = [state EXCEPT ![c] = "dropped"]
    /\ IF state[c] = "running" /\ Mode = "nowait"
         THEN /\ zombies' = zombies \cup {c}
              /\ UNCHANGED <<killed, status, reads>>
         ELSE IF state[c] = "running"
           THEN /\ killed' = [killed EXCEPT ![c] = TRUE]
                /\ status' = [status EXCEPT ![c] = "killed"]
                /\ reads' = [reads EXCEPT ![c] = reads[c] + 1]
                /\ UNCHANGED zombies
           ELSE UNCHANGED <<killed, status, reads, zombies>>
    /\ UNCHANGED <<ended, reused, lives, stranger>>

\* The OS gives a reaped child's id to another process.
Reuse(c) ==
    /\ state[c] = "reaped" /\ ~reused[c]
    /\ reused' = [reused EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, ended, killed, status, reads, lives, zombies, stranger>>

Next == \E c \in Children :
    \/ Spawn(c) \/ End(c) \/ KillGroup(c) \/ PollRunning(c) \/ Drop(c) \/ Reuse(c)
    \/ \E s \in {"exit", "killed"} : Reap(c, s)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ state \in [Children -> {"none", "running", "reaped", "dropped"}]
    /\ status \in [Children -> {"none", "exit", "killed"}]
    /\ reads \in [Children -> 0..2]

\* A kill never reaches a process that is not ours.
NoStrangerKilled == ~stranger

\* A status is read at most once per child.
StatusOnce == \A c \in Children : reads[c] <= 1

\* No zombie outlives its Process.
NoZombie == zombies = {}

\* A child is reaped with a status only from a group it could have ended by.
StatusTrue == \A c \in Children : state[c] = "reaped" => status[c] # "none"
=============================================================================
