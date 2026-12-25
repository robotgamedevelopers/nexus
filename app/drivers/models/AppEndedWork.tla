--------------------------- MODULE AppEndedWork ---------------------------
(***************************************************************************)
(* What a driver started, ended with it, and told to the AI                *)
(* (app/drivers/ended_work.h, driver_jobs.cpp; v1.0.80 models DriverEnd    *)
(* and EndedWork in one).                                                  *)
(*                                                                         *)
(* One session. Its harness starts background jobs (Normal, each leading a *)
(* process group of its own) and a job may start a daemon (Daemon) that    *)
(* leaves the job's group. A look (Tick, every kJobRefreshMs; and at an    *)
(* end nexus makes) follows them by parent id, and keeps what it has seen  *)
(* while it lives. When the driver ends, each job seen gets SIGTERM, those *)
(* that ignore it SIGKILL after the grace (Tick), and a later read is the  *)
(* evidence that one is gone. A daemon is left running, and said to be.    *)
(*                                                                         *)
(* What became of each is a fact in the session's record: written into the *)
(* AI's next prompt (Send, committed before the bytes go), kept until the  *)
(* driver speaks of that turn (Confirm) or the AI releases it (Release).   *)
(* Newer evidence for a notice in flight is kept beside it (later). A stop *)
(* sees every driver end and stores it; a crash of the server leaves the   *)
(* mark (live), and the next start owes one "unknown" for it (unk).        *)
(*                                                                         *)
(* A slot of Jobs is used again for a new process once nothing speaks of   *)
(* the old one. Bug puts back a wrong code: "group_only" signals only the  *)
(* driver's own group (v2 before this row; NoGhost); "whole_tree" signals  *)
(* the daemon too (Spared); "unstored_stop" does not store an end a stop   *)
(* made (v2 before this row; UnknownOnce); "one_step" clears the notice as *)
(* it is sent (Told); "evidence_in_memory" loses later at a crash (Told);  *)
(* "keeps_finished" names every job that finished in the driver's life     *)
(* (NoOldNews).                                                            *)
(*                                                                         *)
(* Not here: a driver told to end keeps its grace, and what it starts in   *)
(* it is ended too (end_late_jobs; EndByNexus is one step), a pid used     *)
(* again, nexus's own program in a job's group, a swap, /clear (one step   *)
(* more between two commits), sub-agents. The unit tests have those.       *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Normal, Daemon, MaxUnk, Bug

Jobs == Normal \cup Daemon
ASSUME Bug \in {"none", "group_only", "whole_tree", "unstored_stop", "one_step", "evidence_in_memory", "keeps_finished"}

VARIABLES
    up,         \* the server serves
    drv,        \* the driver runs
    live,       \* durable: a driver was started that no server has seen end (durable_live)
    open,       \* a turn is open
    run,        \* the jobs that run
    attached,   \* those still descending from the driver
    parent,     \* [Daemon -> Normal \cup {"none"}]: the job that started it
    tracked,    \* in memory: the processes the looks follow
    finished,   \* in memory: jobs seen running and then gone since the last prompt (the harness tells of older ones)
    sw,         \* in memory: [Normal -> "-", "term", "kill"]: asked to stop, killed; its evidence to come
    fact,       \* durable: [Jobs -> "-", "asked", "gone", "finished", "left"]: the notice's line about each
    later,      \* durable: [Jobs -> "-", "gone"]: newer evidence beside a notice in flight
    unk,        \* durable: the notice's "unknown" lines
    carried,    \* durable: the notice went with a turn not yet confirmed
    due,        \* ghost: the last fact nexus had about each process
    got,        \* ghost: the last line the AI confirmed or released about each
    unseen, unkGot, \* ghosts: driver ends no server saw; "unknown" lines the AI confirmed or released
    lost,       \* ghost: jobs a crash, or a driver's own death before a look saw them, put beyond nexus
    hit,        \* ghost: an end signalled a daemon
    old         \* ghost: jobs seen to finish before the last prompt: the harness has told the AI of those

vars == <<up, drv, live, open, run, attached, parent, tracked, finished, sw, fact, later, unk, carried, due, got,
          unseen, unkGot, lost, hit, old>>

Init ==
    /\ up = TRUE /\ drv = FALSE /\ live = FALSE /\ open = FALSE
    /\ run = {} /\ attached = {} /\ parent = [d \in Daemon |-> "none"]
    /\ tracked = {} /\ finished = {} /\ sw = [j \in Normal |-> "-"]
    /\ fact = [j \in Jobs |-> "-"] /\ later = [j \in Jobs |-> "-"] /\ unk = 0 /\ carried = FALSE
    /\ due = [j \in Jobs |-> "-"] /\ got = [j \in Jobs |-> "-"] /\ unseen = 0 /\ unkGot = 0
    /\ lost = {} /\ hit = FALSE /\ old = {}

Owed == unk > 0 \/ \E j \in Jobs : fact[j] # "-"

\* Newer evidence over the lines it supersedes.
Folded == [j \in Jobs |-> IF later[j] # "-" THEN later[j] ELSE fact[j]]
NoLater == [j \in Jobs |-> "-"]

StartDriver ==
    /\ up /\ ~drv
    /\ drv' = TRUE /\ live' = TRUE /\ tracked' = {} /\ finished' = {}
    /\ UNCHANGED <<up, open, run, attached, parent, sw, fact, later, unk, carried, due, got, unseen, unkGot, lost, hit, old>>

Free(j) ==
    /\ j \notin run \cup tracked \cup finished
    /\ fact[j] = "-" /\ later[j] = "-"
    /\ j \in Normal => sw[j] = "-"

StartJob(j) ==
    /\ up /\ drv /\ Free(j)
    /\ \/ /\ j \in Normal /\ UNCHANGED parent
       \/ /\ j \in Daemon
          /\ \E p \in Normal \cap run \cap attached : parent' = [parent EXCEPT ![j] = p]
    /\ run' = run \cup {j} /\ attached' = attached \cup {j}
    /\ due' = [due EXCEPT ![j] = "-"] /\ got' = [got EXCEPT ![j] = "-"] /\ lost' = lost \ {j}
    /\ old' = old \ {j}
    /\ UNCHANGED <<up, drv, live, open, tracked, finished, sw, fact, later, unk, carried, unseen, unkGot, hit>>

\* What is attached once the jobs of `gone` have ended: a daemon whose parent went is init's.
AttachedAfter(gone) == attached \ (gone \cup {d \in Daemon : parent[d] \in gone})

JobExit(j) ==
    /\ j \in run
    /\ run' = run \ {j} /\ attached' = AttachedAfter({j}) /\ lost' = lost \ {j}
    /\ UNCHANGED <<up, drv, live, open, parent, tracked, finished, sw, fact, later, unk, carried, due, got, unseen,
                   unkGot, hit, old>>

\* The poll once the looks and the graces are due: each job asked is killed if it still runs, or is said to be gone;
\* then the running driver's tree is looked at.
Tick ==
    /\ up
    /\ LET killed == {j \in Normal : sw[j] = "term" /\ j \in run}
           gone == {j \in Normal : sw[j] # "-" /\ j \notin run}
           running == run \ killed
           after == AttachedAfter(killed)
           seen == running \cap (tracked \cup after)
       IN /\ run' = running /\ attached' = after
          /\ sw' = [j \in Normal |-> IF j \in killed THEN "kill" ELSE "-"]
          /\ IF carried
             THEN later' = [j \in Jobs |-> IF j \in gone THEN "gone" ELSE later[j]] /\ UNCHANGED fact
             ELSE fact' = [j \in Jobs |-> IF j \in gone THEN "gone" ELSE fact[j]] /\ UNCHANGED later
          /\ due' = [j \in Jobs |-> IF j \in gone THEN "gone" ELSE due[j]]
          /\ IF drv
             THEN tracked' = seen /\ finished' = finished \cup ((tracked \cap Normal) \ seen)
             ELSE UNCHANGED <<tracked, finished>>
    /\ UNCHANGED <<up, drv, live, open, parent, unk, carried, got, unseen, unkGot, lost, hit, old>>

\* The driver ends, with `seen` the processes the look at its end finds. `stop`: the server waits for the jobs too.
Ends(seen, stop) ==
    LET fin == finished \cup ((tracked \cap Normal) \ seen)
        targets == IF Bug = "group_only" THEN {}
                   ELSE IF Bug = "whole_tree" THEN seen ELSE seen \cap Normal
        left == seen \ Normal
        waits == {j \in Normal : sw[j] # "-"}
        said(j) == IF j \in targets \cap Normal THEN (IF stop THEN "gone" ELSE "asked")
                   ELSE IF stop /\ j \in waits THEN "gone"
                   ELSE IF j \in fin THEN "finished"
                   ELSE IF j \in left THEN "left" ELSE "-"
    IN \E stay \in SUBSET (targets \cap Normal) :
         /\ stop => stay = {}
         /\ LET ended == (targets \ stay) \cup (IF stop THEN waits ELSE {})
            IN run' = run \ ended /\ attached' = {}
         /\ sw' = [j \in Normal |-> IF stop THEN "-" ELSE IF j \in targets THEN "term" ELSE sw[j]]
         /\ fact' = [j \in Jobs |-> IF said(j) # "-" THEN said(j) ELSE Folded[j]]
         /\ due' = [j \in Jobs |-> IF said(j) # "-" THEN said(j) ELSE due[j]]
         /\ later' = NoLater /\ carried' = FALSE
         /\ tracked' = {} /\ finished' = {} /\ drv' = FALSE
         /\ hit' = (hit \/ targets \cap Daemon # {})

\* nexus ends it (a restart, a wall change, a crash it is told of): the tree is looked at while the driver holds it.
EndByNexus ==
    /\ up /\ drv /\ Ends(run \cap (tracked \cup attached), FALSE)
    /\ live' = FALSE /\ open' = FALSE
    /\ UNCHANGED <<up, parent, unk, got, unseen, unkGot, lost, old>>

\* It dies by itself: what it started is init's by then, so only what a look had seen is found, and a daemon still
\* under such a job.
DriverDies ==
    /\ up /\ drv
    /\ Ends(run \cap (tracked \cup {d \in Daemon \cap attached : parent[d] \in tracked \cap run}), FALSE)
    /\ live' = FALSE /\ open' = FALSE
    /\ lost' = lost \cup ((run \cap attached \cap Normal) \ tracked)
    /\ UNCHANGED <<up, parent, unk, got, unseen, unkGot, old>>

\* An ordinary stop: every driver's end is seen and stored, and its jobs' ends waited for. The open turn stays open in
\* the store, for the next start to return.
Stop ==
    /\ up /\ up' = FALSE
    /\ IF drv THEN Ends(run \cap (tracked \cup attached), TRUE)
       ELSE /\ LET waits == {j \in Normal : sw[j] # "-"} IN
                  /\ run' = run \ waits
                  /\ fact' = [j \in Jobs |-> IF j \in waits THEN "gone" ELSE fact[j]]
                  /\ due' = [j \in Jobs |-> IF j \in waits THEN "gone" ELSE due[j]]
                  /\ sw' = [j \in Normal |-> "-"]
            /\ UNCHANGED <<attached, later, carried, tracked, finished, drv, hit>>
    /\ live' = IF Bug = "unstored_stop" THEN live ELSE FALSE
    /\ UNCHANGED <<open, parent, unk, got, unseen, unkGot, lost, old>>

\* The server dies: nothing is signalled, nothing is stored, what was in memory is gone.
Crash ==
    /\ up /\ up' = FALSE
    /\ drv' = FALSE /\ attached' = {} /\ tracked' = {} /\ finished' = {} /\ sw' = [j \in Normal |-> "-"]
    /\ unseen' = unseen + (IF drv THEN 1 ELSE 0)
    /\ unseen' - unkGot <= MaxUnk
    /\ lost' = lost \cup (run \cap Normal)
    /\ later' = IF Bug = "evidence_in_memory" THEN NoLater ELSE later
    /\ UNCHANGED <<live, open, run, parent, fact, unk, carried, due, got, unkGot, hit, old>>

\* The next server restores the session: the mark owes one "unknown", and a notice in flight is owed again.
Restore ==
    /\ ~up /\ up' = TRUE
    /\ unk' = unk + (IF live THEN 1 ELSE 0) /\ live' = FALSE /\ open' = FALSE
    /\ fact' = Folded /\ later' = NoLater /\ carried' = FALSE
    /\ UNCHANGED <<drv, run, attached, parent, tracked, finished, sw, due, got, unseen, unkGot, lost, hit, old>>

Clear ==
    /\ got' = [j \in Jobs |-> IF fact[j] # "-" THEN fact[j] ELSE got[j]]
    /\ unkGot' = unkGot + unk
    /\ fact' = later /\ later' = NoLater /\ unk' = 0 /\ carried' = FALSE

Send ==
    /\ up /\ drv /\ ~open
    /\ open' = TRUE
    /\ IF Bug = "one_step"
       THEN /\ fact' = later /\ later' = NoLater /\ unk' = 0 /\ UNCHANGED carried
       ELSE /\ carried' = (carried \/ Owed) /\ UNCHANGED <<fact, later, unk>>
    /\ finished' = IF Bug = "keeps_finished" THEN finished ELSE {}
    /\ old' = old \cup finished
    /\ UNCHANGED <<up, drv, live, run, attached, parent, tracked, sw, due, got, unseen, unkGot, lost, hit>>

\* The driver speaks of the turn, and ends it.
Confirm ==
    /\ up /\ drv /\ open /\ open' = FALSE
    /\ IF carried THEN Clear ELSE UNCHANGED <<got, unkGot, fact, later, unk, carried>>
    /\ UNCHANGED <<up, drv, live, run, attached, parent, tracked, finished, sw, due, unseen, lost, hit, old>>

\* nexus_own release ended-work-<n>: the answer carries every line it clears.
Release ==
    /\ up /\ Owed /\ Clear
    /\ UNCHANGED <<up, drv, live, open, run, attached, parent, tracked, finished, sw, due, unseen, lost, hit, old>>

Next ==
    \/ StartDriver \/ Tick \/ EndByNexus \/ DriverDies \/ Stop \/ Crash \/ Restore \/ Send \/ Confirm \/ Release
    \/ \E j \in Jobs : StartJob(j) \/ JobExit(j)

Spec == Init /\ [][Next]_vars

\* The ghosts that only count are bounded for the check.
Bounded == unseen <= MaxUnk + 1

Facts == {"-", "asked", "gone", "finished", "left"}
TypeOK ==
    /\ up \in BOOLEAN /\ drv \in BOOLEAN /\ live \in BOOLEAN /\ open \in BOOLEAN /\ carried \in BOOLEAN
    /\ run \subseteq Jobs /\ attached \subseteq run /\ tracked \subseteq Jobs /\ finished \subseteq Normal
    /\ sw \in [Normal -> {"-", "term", "kill"}]
    /\ fact \in [Jobs -> Facts] /\ later \in [Jobs -> {"-", "gone"}] /\ unk \in Nat

\* No background job outlives its driver once its grace is over, but one nexus could never see.
NoGhost == ~drv => \A j \in Normal : j \in run /\ sw[j] = "-" => j \in lost

\* An end never signals a program that left its job's group.
Spared == ~hit

\* The last thing nexus knew about each process is with the AI, or still in the store for it.
Told == \A j \in Jobs : due[j] # "-" => due[j] \in {fact[j], later[j], got[j]}

\* Never said to have ended unless it has.
NeverGuessed == \A j \in Jobs : fact[j] \in {"gone", "finished"} \/ later[j] = "gone" => j \notin run

\* Each driver end no server saw is told once as unknown, and no other end is.
UnknownOnce == unseen = unkGot + unk + (IF live /\ ~drv THEN 1 ELSE 0)

\* The AI is not told again of a job that finished while its harness was there to say so.
NoOldNews == \A j \in Normal : fact[j] = "finished" => j \notin old

\* The mark is the truth while the server serves.
LiveIsAlive == up => live = drv
=============================================================================
