------------------------------ MODULE JobSweep ------------------------------
(***************************************************************************)
(* The sweep of an AI's automatic nexus_ssh declarations (row 1.19, jobs   *)
(* part 2; app/broker/ssh_job_sweep.h JobSweeper). Ported from v1.0.80:    *)
(* drivers/rpc/nexus_rpc/broker_tools.py sweep_ssh_jobs and JobSweeper     *)
(* (:1647-1806), drivers/claude/src/broker.ts, and the sweep's part of     *)
(* models/StopGrey.tla (Declare, JobEnds, Ended, Sweep, FinishedReleased,  *)
(* its witnesses WStopGreyKilledRunning and WStopGreyUnknownHeld; v1       *)
(* b7ceed2eb, #2101).                                                      *)
(*                                                                         *)
(* Each declaration (Decls: slots, reused once released) is of a job on a  *)
(* machine (HostOf): running, exited, killed (its wrapper died before it   *)
(* wrote an exit code) or unknown (the machine has no record of it: it was *)
(* collected over a day ago, or the AI now reaches the machine as another  *)
(* login than the one it ran as). The sweep runs at each turn's start and  *)
(* end (a kick: a fresh sweep in place of any under way), and again while  *)
(* any declaration stays held: Every after a sweep at whose end fewer were *)
(* held than at the last one's, twice the last wait after one with no      *)
(* fewer, up to Longest; it stops when none is held.                       *)
(*                                                                         *)
(* A sweep asks at most Most declarations, one at a time, each a wait of   *)
(* no seconds on its machine, in the ask order: declarations never asked   *)
(* first (fresh, in the order they were made), then the rest, the one      *)
(* asked longest ago first (order). v1 always took the ledger's first 32,  *)
(* its ledger holding 32 at most; v2's ledger has no such count, so the    *)
(* sweep goes round: every declaration is asked in its turn.               *)
(*                                                                         *)
(* One try a machine a sweep: a machine that did not answer (unreached)    *)
(* keeps its other declarations held, unasked, until the next sweep. The   *)
(* machine's answer releases a job that exited (a killed one too: a wait   *)
(* finds no process naming its directory) and one it has no record of:     *)
(* asked again, it would be refused the same way for ever (2026-12-18: 18  *)
(* jobs run as one login, asked as another every sweep for 16 hours,       *)
(* 2,579 refused waits). A job still running and one on a machine not      *)
(* reached stay held: nothing is guessed. A release the ledger does not    *)
(* take (ok FALSE) leaves the declaration held.                            *)
(*                                                                         *)
(* An ask is answered later (the async job coordinator). Its declaration   *)
(* may be released meanwhile, by the AI's own wait or nexus_own release    *)
(* (OwnRelease): the ask is then dead, and its answer releases nothing (a  *)
(* declaration is named by its own id, never reused; its slot may be).     *)
(* A kick drops the ask under way: its answer, when it comes, is stale and *)
(* changes nothing (no step here; the trace's "stale" record stutters).    *)
(*                                                                         *)
(* Faults, each a reversed witness (models/witnesses/WJobSweep*.cfg):      *)
(*   "unknownHeld"  a job its machine has no record of held, and asked     *)
(*                  again every sweep, for ever (v1 WStopGreyUnknownHeld): *)
(*                  FinishedReleased                                       *)
(*   "staleActs"    a dead ask's answer acts on whatever its slot now      *)
(*                  holds: NeverReleasesRunning                            *)
(*   "noBackoff"    every wait is Every, released or not (v1 before       *)
(*                  b7ceed2eb: 18 refused waits every ten minutes):        *)
(*                  Backoff                                                *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Decls, Hosts, HostOf, Most, Every, Longest, MaxTurns, Fault

ASSUME Fault \in {"none", "unknownHeld", "staleActs", "noBackoff"}
ASSUME Decls \subseteq Nat \ {0} /\ HostOf \in [Decls -> Hosts]
ASSUME Most \in Nat \ {0} /\ Every \in Nat \ {0} /\ Longest \in Nat /\ Longest > Every /\ MaxTurns \in Nat

None == 0
Jobs == {"running", "exited", "killed", "unknown"}
Says == {"exit", "running", "unknown", "unreached"}
NoAsk == [d |-> None, live |-> FALSE]

\* The machines of the configurations' declarations (a .cfg names one: HostOf <- HostOf3).
HostOf1 == [d \in {1} |-> "a"]
HostOf3 == [d \in {1, 2, 3} |-> IF d = 3 THEN "b" ELSE "a"]

VARIABLES
    held,       \* the declaration is on the ledger
    job,        \* its job, as its machine has it
    fresh,      \* held declarations never asked, in the order they were made
    order,      \* held declarations asked, the one asked longest ago first
    phase,      \* the sweeper: "idle", "asking" (an ask under way) or "waiting" (its next sweep due)
    todo,       \* this sweep's declarations still to ask
    unreached,  \* machines that did not answer this sweep
    ask,        \* the ask under way: its declaration, and whether that is still on the ledger
    wait,       \* the wait before the next sweep
    before,     \* how many were held at the last sweep's end (-1: none since the kick)
    quiet,      \* the last sweep ended with no fewer held than the one before it
    turn,       \* a turn is open (the walk's truth)
    turns,      \* turns opened, for a finite model
    wrong       \* ghost: the sweep released a declaration whose job is running

vars == <<held, job, fresh, order, phase, todo, unreached, ask, wait, before, quiet, turn, turns, wrong>>

Min(a, b) == IF a < b THEN a ELSE b
Remove(s, d) == SelectSeq(s, LAMBDA x: x # d)
Take(s, n) == IF Len(s) <= n THEN s ELSE SubSeq(s, 1, n)
Range(s) == {s[k]: k \in 1..Len(s)}
Count(h) == Cardinality({d \in Decls: h[d]})

\* What a wait of no seconds says of a job (JOB_SCRIPT, job_state): a killed job's wrapper is gone, so it reads as exited.
Truth(j) == CASE j = "running" -> "running" [] j = "unknown" -> "unknown" [] OTHER -> "exit"
DoneWith(says) == says = "exit" \/ (says = "unknown" /\ Fault # "unknownHeld")

TypeOK ==
    /\ held \in [Decls -> BOOLEAN] /\ job \in [Decls -> Jobs]
    /\ fresh \in Seq(Decls) /\ order \in Seq(Decls) /\ todo \in Seq(Decls)
    /\ phase \in {"idle", "asking", "waiting"}
    /\ unreached \subseteq Hosts
    /\ ask \in [d: Decls \cup {None}, live: BOOLEAN]
    /\ wait \in Every..Longest /\ before \in -1..Cardinality(Decls) /\ quiet \in BOOLEAN
    /\ turn \in BOOLEAN /\ turns \in 0..MaxTurns /\ wrong \in BOOLEAN

RECURSIVE Skip(_, _, _)
\* The rest of todo from the first declaration the sweep asks: one still held whose machine has answered this sweep.
Skip(t, h, u) == IF t = <<>> THEN t
                 ELSE IF h[Head(t)] /\ HostOf[Head(t)] \notin u THEN t ELSE Skip(Tail(t), h, u)

\* After a sweep starts or an answer comes (h, u: held and unreached as they now are; b, w, q: the loop's before, wait
\* and quiet as they now are): the next ask; or the sweep's end, idle with none held, else waiting for the next.
Go(t, h, u, b, w, q) ==
    LET r == Skip(t, h, u)
        n == Count(h)
        back == b # -1 /\ n >= b
    IN IF r # <<>>
       THEN /\ phase' = "asking" /\ todo' = Tail(r) /\ ask' = [d |-> Head(r), live |-> TRUE]
            /\ before' = b /\ wait' = w /\ quiet' = q
       ELSE /\ todo' = <<>> /\ ask' = NoAsk
            /\ IF n = 0
               THEN phase' = "idle" /\ before' = -1 /\ wait' = Every /\ quiet' = FALSE
               ELSE /\ phase' = "waiting" /\ before' = n /\ quiet' = back
                    /\ wait' = IF back /\ Fault # "noBackoff" THEN Min(2 * w, Longest) ELSE Every

\* A sweep starts: the first Most of the ask order.
Start(b, w, q) == /\ unreached' = {}
                  /\ Go(Take(fresh \o order, Most), held, {}, b, w, q)

Init ==
    /\ held = [d \in Decls |-> FALSE] /\ job = [d \in Decls |-> "running"]
    /\ fresh = <<>> /\ order = <<>> /\ phase = "idle" /\ todo = <<>> /\ unreached = {} /\ ask = NoAsk
    /\ wait = Every /\ before = -1 /\ quiet = FALSE
    /\ turn = FALSE /\ turns = 0 /\ wrong = FALSE

\* The kicks: each turn's start and end. A kick is a fresh loop (before none, wait Every); the ask under way is dropped.
TurnStart ==
    /\ ~turn /\ turns < MaxTurns /\ turn' = TRUE /\ turns' = turns + 1
    /\ Start(-1, Every, FALSE)
    /\ UNCHANGED <<held, job, fresh, order, wrong>>

TurnEnd ==
    /\ turn /\ turn' = FALSE
    /\ Start(-1, Every, FALSE)
    /\ UNCHANGED <<held, job, fresh, order, turns, wrong>>

\* The next sweep is due.
Due ==
    /\ phase = "waiting"
    /\ Start(before, wait, quiet)
    /\ UNCHANGED <<held, job, fresh, order, turn, turns, wrong>>

\* The machine's answer to the ask under way. A live ask's is the machine's truth or no answer; a dead ask's anything.
Answer(says, ok) ==
    /\ ask.d # None
    /\ LET d == ask.d
           acts == ask.live \/ Fault = "staleActs"
           release == acts /\ held[d] /\ DoneWith(says) /\ ok
           h2 == [held EXCEPT ![d] = IF release THEN FALSE ELSE @]
           u2 == IF says = "unreached" THEN unreached \cup {HostOf[d]} ELSE unreached
       IN /\ ask.live => says \in {Truth(job[d]), "unreached"}
          /\ ok \/ (acts /\ held[d] /\ DoneWith(says))
          /\ held' = h2
          /\ wrong' = (wrong \/ (release /\ job[d] = "running"))
          /\ IF ~acts \/ ~held[d] THEN UNCHANGED <<fresh, order>>
             ELSE /\ fresh' = Remove(fresh, d)
                  /\ order' = IF release THEN Remove(order, d) ELSE Append(Remove(order, d), d)
          /\ unreached' = u2
          /\ Go(todo, h2, u2, before, wait, quiet)
    /\ UNCHANGED <<job, turn, turns>>

\* The AI runs a job (nexus_ssh run, in a turn): the automatic declaration.
Declare(d) ==
    /\ turn /\ ~held[d]
    /\ held' = [held EXCEPT ![d] = TRUE] /\ job' = [job EXCEPT ![d] = "running"] /\ fresh' = Append(fresh, d)
    /\ UNCHANGED <<order, phase, todo, unreached, ask, wait, before, quiet, turn, turns, wrong>>

\* The declaration released by the AI: its own wait saw the job end, or its nexus_own release. An ask of it is dead,
\* and this sweep asks it no more (a later declaration in its slot is another, with an own id of its own).
OwnRelease(d) ==
    /\ held[d]
    /\ held' = [held EXCEPT ![d] = FALSE] /\ fresh' = Remove(fresh, d) /\ order' = Remove(order, d)
    /\ todo' = Remove(todo, d)
    /\ ask' = IF ask.d = d THEN [ask EXCEPT !.live = FALSE] ELSE ask
    /\ UNCHANGED <<job, phase, unreached, wait, before, quiet, turn, turns, wrong>>

\* The job ends on its machine (exited, killed), or the machine comes to have no record of it.
JobEnds(d) ==
    /\ held[d] /\ job[d] # "unknown"
    /\ job' \in [Decls -> Jobs]
    /\ job'[d] \in IF job[d] = "running" THEN {"exited", "killed", "unknown"} ELSE {"unknown"}
    /\ \A e \in Decls \ {d}: job'[e] = job[e]
    /\ UNCHANGED <<held, fresh, order, phase, todo, unreached, ask, wait, before, quiet, turn, turns, wrong>>

Next ==
    \/ TurnStart \/ TurnEnd \/ Due
    \/ \E says \in Says, ok \in BOOLEAN: Answer(says, ok)
    \/ \E d \in Decls: Declare(d) \/ OwnRelease(d) \/ JobEnds(d)

Spec == Init /\ [][Next]_vars

\* The machine answers in the end: an ask always comes back (the coordinator's deadline at worst), and each job's
\* machine, asked of it again and again, answers it with the truth in the end; the turn ends; a due sweep runs.
TrueAnswer(d) == ask.d = d /\ ask.live /\ Answer(Truth(job[d]), TRUE)
FairSpec == Spec /\ WF_vars(TurnEnd) /\ WF_vars(Due) /\ WF_vars(\E says \in Says, ok \in BOOLEAN: Answer(says, ok))
                 /\ \A d \in Decls: SF_vars(TrueAnswer(d))

\* ---- Safety ----

\* The sweep never releases a declaration whose job runs.
NeverReleasesRunning == ~wrong

\* The ask order holds each held declaration once, and nothing else.
OrderIsHeld ==
    /\ Range(fresh \o order) = {d \in Decls: held[d]}
    /\ Len(fresh \o order) = Count(held)

\* A live ask is of a held declaration; an ask is under way exactly while the sweeper asks.
AskOfHeld == /\ (ask.d # None /\ ask.live) => held[ask.d]
             /\ (ask.d # None) <=> (phase = "asking")

\* After a sweep that brought no fewer held, the wait doubles (to Longest); after one with fewer, it is Every.
Backoff == phase = "waiting" => (wait = Every <=> ~quiet)

\* ---- Liveness ----

\* A declaration whose job has ended (exited, killed) or that its machine has no record of is released, the AI's wait
\* or not (v1 StopGrey.tla FinishedReleased).
FinishedReleased == \A d \in Decls: (held[d] /\ job[d] # "running") ~> ~held[d]
=============================================================================
