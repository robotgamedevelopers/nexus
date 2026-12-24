---------------------------- MODULE AppSessionGoal ----------------------------
(* The goal nexus shows for a Codex session is the one Codex holds            *)
(* (app/drivers/session_goal.cpp DriverSessionManager::goal_reported,          *)
(* app/drivers/adapters.cpp CodexGoalTracker, encode_goal_query,               *)
(* take_codex_goal_answer). Codex tells every change of its goal, and a driver *)
(* that attaches to the thread asks once for the goal it holds already. Codex  *)
(* reads its answer at one moment and writes it at another, so a notification  *)
(* can overtake it: the question's id carries the count of notifications read  *)
(* when it was asked, and an answer that comes at another count is dropped.    *)
(* The goal shown is stored with the session; what is on the wire dies with    *)
(* the driver. "" is no goal (none, met, paused, blocked or limited).          *)
EXTENDS Naturals, Sequences

CONSTANTS Goals, MaxChanges, MaxDeaths,
          Fault    \* "none"; "late": an overtaken answer is taken; "noask": a driver that attaches asks nothing

VARIABLES
    held,       \* the goal the Codex thread holds
    up,         \* a driver is attached
    asked,      \* its question waits to be read by Codex
    answer,     \* the answer Codex has read and not written yet: a sequence of none or one
    wire,       \* what Codex wrote and nexus has not read: [kind, v, rev]
    rev,        \* the notifications this driver has read (CodexGoalTracker::revision)
    last,       \* this driver's last reading: "unknown", "" or a goal (its status and objective)
    shown,      \* SessionSnapshot::goal, as stored
    changes, deaths

vars == <<held, up, asked, answer, wire, rev, last, shown, changes, deaths>>
Values == Goals \cup {""}

Init ==
    /\ held = "" /\ up = FALSE /\ asked = FALSE /\ answer = <<>> /\ wire = <<>> /\ rev = 0
    /\ last = "unknown" /\ shown = "" /\ changes = 0 /\ deaths = 0

\* A driver starts and opens the thread (start_driver, advance_codex_boot).
Attach ==
    /\ ~up /\ up' = TRUE
    /\ asked' = (Fault # "noask") /\ answer' = <<>> /\ wire' = <<>> /\ rev' = 0 /\ last' = "unknown"
    /\ UNCHANGED <<held, shown, changes, deaths>>

\* The person or the AI sets, replaces or clears the goal in Codex, or it is met.
Change(v) ==
    /\ up /\ v \in Values /\ v # held
    /\ held' = v /\ wire' = Append(wire, [kind |-> "notice", v |-> v, rev |-> 0]) /\ changes' = changes + 1
    /\ UNCHANGED <<up, asked, answer, rev, last, shown, deaths>>

\* Codex reads the question, and its answer is the goal of this moment.
Look ==
    /\ up /\ asked
    /\ asked' = FALSE /\ answer' = <<[kind |-> "answer", v |-> held, rev |-> 0]>>
    /\ UNCHANGED <<held, up, wire, rev, last, shown, changes, deaths>>

Answer ==
    /\ up /\ answer # <<>>
    /\ wire' = wire \o answer /\ answer' = <<>>
    /\ UNCHANGED <<held, up, asked, rev, last, shown, changes, deaths>>

\* nexus reads one line. The goal is written only when this driver's reading changes.
Read ==
    /\ up /\ wire # <<>>
    /\ LET m == Head(wire)
           taken == m.kind = "notice" \/ m.rev = rev \/ Fault = "late"
       IN /\ rev' = IF m.kind = "notice" THEN rev + 1 ELSE rev
          /\ last' = IF taken THEN m.v ELSE last
          /\ shown' = IF taken /\ m.v # last THEN m.v ELSE shown
    /\ wire' = Tail(wire)
    /\ UNCHANGED <<held, up, asked, answer, changes, deaths>>

\* The driver dies; Codex keeps the thread's goal, and nexus what it showed.
Die ==
    /\ up /\ up' = FALSE
    /\ asked' = FALSE /\ answer' = <<>> /\ wire' = <<>> /\ rev' = 0 /\ last' = "unknown" /\ deaths' = deaths + 1
    /\ UNCHANGED <<held, shown, changes>>

\* The server restarts with no driver up: the session comes back from the store.
Reopen == ~up /\ UNCHANGED vars

\* /clear: a new conversation, so a new thread, which holds no goal (clear_session_context).
Clear ==
    /\ held' = "" /\ up' = FALSE /\ asked' = FALSE /\ answer' = <<>> /\ wire' = <<>> /\ rev' = 0
    /\ last' = "unknown" /\ shown' = "" /\ deaths' = deaths + 1
    /\ UNCHANGED changes

Next ==
    \/ Attach \/ Look \/ Answer \/ Read \/ Reopen
    \/ (changes < MaxChanges /\ \E v \in Values : Change(v))
    \/ (deaths < MaxDeaths /\ (Die \/ Clear))

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ held \in Values /\ shown \in Values /\ last \in Values \cup {"unknown"}
    /\ up \in BOOLEAN /\ asked \in BOOLEAN /\ Len(answer) <= 1 /\ rev \in Nat
    /\ (~up => (~asked /\ answer = <<>> /\ wire = <<>>))

\* With everything Codex said read, the goal shown is the one it holds: never one that ended, never none for one it has.
ShownIsHeld == (up /\ ~asked /\ answer = <<>> /\ wire = <<>>) => shown = held
=============================================================================
