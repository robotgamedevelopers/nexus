---------------------------- MODULE DriverChoice ----------------------------
(***************************************************************************)
(* Which driver line each AI runs on (src/server/driver_table.h           *)
(* `ai-driver`, Supervisor::choiceMoved and startDriver, Drivers::judge   *)
(* and retireStale; docs/driver-protocol.md "Choosing an AI's driver").   *)
(*                                                                         *)
(* The drivers file names each harness's driver (`driver <harness> ...`)  *)
(* and named alternatives (`driver <harness>:<name> ...`); an             *)
(* `ai-driver <ai> <line>` line chooses the line one AI's driver starts   *)
(* from, with none the harness's own line (Default). An AI's `ai` line    *)
(* names its harness: moving it to another harness moves its line to      *)
(* that harness's own (a line of Second). A choice or ai line that does   *)
(* not read is "broken": the AI has no driver until it reads, and never   *)
(* the other line in its place. The primary conversation (Primary)        *)
(* ignores every choice: it always runs Default.                          *)
(*                                                                         *)
(* The file is the environment: Flip changes one AI's line at any time,   *)
(* and nothing else happens at that step. The server reads it (conf, the  *)
(* line its supervisor holds, Config::line) when the AI is prompted or a  *)
(* prompt is queued for it (Drivers::pending), when anything reconfigures *)
(* its supervisor (Reload: syncSlot, showResolved), at a swap (adopt),    *)
(* and at every start, whatever brought it (Supervisor::startDriver's     *)
(* reread): a prompt, an ended driver's exit, a recovery after a crash, a *)
(* retry after a failed start. The driver alive was started on drv; one   *)
(* adopted at a swap is "old" (stale by build). A driver on a line that   *)
(* is not the one read (Moved) runs on until it is quiet: idle, nothing   *)
(* waiting, no child agents or harness work kept between turns (kept), a  *)
(* harness that reports all its live work (Reports: judged by the line it *)
(* runs, or for an adopted one the harness it ran at its swap, never by   *)
(* what the file says of its AI now), and an AI not held by ais.json's    *)
(* retire_at_idle false (hold). Then it is ended quietly ("ending"), as a *)
(* driver adopted from an older build is (Supervisor.tla RetireStale).    *)
(* The retirement is the server's round (Tick, Drivers::serve's           *)
(* retireStale); a prompt, a queued prompt, a turn's done and a report of *)
(* child agents take it at once (Settle), as the server does in the same  *)
(* step.                                                                   *)
(*                                                                         *)
(* waiting counts what waits for the AI's driver: prompts written to none *)
(* yet, and a recovery's continuation (Supervisor waiting, continuation). *)
(* owed is a recovery the server owes after a crash. stuck is an AI whose *)
(* starts failed and are held until its next prompt (Supervisor held).    *)
(* A start of a line in BrokenLines, or of a broken choice, fails at once *)
(* and is held. spawned is the line whose program a step started (a       *)
(* ghost: the walk records the program), ended the AI whose open turn     *)
(* ended at the step (a ghost).                                            *)
(*                                                                         *)
(* Bug puts back a broken variant, each a reversed witness:               *)
(*   "flip_ends"      a flip ends the AI's driver at once (FlipCutsNothing);*)
(*   "retire_busy"    a moved driver is retired with child agents or      *)
(*                    harness work kept (RetireCutsNoWork);               *)
(*   "shared"         the switch is the harness's driver line, so a flip  *)
(*                    moves every AI of the harness (OtherUntouched);     *)
(*   "two"            a prompt to an ending driver starts the next before *)
(*                    it has exited (OneDriver);                          *)
(*   "start_default"  a start ignores the choice and runs the harness's   *)
(*                    own line (StartsOnRead);                            *)
(*   "never_retires"  a moved driver is never retired, and keeps taking   *)
(*                    the AI's prompts (PromptsGoToChosen, RetiredOnceQuiet);*)
(*   "no_reread"      a start that no prompt or reload preceded runs the  *)
(*                    line read last (StartsOnRead);                       *)
(*   "file_harness"   a moved driver is judged by the harness the file    *)
(*                    gives its AI now (RetireCutsNoWork);                 *)
(*   "fallback"       a choice that does not read starts the harness's    *)
(*                    own line instead (StartsOnRead);                     *)
(*   "primary_reads"  the primary conversation starts the line chosen     *)
(*                    (StartsOnRead).                                      *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    AIs,        \* the AIs
    Lines,      \* the driver lines: the first harness's own (Default) and named ones, and the second's (Second)
    Default,    \* the first harness's own line: every AI's line with no ai-driver line
    Second,     \* the lines of the second harness: an AI whose ai line names that harness runs one of them
    BrokenLines, \* lines whose program cannot start
    Primary,    \* the primary conversation, which ignores every choice
    Bug

ASSUME Default \in Lines /\ Second \subseteq Lines /\ Default \notin Second /\ BrokenLines \subseteq Lines
ASSUME Primary \subseteq AIs
ASSUME Bug \in {"none", "flip_ends", "retire_busy", "shared", "two", "start_default", "never_retires", "no_reread",
                "file_harness", "fallback", "primary_reads"}

Harnesses == {"first", "second"}
H(l) == IF l \in Second THEN "second" ELSE "first"
Choices == Lines \cup {"broken"}
Phases == {"none", "starting", "idle", "working", "ending"}
Drv == Lines \cup {"none", "old"}
MaxWait == 2
NoSpawn == [a \in AIs |-> "none"]

VARIABLES
    choice,     \* the drivers file's line for each AI, or "broken"
    conf,       \* the line each AI's supervisor holds, as read last (Config::line); "broken" when it read none
    slot,       \* the AI has a supervisor (Drivers::slots_): a reload or a swap reads only for those
    drv,        \* the line the AI's driver alive was started on; "old" adopted at a swap; "none" with no driver
    oldH,       \* the harness an adopted driver ran at its swap (its account's provider)
    phase,      \* the AI's driver: none, starting (no hello yet), idle, working (a turn open), ending
    procs,      \* the AI's driver processes alive
    kept,       \* its host is kept between turns: child agents or harness work run (Supervisor childAgents, busy)
    waiting,    \* prompts and a continuation waiting for its driver
    owed,       \* a recovery is owed after a crash
    stuck,      \* its starts failed and are held until its next prompt
    reports,    \* each harness's driver reports all its live work (Drivers::Options::retireAtIdle, per image)
    hold,       \* ais.json retire_at_idle false for the AI
    spawned,    \* ghost: for each AI, the line whose program the step started for it, "none" for none
    ended       \* ghost: the AI whose open turn ended (its done) at the step, "none" for none

vars == <<choice, conf, slot, drv, oldH, phase, procs, kept, waiting, owed, stuck, reports, hold, spawned, ended>>

Init ==
    /\ choice = [a \in AIs |-> Default]
    /\ conf = [a \in AIs |-> Default]
    /\ slot = [a \in AIs |-> FALSE]
    /\ drv = [a \in AIs |-> "none"]
    /\ oldH = [a \in AIs |-> "first"]
    /\ phase = [a \in AIs |-> "none"]
    /\ procs = [a \in AIs |-> 0]
    /\ kept = [a \in AIs |-> FALSE]
    /\ waiting = [a \in AIs |-> 0]
    /\ owed = [a \in AIs |-> FALSE]
    /\ stuck = [a \in AIs |-> FALSE]
    /\ reports \in [Harnesses -> BOOLEAN]
    /\ hold \in [AIs -> BOOLEAN]
    /\ spawned = NoSpawn
    /\ ended = "none"

\* What the server reads for the AI: its line in the file; the primary's own line whatever the file says of it.
Read(a) == IF a \in Primary /\ Bug # "primary_reads" THEN Default ELSE choice[a]

\* The harness the driver alive runs, which judges whether it reports all its work.
RunH(a) == IF drv[a] = "old" THEN oldH[a] ELSE H(drv[a])
JudgedH(a) == IF Bug = "file_harness" /\ drv[a] # "old" /\ choice[a] # "broken" THEN H(choice[a]) ELSE RunH(a)
Reports(a) == reports[RunH(a)]

\* The driver alive runs a line that is not the one read for the AI last (or one it cannot know: adopted).
MovedOf(d, c) == d = "old" \/ (d \in Lines /\ d # c)
Moved(a) == MovedOf(drv[a], conf[a])

\* At an idle point where ending the driver cuts nothing (Supervisor::staleQuiet, as Drivers::judge sets it).
QuietOf(a, p, k, w) ==
    /\ p = "idle" /\ w = 0 /\ reports[JudgedH(a)] /\ ~hold[a]
    /\ (~k \/ Bug = "retire_busy")
Quiet(a) == QuietOf(a, phase[a], kept[a], waiting[a])

\* The settle the server takes at a step: a moved driver at a quiet point is ended.
SettleOf(a, p, d, c, k, w) ==
    IF Bug # "never_retires" /\ MovedOf(d, c) /\ QuietOf(a, p, k, w) THEN "ending" ELSE p

\* A start, read at that start (Supervisor::startDriver): the line it runs, or none when the line does not read or its
\* program cannot start (the AI then shows the failure, held). `last` is the line read before, which "no_reread" runs.
StartLine(a, last) ==
    IF Bug = "no_reread" THEN last
    ELSE IF Bug = "start_default" THEN Default
    ELSE IF Bug = "fallback" /\ Read(a) = "broken" THEN Default
    ELSE Read(a)
Starts(a, last) == StartLine(a, last) \in Lines \ BrokenLines

\* The post-state of a start for the AI: phase, drv, conf, procs (counting the one still exiting), stuck, spawned.
StartPhase(a, last) == IF Starts(a, last) THEN "starting" ELSE "none"
StartDrv(a, last) == IF Starts(a, last) THEN StartLine(a, last) ELSE "none"
StartConf(a, last) == IF Bug = "no_reread" THEN last ELSE Read(a)

\* A start that fails (its program cannot start, or dies before its hello) may leave a recovery owed (Supervisor::owe;
\* none once the window's recoveries are spent); one that starts leaves owed as it was (from).
OwedAfterStart(a, from, ok) == owed' \in {[owed EXCEPT ![a] = o] : o \in IF ok THEN {from} ELSE {from, TRUE}}

\* The person, another AI over the bus or a reminder prompts the AI: the server reads its line, retires a moved driver
\* at a quiet point first, then writes the prompt to an idle driver, steers it into the turn or holds it as the next
\* (working), holds it while a driver starts or ends, or starts one when none runs (a held AI's start is tried again).
\* The start a prompt makes reads the line the prompt read. A prompt whose line does not read is refused (Prompt).
PromptRead(a) ==
    /\ LET c == Read(a)
           p0 == SettleOf(a, phase[a], drv[a], c, kept[a], waiting[a])
       IN /\ slot' = [slot EXCEPT ![a] = TRUE]
          /\ CASE p0 = "idle" ->
                    /\ phase' = [phase EXCEPT ![a] = "working"]
                    /\ conf' = [conf EXCEPT ![a] = c]
                    /\ UNCHANGED <<drv, procs, waiting, stuck, owed>> /\ spawned' = NoSpawn
               [] p0 = "working" ->
                    /\ \E w \in {waiting[a], waiting[a] + 1} : waiting' = [waiting EXCEPT ![a] = w]   \* steered, or next
                    /\ conf' = [conf EXCEPT ![a] = c]
                    /\ UNCHANGED <<phase, drv, procs, stuck, owed>> /\ spawned' = NoSpawn
               [] p0 = "none" ->
                    /\ phase' = [phase EXCEPT ![a] = StartPhase(a, c)]
                    /\ drv' = [drv EXCEPT ![a] = StartDrv(a, c)]
                    /\ conf' = [conf EXCEPT ![a] = StartConf(a, c)]
                    /\ procs' = [procs EXCEPT ![a] = IF Starts(a, c) THEN 1 ELSE 0]
                    /\ stuck' = [stuck EXCEPT ![a] = ~Starts(a, c)]
                    /\ waiting' = [waiting EXCEPT ![a] = @ + 1]
                    /\ OwedAfterStart(a, owed[a], Starts(a, c))
                    /\ spawned' = [x \in AIs |-> IF x = a /\ Starts(a, c) THEN StartLine(a, c) ELSE "none"]
               [] p0 = "ending" /\ Bug = "two" ->
                    /\ phase' = [phase EXCEPT ![a] = StartPhase(a, c)]
                    /\ drv' = [drv EXCEPT ![a] = StartDrv(a, c)]
                    /\ conf' = [conf EXCEPT ![a] = StartConf(a, c)]
                    /\ procs' = [procs EXCEPT ![a] = @ + 1]
                    /\ waiting' = [waiting EXCEPT ![a] = @ + 1]
                    /\ UNCHANGED stuck /\ OwedAfterStart(a, owed[a], Starts(a, c))
                    /\ spawned' = [x \in AIs |-> IF x = a /\ Starts(a, c) THEN StartLine(a, c) ELSE "none"]
               [] OTHER ->     \* starting, or ending (retired now, or before)
                    /\ phase' = [phase EXCEPT ![a] = p0]
                    /\ conf' = [conf EXCEPT ![a] = c]
                    /\ waiting' = [waiting EXCEPT ![a] = @ + 1]
                    /\ UNCHANGED <<drv, procs, stuck, owed>> /\ spawned' = NoSpawn

Prompt(a) ==
    /\ waiting[a] < MaxWait
    /\ IF Read(a) = "broken"
       THEN \* refused at once, with the notice that names the fix (Drivers::preparePrompt): nothing waits, starts or
            \* ends, never another line in its place; a supervisor the AI has reads the line (showResolved)
            /\ conf' = IF slot[a] THEN [conf EXCEPT ![a] = "broken"] ELSE conf
            /\ UNCHANGED <<slot, drv, phase, procs, waiting, stuck, owed>> /\ spawned' = NoSpawn
       ELSE PromptRead(a)
    /\ UNCHANGED <<choice, oldH, kept, reports, hold>>
    /\ ended' = "none"

\* A prompt queued for later (Drivers::queue): the line read and a quiet moved driver retired, as a prompt does; the
\* prompt itself waits in the session's queue, which only a take-queue moves (models/TakeQueue.tla).
Queue(a) ==
    /\ phase[a] # "none" \/ slot[a]
    /\ conf' = [conf EXCEPT ![a] = Read(a)]
    /\ phase' = [phase EXCEPT ![a] = SettleOf(a, phase[a], drv[a], Read(a), kept[a], waiting[a])]
    /\ slot' = [slot EXCEPT ![a] = TRUE]
    /\ UNCHANGED <<choice, drv, oldH, procs, kept, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* Anything that reconfigures the AI's supervisor (a change to its account, instance, limit or settings: syncSlot; the
\* line resolving again: showResolved): the line read. Nothing ends here; a moved driver is retired at the next Tick.
Reload(a) ==
    /\ slot[a]
    /\ conf' = [conf EXCEPT ![a] = Read(a)]
    /\ UNCHANGED <<choice, slot, drv, oldH, phase, procs, kept, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* ais.json's retire_at_idle changes for the AI (a reload of the AIs): each supervisor may be reconfigured with it.
SetHold(a) ==
    /\ hold' = [hold EXCEPT ![a] = ~@]
    /\ \E read \in SUBSET {x \in AIs : slot[x]} :
           conf' = [x \in AIs |-> IF x \in read THEN Read(x) ELSE conf[x]]
    /\ UNCHANGED <<choice, slot, drv, oldH, phase, procs, kept, waiting, owed, stuck, reports>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The server's round (Drivers::serve, retireStale): every moved driver at a quiet point is ended.
Tick ==
    /\ \E a \in AIs : SettleOf(a, phase[a], drv[a], conf[a], kept[a], waiting[a]) # phase[a]
    /\ phase' = [a \in AIs |-> SettleOf(a, phase[a], drv[a], conf[a], kept[a], waiting[a])]
    /\ UNCHANGED <<choice, conf, slot, drv, oldH, procs, kept, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The driver's hello: what waits is written as the turn. A turn that opens settles a recovery owed (Supervisor's
\* turn start: a failure of this one is owed anew).
Hello(a) ==
    /\ phase[a] = "starting"
    /\ phase' = [phase EXCEPT ![a] = IF waiting[a] > 0 THEN "working" ELSE "idle"]
    /\ waiting' = [waiting EXCEPT ![a] = IF @ > 0 THEN @ - 1 ELSE 0]
    /\ owed' = [owed EXCEPT ![a] = IF waiting[a] > 0 THEN FALSE ELSE @]
    /\ UNCHANGED <<choice, conf, slot, drv, oldH, procs, kept, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The open turn ends: the next that waits is written, or the driver is idle, and a moved one at a quiet point ended.
Done(a) ==
    /\ phase[a] = "working"
    /\ IF waiting[a] > 0
       THEN /\ waiting' = [waiting EXCEPT ![a] = @ - 1]
            /\ UNCHANGED phase
       ELSE /\ phase' = [phase EXCEPT ![a] = SettleOf(a, "idle", drv[a], conf[a], kept[a], 0)]
            /\ UNCHANGED waiting
    /\ UNCHANGED <<choice, conf, slot, drv, oldH, procs, kept, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = a

\* The driver reports child agents or harness work, or their end.
SetKept(a) ==
    /\ phase[a] \in {"idle", "working"}
    /\ kept' = [kept EXCEPT ![a] = ~@]
    /\ phase' = [phase EXCEPT ![a] = SettleOf(a, phase[a], drv[a], conf[a], ~kept[a], waiting[a])]
    /\ UNCHANGED <<choice, conf, slot, drv, oldH, procs, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The ended driver exits: what waits starts the line read at that start.
Exit(a) ==
    /\ phase[a] = "ending"
    /\ kept' = [kept EXCEPT ![a] = FALSE]
    /\ IF waiting[a] > 0
       THEN /\ phase' = [phase EXCEPT ![a] = StartPhase(a, conf[a])]
            /\ drv' = [drv EXCEPT ![a] = StartDrv(a, conf[a])]
            /\ conf' = [conf EXCEPT ![a] = StartConf(a, conf[a])]
            /\ procs' = [procs EXCEPT ![a] = @ - 1 + (IF Starts(a, conf[a]) THEN 1 ELSE 0)]
            /\ stuck' = [stuck EXCEPT ![a] = ~Starts(a, conf[a])]
            /\ OwedAfterStart(a, owed[a], Starts(a, conf[a]))
            /\ spawned' = [x \in AIs |-> IF x = a /\ Starts(a, conf[a]) THEN StartLine(a, conf[a]) ELSE "none"]
       ELSE /\ phase' = [phase EXCEPT ![a] = "none"]
            /\ drv' = [drv EXCEPT ![a] = "none"]
            /\ procs' = [procs EXCEPT ![a] = @ - 1]
            /\ UNCHANGED <<conf, stuck, owed>>
            /\ spawned' = NoSpawn
    /\ UNCHANGED <<choice, slot, oldH, waiting, reports, hold>>
    /\ ended' = "none"

\* The driver dies on its own, idle or in a turn, with nothing else waiting: a recovery may be owed (the server's
\* window of recoveries may be spent). A turn open is lost with it, never ended by a choice. A driver that dies before
\* it finished a turn counts as a failed start, and the last of kMaxFailedStarts in a row holds the AI's starts.
Crash(a) ==
    /\ phase[a] \in {"idle", "working"} /\ waiting[a] = 0
    /\ phase' = [phase EXCEPT ![a] = "none"]
    /\ drv' = [drv EXCEPT ![a] = "none"]
    /\ procs' = [procs EXCEPT ![a] = 0]
    /\ kept' = [kept EXCEPT ![a] = FALSE]
    /\ owed' \in {[owed EXCEPT ![a] = o] : o \in BOOLEAN}
    /\ stuck' \in {[stuck EXCEPT ![a] = s] : s \in {stuck[a], TRUE}}
    /\ UNCHANGED <<choice, conf, slot, oldH, waiting, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The recovery runs at its time: the continuation waits, and a driver is started for it, read at that start; or, the
\* AI having been idle, nothing is owed any more.
Recover(a) ==
    /\ phase[a] = "none" /\ owed[a] /\ ~stuck[a]
    /\ conf[a] # "broken"     \* a supervisor that holds no command runs no recovery (Supervisor::recoveryDue)
    /\ \/ /\ waiting' = [waiting EXCEPT ![a] = 1]
          /\ OwedAfterStart(a, FALSE, Starts(a, conf[a]))
          /\ phase' = [phase EXCEPT ![a] = StartPhase(a, conf[a])]
          /\ drv' = [drv EXCEPT ![a] = StartDrv(a, conf[a])]
          /\ conf' = [conf EXCEPT ![a] = StartConf(a, conf[a])]
          /\ procs' = [procs EXCEPT ![a] = IF Starts(a, conf[a]) THEN 1 ELSE 0]
          /\ stuck' = [stuck EXCEPT ![a] = ~Starts(a, conf[a])]
          /\ spawned' = [x \in AIs |-> IF x = a /\ Starts(a, conf[a]) THEN StartLine(a, conf[a]) ELSE "none"]
       \/ /\ UNCHANGED <<waiting, phase, drv, conf, procs, stuck>>
          /\ owed' = [owed EXCEPT ![a] = FALSE]
          /\ spawned' = NoSpawn
    /\ UNCHANGED <<choice, slot, oldH, kept, reports, hold>>
    /\ ended' = "none"

\* A started driver fails before its hello (its program dies, its start check refuses): started again at once, read at
\* that start, until the server holds its starts.
FailStart(a) ==
    /\ phase[a] = "starting"
    /\ OwedAfterStart(a, owed[a], FALSE)
    /\ \/ /\ phase' = [phase EXCEPT ![a] = StartPhase(a, conf[a])]
          /\ drv' = [drv EXCEPT ![a] = StartDrv(a, conf[a])]
          /\ conf' = [conf EXCEPT ![a] = StartConf(a, conf[a])]
          /\ procs' = [procs EXCEPT ![a] = IF Starts(a, conf[a]) THEN 1 ELSE 0]
          /\ stuck' = [stuck EXCEPT ![a] = ~Starts(a, conf[a])]
          /\ spawned' = [x \in AIs |-> IF x = a /\ Starts(a, conf[a]) THEN StartLine(a, conf[a]) ELSE "none"]
       \/ /\ phase' = [phase EXCEPT ![a] = "none"]
          /\ drv' = [drv EXCEPT ![a] = "none"]
          /\ procs' = [procs EXCEPT ![a] = 0]
          /\ stuck' = [stuck EXCEPT ![a] = TRUE]
          /\ UNCHANGED conf
          /\ spawned' = NoSpawn
    /\ UNCHANGED <<choice, slot, oldH, kept, waiting, reports, hold>>
    /\ ended' = "none"

\* The drivers file changes one AI's line (its ai-driver line, or its ai line's harness), or makes it not read.
\* Nothing runs, ends, starts or is read here.
Flip(a, c) ==
    /\ c # choice[a]
    /\ choice' = IF Bug = "shared" THEN [x \in AIs |-> c] ELSE [choice EXCEPT ![a] = c]
    /\ IF Bug = "flip_ends" /\ phase[a] \in {"idle", "working"}
       THEN phase' = [phase EXCEPT ![a] = "ending"]
       ELSE UNCHANGED phase
    /\ UNCHANGED <<conf, slot, drv, oldH, procs, kept, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* A swap to a newer build, never while a driver starts (Drivers::swappable). Every driver alive is adopted, stale by
\* build, with the harness it runs; the new image's harnesses may report differently; each supervisor reads the line
\* afresh, and the quiet drivers are retired at once (Drivers::adopt).
Swap ==
    /\ \A a \in AIs : phase[a] # "starting"
    /\ drv' = [a \in AIs |-> IF phase[a] = "none" THEN "none" ELSE "old"]
    /\ oldH' = [a \in AIs |-> IF phase[a] = "none" THEN oldH[a] ELSE RunH(a)]
    /\ conf' = [a \in AIs |-> IF slot[a] THEN Read(a) ELSE conf[a]]
    /\ \E r \in [Harnesses -> BOOLEAN] :
           /\ reports' = r
           /\ phase' = [a \in AIs |->
                 IF Bug # "never_retires" /\ phase[a] = "idle" /\ waiting[a] = 0 /\ r[oldH'[a]] /\ ~hold[a] /\
                    ~kept[a]
                 THEN "ending" ELSE phase[a]]
    /\ UNCHANGED <<choice, slot, procs, kept, waiting, owed, stuck, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

Next ==
    \/ \E a \in AIs : Prompt(a) \/ Queue(a) \/ Reload(a) \/ SetHold(a) \/ Hello(a) \/ Done(a) \/ SetKept(a) \/
                      Exit(a) \/ Crash(a) \/ Recover(a) \/ FailStart(a)
    \/ \E a \in AIs, c \in Choices : Flip(a, c)
    \/ Tick
    \/ Swap

Spec == Init /\ [][Next]_vars

\* The server's round comes: a moved driver at a quiet point is not left there.
Fair == Spec /\ WF_vars(Tick)

\* The bound of the two-AI instance (DriverChoiceTwo.cfg), which checks one AI against the other: one prompt waiting at
\* most, no recovery owed, no line that does not read. The one-AI instance (DriverChoice.cfg) has every path unbounded.
TwoSmall == \A a \in AIs : waiting[a] <= 1 /\ ~owed[a] /\ choice[a] # "broken"

----------------------------------------------------------------------------
\* Properties

TypeOK ==
    /\ choice \in [AIs -> Choices]
    /\ conf \in [AIs -> Choices]
    /\ slot \in [AIs -> BOOLEAN]
    /\ drv \in [AIs -> Drv]
    /\ oldH \in [AIs -> Harnesses]
    /\ phase \in [AIs -> Phases]
    /\ procs \in [AIs -> 0 .. 2]
    /\ kept \in [AIs -> BOOLEAN]
    /\ waiting \in [AIs -> 0 .. MaxWait]
    /\ owed \in [AIs -> BOOLEAN]
    /\ stuck \in [AIs -> BOOLEAN]
    /\ reports \in [Harnesses -> BOOLEAN]
    /\ hold \in [AIs -> BOOLEAN]
    /\ spawned \in [AIs -> Lines \cup {"none"}]
    /\ ended \in AIs \cup {"none"}

\* An AI runs at most one driver, and has a line exactly while it does; with none, nothing waits for it unless its
\* starts are held (the failure shown) or a recovery is owed.
OneDriver ==
    \A a \in AIs :
        /\ procs[a] <= 1
        /\ (procs[a] = 1) = (phase[a] # "none")
        /\ (drv[a] = "none") = (phase[a] = "none")
        /\ drv[a] # "none" => (drv[a] = "old" \/ drv[a] \notin BrokenLines)
        /\ phase[a] = "idle" => waiting[a] = 0
        /\ (phase[a] = "none" /\ waiting[a] > 0) => stuck[a]

\* A change of the file ends, starts, reads and writes nothing: a turn open runs on, a kept host stays.
FlipCutsNothing ==
    [][\A a \in AIs : choice'[a] # choice[a] =>
          UNCHANGED <<conf, slot, drv, phase, procs, kept, waiting, owed, stuck>>]_vars

\* A driver is ended for its line only at a quiet point: from idle (or a turn that ended by its own done at the step),
\* never from starting; nothing waiting, nothing kept, a harness that reports its work as the one it runs, an AI not
\* held.
RetireCutsNoWork ==
    [][\A a \in AIs :
          (phase[a] \in {"starting", "idle", "working"} /\ phase'[a] = "ending") =>
              /\ phase[a] = "idle" \/ (phase[a] = "working" /\ ended' = a)
              /\ ~kept'[a] /\ waiting[a] = 0 /\ ~hold'[a]
              /\ IF drv[a] = "old" \/ drv'[a] = "old" THEN reports'[oldH'[a]] ELSE reports[RunH(a)]]_vars

\* One AI's line changing moves nothing of another's: its line, what the server read for it, its driver. (Every other
\* step but a swap and the server's round is of one AI by its form.)
OtherUntouched ==
    [][\A a, b \in AIs :
          (a # b /\ choice'[a] # choice[a]) =>
              /\ choice'[b] = choice[b] /\ conf'[b] = conf[b] /\ drv'[b] = drv[b] /\ phase'[b] = phase[b]]_vars

\* Every start runs the line read at that start: the file's line for the AI (the primary's own line for the primary),
\* never another line in place of one that does not read, and never the line read before.
\* A start: a program spawned for the AI at the step, or its driver newly starting.
Started(a) == spawned'[a] # "none" \/ (phase'[a] = "starting" /\ phase[a] # "starting")
StartsOnRead ==
    [][\A a \in AIs :
          Started(a) =>
              /\ phase'[a] = "starting"
              /\ drv'[a] = IF a \in Primary THEN Default ELSE choice[a]
              /\ conf'[a] = drv'[a]
              /\ spawned'[a] = drv'[a]]_vars

\* A quiet idle driver on a line its AI no longer has chosen never takes a prompt: it is retired first, and the prompt
\* starts the line chosen.
PromptsGoToChosen ==
    [][\A a \in AIs :
          (phase[a] = "idle" /\ phase'[a] = "working") =>
              ~(MovedOf(drv[a], conf'[a]) /\ QuietOf(a, "idle", kept[a], 0))]_vars

\* A moved driver at a quiet point does not stay there: it is retired at the server's next round, unless something
\* else changes first (a prompt, its child agents, the file read again).
RetiredOnceQuiet == \A a \in AIs : (Moved(a) /\ Quiet(a)) ~> ~(Moved(a) /\ Quiet(a))

=============================================================================
