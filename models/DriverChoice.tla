---------------------------- MODULE DriverChoice ----------------------------
(***************************************************************************)
(* Which driver line each AI runs on (src/server/driver_table.h           *)
(* `ai-uses`, Supervisor::configure, choiceMoved, retire and            *)
(* startDriver, Drivers::judge and retireStale; docs/driver-protocol.md   *)
(* "Choosing an AI's driver").                                             *)
(*                                                                         *)
(* The drivers file names each harness's driver (`driver <harness> ...`)  *)
(* and named alternatives (`driver <harness>:<name> ...`); an             *)
(* `ai-uses <ai> <line>` line chooses the line one AI's driver starts   *)
(* from, with none its harness's own line (Home: Default, or SecondHome   *)
(* for an AI of the second harness). Moving an AI's `ai` line to the      *)
(* other harness moves it to a line of that harness. A file that gives    *)
(* the AI no driver now (a choice that does not read, a line removed, a   *)
(* half-written file, no account, no sign-in helper) is "broken". The     *)
(* primary conversation (Primary) ignores every choice: it runs Home.     *)
(*                                                                         *)
(* The file is the environment: Flip changes one AI's line at any time,   *)
(* and nothing else happens at that step. The server reads it (Read) when *)
(* the AI is prompted or a prompt is queued for it, when anything         *)
(* reconfigures its supervisor (Reload), at a swap, and at every start,   *)
(* whatever brought it. A read that gives a driver replaces the whole     *)
(* configuration (conf: its line; and the command's identity and          *)
(* directory). THE RULE: a read that gives none (unres, the problem)      *)
(* records only the problem: it changes no field of the configuration    *)
(* (intact: the identity and directory the running driver was started on *)
(* still match), and while it stands nothing about a running driver or an *)
(* open turn changes (no retirement, no stop): it only refuses the next   *)
(* start, with the reason, and that start waits (never a failed start)    *)
(* until a read gives a driver again (Supervisor::takeRead, the one       *)
(* writer, and Supervisor::unresolved, the one gate). A recovery owed     *)
(* meanwhile runs in the round whose read gives a driver.                 *)
(*                                                                         *)
(* The driver alive was started on drv, of the harness runH (a ghost: the *)
(* harness it really runs); one adopted at a swap is "old", and the       *)
(* server knows its harness (oldH) from the line the swap record carries  *)
(* (version 2), or from a version 1 record only by its account's          *)
(* provider: an AI not in Accounted gives "unknown", judged as not        *)
(* reporting its work. A driver on a line that is not the one read        *)
(* (Moved) runs on until it is quiet: idle, nothing waiting, nothing kept *)
(* between turns, a harness that reports all its live work (judged by the *)
(* line it runs), and an AI not held (hold). Then it is ended quietly     *)
(* ("ending"), at the step that made it quiet or at the server's round    *)
(* (Tick). A driver whose fields differ from the configuration's          *)
(* (Supervisor::retire: identity, directory) is ended at idle and its     *)
(* turn stopped (cut); with the rule that happens only on a read that     *)
(* gives a driver, never here.                                             *)
(*                                                                         *)
(* waiting counts what waits for the AI's driver. owed is a recovery owed. *)
(* stuck is an AI whose starts failed and are held until its next prompt. *)
(* A line in BrokenLines has a program that cannot start: its start fails *)
(* and holds. spawned is the line whose program a step started, ended the *)
(* AI whose open turn ended at the step, cut the AIs whose turn a step    *)
(* stopped (ghosts).                                                       *)
(*                                                                         *)
(* Bug puts back a broken variant, each a reversed witness:               *)
(*   "flip_ends"      a flip ends the AI's driver at once (FlipCutsNothing);*)
(*   "retire_busy"    a moved driver is retired with work kept            *)
(*                    (RetireCutsNoWork);                                  *)
(*   "shared"         a flip moves every AI of the harness (OtherUntouched);*)
(*   "two"            a prompt to an ending driver starts the next before *)
(*                    it has exited (OneDriver);                          *)
(*   "start_default"  a start runs the AI's harness's own line            *)
(*                    (StartsOnRead);                                      *)
(*   "never_retires"  a moved driver is never retired (PromptsGoToChosen, *)
(*                    RetiredOnceQuiet);                                   *)
(*   "no_reread"      a start runs the line read last (StartsOnRead);     *)
(*   "file_harness"   a moved driver is judged by the harness the file    *)
(*                    gives its AI now (RetireCutsNoWork);                 *)
(*   "fallback"       a choice that does not read starts the AI's own     *)
(*                    line instead (StartsOnRead);                         *)
(*   "primary_reads"  the primary starts the line chosen (StartsOnRead);   *)
(*   "problem_acts"   a read that gives no driver blanks the              *)
(*                    configuration and acts on it: the running driver is *)
(*                    retired at idle and its turn stopped, a moved one   *)
(*                    retired, a start fails and counts (the code of the  *)
(*                    second cold read; ProblemEndsNothing, FieldsKept);   *)
(*   "adopted_guess"  an adopted driver of an AI with no account is       *)
(*                    judged by the harness the file gives its AI at the  *)
(*                    swap (RetireCutsNoWork).                             *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    AIs,         \* the AIs
    Lines,       \* the driver lines
    Default,     \* the first harness's own line
    Second,      \* the lines of the second harness
    SecondHome,  \* the line an AI of the second harness runs with no choice
    SecondAIs,   \* the AIs whose ai line names the second harness at the start
    BrokenLines, \* lines whose program cannot start
    Primary,     \* the primary conversation, which ignores every choice
    Accounted,   \* the AIs whose adopted driver's harness the server knows (its line, or its account)
    Bug

ASSUME Default \in Lines /\ Second \subseteq Lines /\ Default \notin Second /\ BrokenLines \subseteq Lines
ASSUME SecondHome \in Lines /\ (SecondAIs # {} => SecondHome \in Second) /\ SecondAIs \subseteq AIs
ASSUME Primary \subseteq AIs /\ Accounted \subseteq AIs
ASSUME Bug \in {"none", "flip_ends", "retire_busy", "shared", "two", "start_default", "never_retires", "no_reread",
                "file_harness", "fallback", "primary_reads", "problem_acts", "adopted_guess"}

Harnesses == {"first", "second"}
H(l) == IF l \in Second THEN "second" ELSE "first"
Home(a) == IF a \in SecondAIs THEN SecondHome ELSE Default
Choices == Lines \cup {"broken"}
Phases == {"none", "starting", "idle", "working", "ending"}
Drv == Lines \cup {"none", "old"}
MaxWait == 2
NoSpawn == [a \in AIs |-> "none"]

VARIABLES
    choice,     \* the drivers file's line for each AI, or "broken" (it gives the AI no driver now)
    conf,       \* the line of the last read that gave a driver (Config::line); "broken" only under "problem_acts"
    unres,      \* the AI's supervisor holds a problem from its last read (Config::problem): it gave no driver
    intact,     \* the configuration's identity and directory still match the driver alive (Supervisor::retire)
    slot,       \* the AI has a supervisor (Drivers::slots_): a reload or a swap reads only for those
    drv,        \* the line the AI's driver alive was started on; "old" adopted at a swap; "none" with no driver
    runH,       \* ghost: the harness the driver alive really runs
    oldH,       \* the harness the server knows an adopted driver runs: its account's provider, or "unknown"
    phase,      \* the AI's driver: none, starting (no hello yet), idle, working (a turn open), ending
    procs,      \* the AI's driver processes alive
    kept,       \* child agents or harness work run between turns (Supervisor childAgents, busy)
    waiting,    \* prompts and a continuation waiting for its driver
    owed,       \* a recovery is owed
    stuck,      \* its starts failed and are held until its next prompt
    reports,    \* each harness's driver reports all its live work (Drivers::Options::retireAtIdle, per image)
    hold,       \* ais.json retire_at_idle false for the AI
    spawned,    \* ghost: for each AI, the line whose program the step started for it, "none" for none
    ended,      \* ghost: the AI whose open turn ended (its done) at the step, "none" for none
    cut         \* ghost: the AIs whose open turn the step stopped

vars == <<choice, conf, unres, intact, slot, drv, runH, oldH, phase, procs, kept, waiting, owed, stuck, reports, hold,
          spawned, ended, cut>>

Init ==
    /\ choice = [a \in AIs |-> Home(a)]
    /\ conf = [a \in AIs |-> Home(a)]
    /\ unres = [a \in AIs |-> FALSE]
    /\ intact = [a \in AIs |-> TRUE]
    /\ slot = [a \in AIs |-> FALSE]
    /\ drv = [a \in AIs |-> "none"]
    /\ runH = [a \in AIs |-> H(Home(a))]
    /\ oldH = [a \in AIs |-> H(Home(a))]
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
    /\ cut = {}

\* What the server reads for the AI: its line in the file; the primary's own line whatever the file says of it.
Read(a) == IF a \in Primary /\ Bug # "primary_reads" THEN Home(a) ELSE choice[a]
Good(a) == Read(a) # "broken"

\* After a read of the AI: the line held, the problem, and whether the fields still match the driver alive.
ConfAfter(a) == IF Good(a) THEN Read(a) ELSE IF Bug = "problem_acts" THEN "broken" ELSE conf[a]
IntactAfter(a) == IF Good(a) THEN TRUE ELSE IF Bug = "problem_acts" /\ phase[a] # "none" THEN FALSE ELSE intact[a]

\* The one gate: while a problem stands, nothing about the driver alive changes.
Gated(u) == u /\ Bug # "problem_acts"

\* The harness the server judges the driver alive by.
Rep(h) == IF h = "unknown" THEN FALSE ELSE reports[h]
RunH(a) == IF drv[a] = "old" THEN oldH[a] ELSE H(drv[a])
JudgedH(a) == IF Bug = "file_harness" /\ drv[a] # "old" /\ choice[a] # "broken" THEN H(choice[a]) ELSE RunH(a)

\* The driver alive runs a line that is not the one read for the AI last (or one it cannot know: adopted).
MovedOf(d, c) == d = "old" \/ (d \in Lines /\ d # c)
Moved(a) == ~Gated(unres[a]) /\ MovedOf(drv[a], conf[a])

\* At an idle point where ending the driver cuts nothing (Supervisor::staleQuiet, as Drivers::judge sets it).
QuietOf(a, p, k, w) ==
    /\ p = "idle" /\ w = 0 /\ Rep(JudgedH(a)) /\ ~hold[a]
    /\ (~k \/ Bug = "retire_busy")
Quiet(a) == QuietOf(a, phase[a], kept[a], waiting[a])

\* Supervisor::retire: fields that differ end the driver at idle and stop its turn; never while a problem stands.
IdEnds(p, u, i) == ~Gated(u) /\ ~i /\ p \in {"idle", "working"}

\* The settle the server takes at a step: a driver whose fields differ, or a moved one at a quiet point, is ended.
SettleOf(a, p, d, c, k, w, u, i) ==
    IF IdEnds(p, u, i) THEN "ending"
    ELSE IF ~Gated(u) /\ Bug # "never_retires" /\ MovedOf(d, c) /\ QuietOf(a, p, k, w) THEN "ending"
    ELSE p
CutOf(p, u, i) == IdEnds(p, u, i) /\ p = "working"

\* A start, read at that start (Supervisor::startDriver): the line it runs; "broken" when the file gives none.
StartLine(a, last) ==
    IF Bug = "no_reread" THEN last
    ELSE IF Bug = "start_default" THEN Home(a)
    ELSE IF Bug = "fallback" /\ Read(a) = "broken" THEN Home(a)
    ELSE Read(a)

\* The post-state of a start for the AI over every variable a start sets: from `base` processes (one still exiting),
\* owing `o` before it. A line that runs: started. A line whose program cannot start: the failure shown, the AI's
\* starts held, a recovery maybe owed. A file that gives no driver: refused with the reason and waiting for a read
\* that gives one, never a failed start (under "problem_acts", a failed start that counts).
Start(a, last, base, o) ==
    LET l == StartLine(a, last) IN
    CASE l \in Lines \ BrokenLines ->
            /\ phase' = [phase EXCEPT ![a] = "starting"]
            /\ drv' = [drv EXCEPT ![a] = l]
            /\ conf' = [conf EXCEPT ![a] = IF Bug = "no_reread" THEN last ELSE l]
            /\ unres' = [unres EXCEPT ![a] = FALSE]
            /\ intact' = [intact EXCEPT ![a] = TRUE]
            /\ runH' = [runH EXCEPT ![a] = H(l)]
            /\ procs' = [procs EXCEPT ![a] = base + 1]
            /\ stuck' = [stuck EXCEPT ![a] = FALSE]
            /\ owed' = [owed EXCEPT ![a] = o]
            /\ spawned' = [x \in AIs |-> IF x = a THEN l ELSE "none"]
      [] l \in BrokenLines ->
            /\ phase' = [phase EXCEPT ![a] = "none"]
            /\ drv' = [drv EXCEPT ![a] = "none"]
            /\ conf' = [conf EXCEPT ![a] = IF Bug = "no_reread" THEN last ELSE l]
            /\ unres' = [unres EXCEPT ![a] = FALSE]
            /\ UNCHANGED <<intact, runH>>
            /\ procs' = [procs EXCEPT ![a] = base]
            /\ stuck' = [stuck EXCEPT ![a] = TRUE]
            /\ owed' \in {[owed EXCEPT ![a] = x] : x \in {o, TRUE}}
            /\ spawned' = NoSpawn
      [] OTHER ->
            /\ phase' = [phase EXCEPT ![a] = "none"]
            /\ drv' = [drv EXCEPT ![a] = "none"]
            /\ conf' = [conf EXCEPT ![a] = ConfAfter(a)]
            /\ unres' = [unres EXCEPT ![a] = TRUE]
            /\ UNCHANGED <<intact, runH>>
            /\ procs' = [procs EXCEPT ![a] = base]
            /\ IF Bug = "problem_acts"
               THEN /\ stuck' = [stuck EXCEPT ![a] = TRUE]
                    /\ owed' \in {[owed EXCEPT ![a] = x] : x \in {o, TRUE}}
               ELSE /\ UNCHANGED stuck
                    /\ owed' = [owed EXCEPT ![a] = o]
            /\ spawned' = NoSpawn

\* The person, another AI over the bus or a reminder prompts the AI, with a line that reads: the server reads it,
\* retires a moved driver at a quiet point first, then writes the prompt to an idle driver, holds it as the next
\* (working), holds it while a driver starts or ends, or starts one when none runs (a held AI's start is tried again).
PromptRead(a) ==
    LET c == Read(a)
        p0 == SettleOf(a, phase[a], drv[a], c, kept[a], waiting[a], FALSE, TRUE)
    IN /\ slot' = [slot EXCEPT ![a] = TRUE]
       /\ cut' = {}
       /\ CASE p0 = "none" ->
                 /\ Start(a, c, 0, owed[a])
                 /\ waiting' = [waiting EXCEPT ![a] = @ + 1]
            [] p0 = "ending" /\ phase[a] = "ending" /\ Bug = "two" ->
                 /\ Start(a, c, procs[a], owed[a])
                 /\ waiting' = [waiting EXCEPT ![a] = @ + 1]
            [] OTHER ->
                 /\ conf' = [conf EXCEPT ![a] = c]
                 /\ unres' = [unres EXCEPT ![a] = FALSE]
                 /\ intact' = [intact EXCEPT ![a] = TRUE]
                 /\ IF p0 = "idle"
                    THEN /\ phase' = [phase EXCEPT ![a] = "working"]
                         /\ UNCHANGED waiting
                    ELSE /\ phase' = [phase EXCEPT ![a] = p0]
                         /\ \E w \in IF p0 = "working" THEN {waiting[a], waiting[a] + 1} ELSE {waiting[a] + 1} :
                                waiting' = [waiting EXCEPT ![a] = w]      \* working: steered into the turn, or next
                 /\ UNCHANGED <<drv, runH, procs, stuck, owed>> /\ spawned' = NoSpawn

\* A prompt whose line gives no driver is refused at once with the reason (Drivers::preparePrompt): nothing waits,
\* starts or ends. A supervisor the AI has records the problem (showResolved), and nothing else.
PromptRefused(a) ==
    /\ IF slot[a]
       THEN /\ conf' = [conf EXCEPT ![a] = ConfAfter(a)]
            /\ unres' = [unres EXCEPT ![a] = TRUE]
            /\ intact' = [intact EXCEPT ![a] = IntactAfter(a)]
            /\ phase' = [phase EXCEPT ![a] = SettleOf(a, phase[a], drv[a], ConfAfter(a), kept[a], waiting[a], TRUE,
                                                      IntactAfter(a))]
            /\ cut' = IF CutOf(phase[a], TRUE, IntactAfter(a)) THEN {a} ELSE {}
       ELSE /\ UNCHANGED <<conf, unres, intact, phase>> /\ cut' = {}
    /\ UNCHANGED <<slot, drv, runH, procs, waiting, stuck, owed>> /\ spawned' = NoSpawn

Prompt(a) ==
    /\ waiting[a] < MaxWait
    /\ IF Good(a) THEN PromptRead(a) ELSE PromptRefused(a)
    /\ UNCHANGED <<choice, oldH, kept, reports, hold>>
    /\ ended' = "none"

\* A read of the AI's driver for its supervisor (Supervisor::configure, through Drivers::advance). A read that gives a
\* driver to an AI whose start waited for one starts it. Otherwise it records what it read: a read that gives a driver
\* replaces the configuration, one that gives none records the problem alone. `settle`: a quiet moved driver is retired
\* at the read itself (a queued prompt does that, as a prompt does); else at the next Tick.
ReadFor(a, settle) ==
    IF Good(a) /\ phase[a] = "none" /\ waiting[a] > 0 /\ ~stuck[a]
    THEN /\ Start(a, Read(a), 0, owed[a])
         /\ cut' = {}
    ELSE /\ conf' = [conf EXCEPT ![a] = ConfAfter(a)]
         /\ unres' = [unres EXCEPT ![a] = ~Good(a)]
         /\ intact' = [intact EXCEPT ![a] = IntactAfter(a)]
         /\ phase' = [phase EXCEPT ![a] =
               IF settle THEN SettleOf(a, phase[a], drv[a], ConfAfter(a), kept[a], waiting[a], ~Good(a), IntactAfter(a))
               ELSE IF IdEnds(phase[a], ~Good(a), IntactAfter(a)) THEN "ending" ELSE @]
         /\ cut' = IF CutOf(phase[a], ~Good(a), IntactAfter(a)) THEN {a} ELSE {}
         /\ UNCHANGED <<drv, runH, procs, stuck, owed>> /\ spawned' = NoSpawn

\* A prompt queued for later (Drivers::queue): the line read as a prompt reads it; the prompt itself waits in the
\* session's queue, which only a take-queue moves (models/TakeQueue.tla).
Queue(a) ==
    /\ phase[a] # "none" \/ slot[a]
    /\ ReadFor(a, TRUE)
    /\ slot' = [slot EXCEPT ![a] = TRUE]
    /\ UNCHANGED <<choice, oldH, kept, waiting, reports, hold>>
    /\ ended' = "none"

\* Anything that reads the AI's driver again for its supervisor: a change to its account, instance, limit or settings
\* (syncSlot); the file read again for a supervisor that holds a problem (serve's round each second, showResolved).
Reload(a) ==
    /\ slot[a]
    /\ ReadFor(a, FALSE)
    /\ UNCHANGED <<choice, slot, oldH, kept, waiting, reports, hold>>
    /\ ended' = "none"

\* ais.json's retire_at_idle changes for the AI. (Its reload reads each supervisor's driver again: those reads are
\* Reload steps of their own.)
SetHold(a) ==
    /\ hold' = [hold EXCEPT ![a] = ~@]
    /\ UNCHANGED <<choice, conf, unres, intact, slot, drv, runH, oldH, phase, procs, kept, waiting, owed, stuck, reports>>
    /\ spawned' = NoSpawn /\ ended' = "none" /\ cut' = {}

\* The server's round (Drivers::serve, retireStale): every driver to settle is ended.
Tick ==
    /\ \E a \in AIs : SettleOf(a, phase[a], drv[a], conf[a], kept[a], waiting[a], unres[a], intact[a]) # phase[a]
    /\ phase' = [a \in AIs |-> SettleOf(a, phase[a], drv[a], conf[a], kept[a], waiting[a], unres[a], intact[a])]
    /\ cut' = {a \in AIs : CutOf(phase[a], unres[a], intact[a])}
    /\ UNCHANGED <<choice, conf, unres, intact, slot, drv, runH, oldH, procs, kept, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The driver's hello: what waits is written as the turn. A turn that opens settles a recovery owed.
Hello(a) ==
    /\ phase[a] = "starting"
    /\ phase' = [phase EXCEPT ![a] = IF waiting[a] > 0 THEN "working" ELSE "idle"]
    /\ waiting' = [waiting EXCEPT ![a] = IF @ > 0 THEN @ - 1 ELSE 0]
    /\ owed' = [owed EXCEPT ![a] = IF waiting[a] > 0 THEN FALSE ELSE @]
    /\ UNCHANGED <<choice, conf, unres, intact, slot, drv, runH, oldH, procs, kept, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none" /\ cut' = {}

\* The open turn ends: the next that waits is written, or the driver is idle and settled.
Done(a) ==
    /\ phase[a] = "working"
    /\ IF waiting[a] > 0
       THEN /\ waiting' = [waiting EXCEPT ![a] = @ - 1]
            /\ UNCHANGED phase
       ELSE /\ phase' = [phase EXCEPT ![a] = SettleOf(a, "idle", drv[a], conf[a], kept[a], 0, unres[a], intact[a])]
            /\ UNCHANGED waiting
    /\ UNCHANGED <<choice, conf, unres, intact, slot, drv, runH, oldH, procs, kept, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = a /\ cut' = {}

\* The driver reports child agents or harness work, or their end.
SetKept(a) ==
    /\ phase[a] \in {"idle", "working"}
    /\ kept' = [kept EXCEPT ![a] = ~@]
    /\ phase' = [phase EXCEPT ![a] = SettleOf(a, phase[a], drv[a], conf[a], ~kept[a], waiting[a], unres[a],
                                              intact[a])]
    /\ cut' = IF CutOf(phase[a], unres[a], intact[a]) THEN {a} ELSE {}
    /\ UNCHANGED <<choice, conf, unres, intact, slot, drv, runH, oldH, procs, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none"

\* The ended driver exits: what waits starts the line read at that start.
Exit(a) ==
    /\ phase[a] = "ending"
    /\ kept' = [kept EXCEPT ![a] = FALSE]
    /\ IF waiting[a] > 0
       THEN Start(a, conf[a], procs[a] - 1, owed[a])
       ELSE /\ phase' = [phase EXCEPT ![a] = "none"]
            /\ drv' = [drv EXCEPT ![a] = "none"]
            /\ procs' = [procs EXCEPT ![a] = @ - 1]
            /\ UNCHANGED <<conf, unres, intact, runH, stuck, owed>>
            /\ spawned' = NoSpawn
    /\ UNCHANGED <<choice, slot, oldH, waiting, reports, hold>>
    /\ ended' = "none" /\ cut' = {}

\* The driver dies on its own, idle or in a turn, with nothing else waiting: a recovery may be owed, and a driver that
\* dies before it finished a turn counts as a failed start (the last of kMaxFailedStarts holds the AI's starts).
Crash(a) ==
    /\ phase[a] \in {"idle", "working"} /\ waiting[a] = 0
    /\ phase' = [phase EXCEPT ![a] = "none"]
    /\ drv' = [drv EXCEPT ![a] = "none"]
    /\ procs' = [procs EXCEPT ![a] = 0]
    /\ kept' = [kept EXCEPT ![a] = FALSE]
    /\ owed' \in {[owed EXCEPT ![a] = o] : o \in BOOLEAN}
    /\ stuck' \in {[stuck EXCEPT ![a] = s] : s \in {stuck[a], TRUE}}
    /\ UNCHANGED <<choice, conf, unres, intact, slot, runH, oldH, waiting, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none" /\ cut' = {}

\* The recovery runs at its time, while the supervisor's last read gave a driver (Supervisor::recoveryDue): the
\* continuation waits and a driver is started for it, read at that start; or, the AI having been idle, nothing is owed.
\* A recovery that fell due while the last read gave no driver waits for a read that gives one (the round's read each
\* second) and runs in that same round.
Recover(a) ==
    /\ phase[a] = "none" /\ owed[a] /\ ~stuck[a]
    /\ \/ /\ ~unres[a] /\ conf[a] # "broken"
          /\ \/ /\ waiting' = [waiting EXCEPT ![a] = 1]
                /\ Start(a, conf[a], 0, FALSE)
             \/ /\ UNCHANGED <<waiting, phase, drv, conf, unres, intact, runH, procs, stuck>>
                /\ owed' = [owed EXCEPT ![a] = FALSE]
                /\ spawned' = NoSpawn
       \/ /\ unres[a] /\ slot[a] /\ Good(a)
          /\ waiting' = [waiting EXCEPT ![a] = 1]
          /\ Start(a, Read(a), 0, FALSE)
    /\ UNCHANGED <<choice, slot, oldH, kept, reports, hold>>
    /\ ended' = "none" /\ cut' = {}

\* A started driver fails before its hello: a recovery may be owed, and it is started again at once, read at that
\* start, until the server holds its starts.
FailStart(a) ==
    /\ phase[a] = "starting"
    /\ \E o \in {owed[a], TRUE} :
           \/ Start(a, conf[a], 0, o)
           \/ /\ phase' = [phase EXCEPT ![a] = "none"]
              /\ drv' = [drv EXCEPT ![a] = "none"]
              /\ procs' = [procs EXCEPT ![a] = 0]
              /\ stuck' = [stuck EXCEPT ![a] = TRUE]
              /\ owed' = [owed EXCEPT ![a] = o]
              /\ UNCHANGED <<conf, unres, intact, runH>>
              /\ spawned' = NoSpawn
    /\ UNCHANGED <<choice, slot, oldH, kept, waiting, reports, hold>>
    /\ ended' = "none" /\ cut' = {}

\* The drivers file changes one AI's line (its ai-uses line, its ai line's harness), or gives it none.
\* Nothing runs, ends, starts or is read here.
Flip(a, c) ==
    /\ c # choice[a]
    /\ choice' = IF Bug = "shared" THEN [x \in AIs |-> c] ELSE [choice EXCEPT ![a] = c]
    /\ IF Bug = "flip_ends" /\ phase[a] \in {"idle", "working"}
       THEN phase' = [phase EXCEPT ![a] = "ending"]
       ELSE UNCHANGED phase
    /\ UNCHANGED <<conf, unres, intact, slot, drv, runH, oldH, procs, kept, waiting, owed, stuck, reports, hold>>
    /\ spawned' = NoSpawn /\ ended' = "none" /\ cut' = {}

\* A swap to a newer build, never while a driver starts (Drivers::swappable). Every driver alive is adopted, stale by
\* build: the server knows its harness by its AI's account's provider, else not at all ("adopted_guess": by the
\* harness the file gives its AI now). The new image's harnesses may report differently; each supervisor reads the
\* line afresh, and a quiet driver whose supervisor holds no problem is retired at once (Drivers::adopt). An AI whose
\* start waited for a read that gives a driver (none alive, prompts waiting, not held) is read too: one that gives a
\* driver starts it (Nudged), or its start fails and holds.
Nudged(a) == slot[a] /\ phase[a] = "none" /\ waiting[a] > 0 /\ ~stuck[a] /\ Good(a)
NudgeRuns(a) == Nudged(a) /\ StartLine(a, conf[a]) \notin BrokenLines
Swap ==
    /\ \A a \in AIs : phase[a] # "starting"
    /\ drv' = [a \in AIs |-> IF NudgeRuns(a) THEN StartLine(a, conf[a]) ELSE IF phase[a] = "none" THEN "none" ELSE "old"]
    /\ oldH' = [a \in AIs |->
          IF phase[a] = "none" THEN oldH[a]
          ELSE IF a \in Accounted THEN runH[a]
          ELSE IF Bug = "adopted_guess" THEN (IF choice[a] = "broken" THEN "first" ELSE H(choice[a]))
          ELSE "unknown"]
    /\ conf' = [a \in AIs |-> IF Nudged(a) THEN StartLine(a, conf[a])
                              ELSE IF slot[a] \/ phase[a] # "none" THEN ConfAfter(a) ELSE conf[a]]
    /\ unres' = [a \in AIs |-> IF slot[a] \/ phase[a] # "none" THEN ~Good(a) ELSE unres[a]]
    /\ intact' = [a \in AIs |-> IF NudgeRuns(a) THEN TRUE
                                ELSE IF slot[a] \/ phase[a] # "none" THEN IntactAfter(a) ELSE intact[a]]
    /\ runH' = [a \in AIs |-> IF NudgeRuns(a) THEN H(StartLine(a, conf[a])) ELSE runH[a]]
    /\ procs' = [a \in AIs |-> IF NudgeRuns(a) THEN 1 ELSE procs[a]]
    /\ stuck' = [a \in AIs |-> IF Nudged(a) /\ ~NudgeRuns(a) THEN TRUE ELSE stuck[a]]
    /\ \E o \in [AIs -> BOOLEAN] :
           owed' = [a \in AIs |-> IF Nudged(a) /\ ~NudgeRuns(a) THEN owed[a] \/ o[a] ELSE owed[a]]
    /\ spawned' = [a \in AIs |-> IF NudgeRuns(a) THEN StartLine(a, conf[a]) ELSE "none"]
    /\ \E r \in [Harnesses -> BOOLEAN] :
           /\ reports' = r
           /\ phase' = [a \in AIs |->
                 IF NudgeRuns(a) THEN "starting"
                 ELSE IF IdEnds(phase[a], unres'[a], intact'[a]) THEN "ending"
                 ELSE IF ~Gated(unres'[a]) /\ Bug # "never_retires" /\ phase[a] = "idle" /\ waiting[a] = 0 /\
                         (oldH'[a] # "unknown" /\ r[oldH'[a]]) /\ ~hold[a] /\ ~kept[a]
                 THEN "ending" ELSE phase[a]]
    /\ cut' = {a \in AIs : CutOf(phase[a], unres'[a], intact'[a])}
    /\ slot' = [a \in AIs |-> slot[a] \/ phase[a] # "none"]
    /\ UNCHANGED <<choice, kept, waiting, hold>>
    /\ ended' = "none"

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
\* most, no recovery owed. The one-AI instance (DriverChoice.cfg) has every path unbounded.
TwoSmall == \A a \in AIs : waiting[a] <= 1 /\ ~owed[a]

----------------------------------------------------------------------------
\* Properties

TypeOK ==
    /\ choice \in [AIs -> Choices]
    /\ conf \in [AIs -> Choices]
    /\ unres \in [AIs -> BOOLEAN]
    /\ intact \in [AIs -> BOOLEAN]
    /\ slot \in [AIs -> BOOLEAN]
    /\ drv \in [AIs -> Drv]
    /\ runH \in [AIs -> Harnesses]
    /\ oldH \in [AIs -> Harnesses \cup {"unknown"}]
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
    /\ cut \subseteq AIs

\* An AI runs at most one driver, and has a line exactly while it does; with none, nothing waits for it unless its
\* starts are held (the failure shown) or wait for a read that gives a driver.
OneDriver ==
    \A a \in AIs :
        /\ procs[a] <= 1
        /\ (procs[a] = 1) = (phase[a] # "none")
        /\ (drv[a] = "none") = (phase[a] = "none")
        /\ drv[a] # "none" => (drv[a] = "old" \/ drv[a] \notin BrokenLines)
        /\ phase[a] = "idle" => waiting[a] = 0
        /\ (phase[a] = "none" /\ waiting[a] > 0) => (stuck[a] \/ unres[a])

\* THE RULE, as an invariant: a read that gives no driver changes no field of the configuration a running driver is
\* compared with (its identity, its directory).
FieldsKept == \A a \in AIs : phase[a] # "none" => intact[a]

\* THE RULE, as a property: while a problem stands, no step ends the AI's driver (from starting, idle or working) or
\* stops its open turn. Only a read that gives a driver, and differs, may retire it, at its quiet point.
ProblemEndsNothing ==
    [][\A a \in AIs :
          unres'[a] => (/\ ~(phase[a] \in {"starting", "idle", "working"} /\ phase'[a] = "ending")
                        /\ a \notin cut')]_vars

\* A change of the file ends, starts, reads and writes nothing: a turn open runs on, a kept host stays.
FlipCutsNothing ==
    [][\A a \in AIs : choice'[a] # choice[a] =>
          UNCHANGED <<conf, unres, intact, slot, drv, phase, procs, kept, waiting, owed, stuck>>]_vars

\* A driver is ended for its line only at a quiet point: from idle (or a turn that ended by its own done at the step),
\* never from starting; nothing waiting, nothing kept, a harness that really reports its work, an AI not held.
RetireCutsNoWork ==
    [][\A a \in AIs :
          (phase[a] \in {"starting", "idle", "working"} /\ phase'[a] = "ending") =>
              /\ phase[a] = "idle" \/ (phase[a] = "working" /\ ended' = a)
              /\ ~kept'[a] /\ waiting[a] = 0 /\ ~hold'[a]
              /\ reports'[runH[a]]]_vars

\* One AI's line changing moves nothing of another's.
OtherUntouched ==
    [][\A a, b \in AIs :
          (a # b /\ choice'[a] # choice[a]) =>
              /\ choice'[b] = choice[b] /\ conf'[b] = conf[b] /\ drv'[b] = drv[b] /\ phase'[b] = phase[b]]_vars

\* Every start runs the line read at that start: the file's line for the AI (the primary's own line for the primary),
\* never another line in place of one that does not read, and never the line read before.
Started(a) == spawned'[a] # "none" \/ (phase'[a] = "starting" /\ phase[a] # "starting")
StartsOnRead ==
    [][\A a \in AIs :
          Started(a) =>
              /\ phase'[a] = "starting"
              /\ drv'[a] = IF a \in Primary THEN Home(a) ELSE choice[a]
              /\ conf'[a] = drv'[a]
              /\ spawned'[a] = drv'[a]]_vars

\* A quiet idle driver on a line its AI no longer has chosen never takes a prompt: it is retired first.
PromptsGoToChosen ==
    [][\A a \in AIs :
          (phase[a] = "idle" /\ phase'[a] = "working") =>
              ~(MovedOf(drv[a], conf'[a]) /\ ~unres'[a] /\ QuietOf(a, "idle", kept[a], 0))]_vars

\* A moved driver at a quiet point does not stay there: it is retired at the server's next round, unless something
\* else changes first.
RetiredOnceQuiet == \A a \in AIs : (Moved(a) /\ Quiet(a)) ~> ~(Moved(a) /\ Quiet(a))

=============================================================================
