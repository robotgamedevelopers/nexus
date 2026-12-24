----------------------------- MODULE AppOwedWork -----------------------------
(***************************************************************************)
(* What a server's restart leaves owed to one AI's session, and how it     *)
(* starts by itself (DriverSessionManager: recover_from_store marks it,    *)
(* start_owed_work starts it), as v1.0.80's Supervisor constructor         *)
(* (src/server/supervisor.cpp:171-192) and Drivers::start.                 *)
(*                                                                         *)
(* The server stops at any point (Restart: a crash, a kill, a power loss) *)
(* and the next one opens the same record. Work it cut, an open turn or   *)
(* background work, is told to go on ("w", the server's own word), ahead   *)
(* of what waits, unless the person had stopped the AI or a "w" waits      *)
(* already. Then, while prompts wait, each poll of a session with no       *)
(* driver starts one and gives it the first, up to MaxFails failed starts. *)
(* A stopped AI stays stopped: its work goes behind the person's prompt.  *)
(*                                                                         *)
(* Credits, sign-in and the wait after a /restart also keep it back; they  *)
(* are left to tests/owed_work_test.cpp and to AppDrivers.tla.             *)
(*                                                                         *)
(* Fault names a reversed witness: "neverstarts" (v2 before: what waits,   *)
(* waits for a prompt), "startsstopped", "toldtwice" (a "w" at every    *)
(* restart one waits through), "forgetschildren" (background work leaves no mark), and    *)
(* "startsforever" (failed starts are not counted out).                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue, MaxFails, Fault

ASSUME Fault \in {"none", "neverstarts", "startsstopped", "toldtwice", "forgetschildren", "startsforever"}

VARIABLES
    alive,      \* a driver runs (SessionSnapshot::driver_alive)
    turn,       \* the open turn: "none", "w" (the server's), "p" (the person's), "m" (another AI's)
    kids,       \* background work runs (child_count > 0)
    queue,      \* what waits, oldest first (SessionSnapshot::queue)
    stopped,    \* stopped by the person
    fails,      \* failed starts in a row
    held,       \* no more starts until a prompt (starts_held)
    owed,       \* Runtime::work_owed
    seen,       \* a poll has said, since this server started, that the old driver is gone (Runtime::polled_since_open)
    missed,     \* history: a poll that could start what was owed did not
    broke,      \* history: a poll opened a turn on a stopped AI
    untold      \* history: a restart cut work and left no word of it

vars == <<alive, turn, kids, queue, stopped, fails, held, owed, seen, missed, broke, untold>>
hist == <<seen, missed, broke, untold>>

Kinds == {"w", "p", "m"}

TypeOK ==
    /\ alive \in BOOLEAN /\ kids \in BOOLEAN /\ stopped \in BOOLEAN /\ held \in BOOLEAN /\ owed \in BOOLEAN
    /\ seen \in BOOLEAN
    /\ turn \in Kinds \cup {"none"}
    /\ Len(queue) <= MaxQueue + 1 /\ \A n \in 1..Len(queue) : queue[n] \in Kinds
    /\ (turn # "none" \/ kids) => alive

Init ==
    /\ alive = FALSE /\ turn = "none" /\ kids = FALSE /\ queue = <<>> /\ stopped = FALSE
    /\ fails = 0 /\ held = FALSE /\ owed = FALSE /\ seen = FALSE
    /\ missed = FALSE /\ broke = FALSE /\ untold = FALSE

\* The person's prompt. Behind an open turn it waits, first if it ends a stop; at rest it opens a turn, or what waited
\* before it does.
Person ==
    /\ Len(queue) < MaxQueue
    /\ stopped' = FALSE /\ held' = FALSE
    /\ fails' = IF held THEN 0 ELSE fails
    /\ IF turn # "none"
       THEN /\ queue' = IF stopped THEN <<"p">> \o queue ELSE Append(queue, "p")
            /\ UNCHANGED <<alive, turn, owed>>
       ELSE /\ alive' = TRUE /\ owed' = FALSE
            /\ IF stopped \/ queue = <<>>
               THEN turn' = "p" /\ UNCHANGED queue
               ELSE turn' = Head(queue) /\ queue' = Append(Tail(queue), "p")
    /\ UNCHANGED <<kids, hist>>

\* Another AI's message given to a session with a turn open, or to a stopped one: it waits.
Peer ==
    /\ turn # "none" \/ stopped
    /\ Len(queue) < MaxQueue - 1     \* the bound leaves room for the person's prompt, which ends a stop
    /\ queue' = Append(queue, "m")
    /\ held' = FALSE /\ fails' = IF held THEN 0 ELSE fails
    /\ UNCHANGED <<alive, turn, kids, stopped, owed, hist>>

\* The driver ends its turn; the next that waits opens, but not on a stopped AI.
EndTurn ==
    /\ turn # "none"
    /\ fails' = 0
    /\ IF stopped \/ queue = <<>>
       THEN turn' = "none" /\ UNCHANGED queue
       ELSE turn' = Head(queue) /\ queue' = Tail(queue)
    /\ UNCHANGED <<alive, kids, stopped, held, owed, hist>>

Kids == alive /\ kids' = ~kids /\ UNCHANGED <<alive, turn, queue, stopped, fails, held, owed, hist>>

\* The person's /stop: only other AIs' messages are kept. The turn runs on until its driver ends it.
Stop ==
    /\ stopped' = TRUE
    /\ queue' = SelectSeq(queue, LAMBDA k : k = "m")
    /\ UNCHANGED <<alive, turn, kids, fails, held, owed, hist>>

Told(q) == q # <<>> /\ Head(q) = "w"

Restart ==
    LET cut == turn # "none" \/ kids
        marked == turn # "none" \/ (kids /\ Fault # "forgetschildren")
        again == Fault = "toldtwice" /\ Told(queue)
        q == IF ~stopped /\ ((marked /\ ~Told(queue)) \/ again) THEN <<"w">> \o queue ELSE queue
    IN /\ queue' = q
       /\ owed' = (q # <<>>)
       /\ alive' = FALSE /\ turn' = "none" /\ kids' = FALSE /\ fails' = 0 /\ held' = FALSE
       /\ seen' = FALSE
       /\ untold' = (untold \/ (cut /\ ~stopped /\ ~Told(q)))
       /\ UNCHANGED <<stopped, missed, broke>>

\* A poll. `starts`: whether a driver can start now. The first after the server's start that finds something owed starts
\* nothing: it says to the bus that the old driver is gone, before a fresh one takes its place.
FirstPoll == ~alive /\ owed /\ ~seen

Poll(starts) ==
    IF FirstPoll THEN seen' = TRUE /\ UNCHANGED <<alive, turn, kids, queue, stopped, fails, held, owed, missed, broke, untold>> ELSE
    LET due == ~alive /\ owed /\ queue # <<>> /\ ~stopped /\ ~held
        goes == Fault # "neverstarts" /\
                (due \/ (Fault = "startsstopped" /\ ~alive /\ owed /\ queue # <<>> /\ stopped))
    IN /\ broke' = (broke \/ (goes /\ stopped /\ starts))
       /\ IF ~goes
          THEN /\ owed' = (owed /\ (alive \/ Fault = "neverstarts"))
               /\ UNCHANGED <<alive, turn, queue, fails, held>>
          ELSE IF starts
          THEN /\ alive' = TRUE /\ turn' = Head(queue) /\ queue' = Tail(queue) /\ owed' = FALSE
               /\ UNCHANGED <<fails, held>>
          ELSE /\ fails' = fails + 1
               /\ held' = (fails + 1 >= MaxFails /\ Fault # "startsforever")
               /\ UNCHANGED <<alive, turn, queue, owed>>
       /\ UNCHANGED <<kids, stopped, untold, seen>>
       \* Judged by what came of it, not by what the step meant to do.
       /\ missed' = (missed \/ (starts /\ ~alive /\ queue # <<>> /\ ~stopped /\ ~held /\ turn' = "none"))

Next == Person \/ Peer \/ EndTurn \/ Kids \/ Stop \/ Restart \/ Poll(TRUE) \/ Poll(FALSE)

Spec == Init /\ [][Next]_vars

\* What a restart left owed starts at the first poll after that one that can start it, with nobody prompting.
OwedStarts == ~missed
StoppedOpensNothing == ~broke
\* One word to go on at a time, however often the server restarts.
ToldOnce == Len(SelectSeq(queue, LAMBDA k : k = "w")) <= 1
CutIsTold == ~untold
StartsBounded == fails <= MaxFails
=============================================================================
