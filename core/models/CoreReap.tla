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
(* kill_group refused, drop (the Process destroyed), the OS giving a       *)
(* reaped child's id to another process, and the child leaving its group   *)
(* (setsid or setpgid: daemons and some shells do).                        *)
(*                                                                         *)
(* Mode "core" is the code. The reversed witnesses (witnesses/):            *)
(*   "killreaped" kill_group after the reap: the id may name a stranger     *)
(*                by then (NoStrangerKilled fails)                         *)
(*   "nowait"     drop without kill and wait: a zombie, and its group,     *)
(*                outlive the Process (NoZombie fails)                     *)
(*   "grouponly"  kill_group kills the group alone, not the child by its   *)
(*                id: a child that left the group is not killed, and the   *)
(*                drop's wait for it never ends (NoHang fails)             *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Children, Mode, MaxLives

ASSUME Mode \in {"core", "killreaped", "nowait", "grouponly"}

VARIABLES
    state,     \* state[c]: "none", "running", "reaped" or "dropped"
    ended,     \* ended[c]: its input is closed; it exits by itself
    killed,    \* killed[c]: kill_group reached its group while it was ours
    status,    \* status[c]: "none", "exit" or "killed": what the reap read
    reads,     \* reads[c]: how many times a status was read this life
    reused,    \* reused[c]: since the reap, its id names another process
    lives,     \* lives[c]: how many children the slot has had
    left,      \* left[c]: the child left its group (setsid, setpgid)
    zombies,   \* children dropped unreaped
    stranger,  \* a kill reached a process that was not ours
    hung       \* a drop waits for a child nothing will end

vars == <<state, ended, killed, status, reads, reused, lives, left, zombies, stranger, hung>>

Init ==
    /\ state = [c \in Children |-> "none"]
    /\ ended = [c \in Children |-> FALSE]
    /\ killed = [c \in Children |-> FALSE]
    /\ status = [c \in Children |-> "none"]
    /\ reads = [c \in Children |-> 0]
    /\ reused = [c \in Children |-> FALSE]
    /\ lives = [c \in Children |-> 0]
    /\ left = [c \in Children |-> FALSE]
    /\ zombies = {}
    /\ stranger = FALSE
    /\ hung = FALSE

Spawn(c) ==
    /\ state[c] \in {"none", "reaped", "dropped"} /\ lives[c] < MaxLives
    /\ state' = [state EXCEPT ![c] = "running"]
    /\ ended' = [ended EXCEPT ![c] = FALSE]
    /\ killed' = [killed EXCEPT ![c] = FALSE]
    /\ status' = [status EXCEPT ![c] = "none"]
    /\ reads' = [reads EXCEPT ![c] = 0]
    /\ reused' = [reused EXCEPT ![c] = FALSE]
    /\ lives' = [lives EXCEPT ![c] = lives[c] + 1]
    /\ left' = [left EXCEPT ![c] = FALSE]
    /\ zombies' = zombies \ {c}
    /\ UNCHANGED <<stranger, hung>>

End(c) ==
    /\ state[c] = "running" /\ ~ended[c]
    /\ ended' = [ended EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, killed, status, reads, reused, lives, left, zombies, stranger, hung>>

\* The child leaves the group it was spawned to lead. (Windows: a job cannot be left without the breakaway right,
\* which core's job does not give; the model holds for both.)
Leave(c) ==
    /\ state[c] = "running" /\ ~left[c]
    /\ left' = [left EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, ended, killed, status, reads, reused, lives, zombies, stranger, hung>>

\* Whether kill_group reaches the child itself: kill(-pid) and kill(pid) (TerminateJobObject on Windows) do;
\* kill(-pid) alone ("grouponly") misses a child that left the group.
KillReaches(c) == ~(Mode = "grouponly" /\ left[c])

\* kill_group. Unreaped, the id is still the child's own.
KillGroup(c) ==
    /\ state[c] = "running" \/ (Mode = "killreaped" /\ state[c] = "reaped")
    /\ IF state[c] = "running"
         THEN /\ killed' = [killed EXCEPT ![c] = killed[c] \/ KillReaches(c)]
              /\ UNCHANGED stranger
         ELSE /\ stranger' = (stranger \/ reused[c])
              /\ UNCHANGED killed
    /\ UNCHANGED <<state, ended, status, reads, reused, lives, left, zombies, hung>>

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
    /\ UNCHANGED <<ended, killed, reused, lives, left, zombies, stranger, hung>>

\* The Process is destroyed: an unreaped child is killed (kill_group) and reaped (Mode "nowait": left as it is). The
\* reap's wait ends only if the kill reached the child or it ends by itself; otherwise the drop hangs.
Drop(c) ==
    /\ state[c] \in {"running", "reaped"}
    /\ state' = [state EXCEPT ![c] = "dropped"]
    /\ IF state[c] = "running" /\ Mode = "nowait"
         THEN /\ zombies' = zombies \cup {c}
              /\ UNCHANGED <<killed, status, reads, hung>>
         ELSE IF state[c] = "running"
           THEN /\ killed' = [killed EXCEPT ![c] = killed[c] \/ KillReaches(c)]
                /\ hung' = (hung \/ ~(killed'[c] \/ ended[c]))
                /\ status' = [status EXCEPT ![c] = IF killed'[c] THEN "killed" ELSE "exit"]
                /\ reads' = [reads EXCEPT ![c] = reads[c] + 1]
                /\ UNCHANGED zombies
           ELSE UNCHANGED <<killed, status, reads, zombies, hung>>
    /\ UNCHANGED <<ended, reused, lives, left, stranger>>

\* The OS gives a reaped child's id to another process.
Reuse(c) ==
    /\ state[c] = "reaped" /\ ~reused[c]
    /\ reused' = [reused EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<state, ended, killed, status, reads, lives, left, zombies, stranger, hung>>

Next == \E c \in Children :
    \/ Spawn(c) \/ End(c) \/ Leave(c) \/ KillGroup(c) \/ PollRunning(c) \/ Drop(c) \/ Reuse(c)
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

\* Dropping a Process always ends: its wait is for a child the kill reached or that ends by itself.
NoHang == ~hung

\* A child is reaped with a status only from a group it could have ended by.
StatusTrue == \A c \in Children : state[c] = "reaped" => status[c] # "none"
=============================================================================
