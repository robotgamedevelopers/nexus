---------------------------- MODULE DriverChoice ----------------------------
(***************************************************************************)
(* Which driver line each AI runs on (src/server/driver_table.h           *)
(* `ai-driver`, Supervisor::choiceMoved, Drivers::retireStale;            *)
(* docs/driver-protocol.md "Choosing an AI's driver").                    *)
(*                                                                         *)
(* The drivers file names each harness's driver (`driver <harness> ...`)  *)
(* and, beside it, named alternatives (`driver <harness>:<name> ...`). An *)
(* `ai-driver <ai> <harness>[:<name>]` line chooses the line one AI's     *)
(* driver starts from; with none, the harness's own line (Default). The   *)
(* choice is the person's, per AI: changing it for one AI changes nothing *)
(* about any other, and going back is the same change.                    *)
(*                                                                         *)
(* The file is the environment: Flip changes one AI's choice at any time, *)
(* and nothing else happens at that step. The server reads the choice     *)
(* when the AI is next prompted (conf, the line its supervisor was last   *)
(* configured with: Drivers::pending, configure) and at a swap; a driver  *)
(* starts on conf (drv, the line the driver alive was started on). A      *)
(* driver on a line that is not the one read now (Moved) runs on until it *)
(* is quiet: idle, no turn open, no prompt waiting, no child agents or    *)
(* harness work kept between turns (kept), a harness that reports all its *)
(* live work (reports), and an AI not held by ais.json's retire_at_idle   *)
(* false (hold). Then it is ended quietly (phase "ending"), exactly as a  *)
(* driver adopted from an older build is (Supervisor.tla RetireStale),    *)
(* and the next prompt starts the chosen line. A swap adopts every        *)
(* driver alive with its line unknown ("old": the swap record does not    *)
(* carry it), reads the choice afresh, and retires the quiet ones.        *)
(*                                                                         *)
(* procs counts the AI's driver processes, so a start before the ended    *)
(* driver has exited shows as two. The settle that follows each step of   *)
(* an AI (Settle) is the server's retireStale at the end of its round.    *)
(*                                                                         *)
(* Bug puts back a broken variant, each a reversed witness:               *)
(*   "flip_ends"      a flip ends the AI's driver at once, open turn and  *)
(*                    all (FlipCutsNothing);                              *)
(*   "retire_busy"    a moved driver is retired with child agents or      *)
(*                    harness work kept (RetireCutsNoWork);               *)
(*   "shared"         the switch is the harness's driver line, so a flip  *)
(*                    moves every AI of the harness (OtherUntouched);     *)
(*   "two"            a prompt to an ending driver starts the next before *)
(*                    it has exited (OneDriver);                          *)
(*   "start_default"  a start ignores the choice and runs the harness's   *)
(*                    own line (StartsOnRead);                            *)
(*   "never_retires"  a moved driver is never retired, and keeps taking   *)
(*                    the AI's prompts (NoIdleOnOldChoice).               *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS
    AIs,        \* the AIs
    Lines,      \* the driver lines an AI may choose among (the harness's own and the named ones)
    Default,    \* the harness's own line, the choice with no ai-driver line
    Bug

ASSUME Default \in Lines
ASSUME Bug \in {"none", "flip_ends", "retire_busy", "shared", "two", "start_default", "never_retires"}

Phases == {"none", "starting", "idle", "working", "ending"}
Drv == Lines \cup {"none", "old"}

VARIABLES
    choice,     \* the drivers file's choice for each AI
    conf,       \* the line each AI's supervisor was last configured with (read from the file); Default with none
    drv,        \* the line the AI's driver alive was started on; "old" adopted at a swap; "none" with no driver
    phase,      \* the AI's driver: none, starting (no hello yet), idle, working (a turn open), ending
    procs,      \* the AI's driver processes alive
    kept,       \* its host is kept between turns: child agents or harness work run (Supervisor childAgents, busy)
    waiting,    \* a prompt waits to be written
    reports,    \* the AI's harness's driver reports all its live work (Drivers::Options::retireAtIdle)
    hold,       \* ais.json retire_at_idle false for the AI
    ended       \* ghost: the AI whose open turn ended (its done) at the step, "none" for none

vars == <<choice, conf, drv, phase, procs, kept, waiting, reports, hold, ended>>

Init ==
    /\ choice = [a \in AIs |-> Default]
    /\ conf = [a \in AIs |-> Default]
    /\ drv = [a \in AIs |-> "none"]
    /\ phase = [a \in AIs |-> "none"]
    /\ procs = [a \in AIs |-> 0]
    /\ kept = [a \in AIs |-> FALSE]
    /\ waiting = [a \in AIs |-> FALSE]
    /\ reports \in [AIs -> BOOLEAN]
    /\ hold \in [AIs -> BOOLEAN]
    /\ ended = "none"

\* The driver alive runs a line that is not the one the server read for the AI last (or one it cannot know).
MovedOf(d, c) == d = "old" \/ (d \in Lines /\ d # c)
Moved(a) == MovedOf(drv[a], conf[a])

\* At an idle point where ending the driver cuts nothing (Supervisor::staleQuiet).
QuietOf(p, k, w, a) ==
    /\ p = "idle" /\ ~w /\ reports[a] /\ ~hold[a]
    /\ (~k \/ Bug = "retire_busy")
Quiet(a) == QuietOf(phase[a], kept[a], waiting[a], a)

\* What follows every step of an AI: a moved driver at a quiet point is ended (Drivers::retireStale each round).
SettleOf(a, p, d, c, k, w) ==
    IF Bug # "never_retires" /\ MovedOf(d, c) /\ QuietOf(p, k, w, a) THEN "ending" ELSE p

\* The line a start runs: the one read.
StartLine(a, c) == IF Bug = "start_default" THEN Default ELSE c

\* The person (or a bus message, or a reminder) prompts the AI: the server reads its choice (conf), retires a moved
\* driver at a quiet point first, then writes the prompt to an idle driver, starts one when none runs, or holds the
\* prompt while one ends (it starts the chosen line once that one has exited).
Prompt(a) ==
    /\ phase[a] \in {"none", "idle", "ending"} /\ ~waiting[a]
    /\ LET c == choice[a]
           p0 == SettleOf(a, phase[a], drv[a], c, kept[a], FALSE)
       IN /\ conf' = [conf EXCEPT ![a] = c]
          /\ CASE p0 = "idle" ->
                    /\ phase' = [phase EXCEPT ![a] = "working"]
                    /\ UNCHANGED <<drv, procs, waiting>>
               [] p0 = "none" ->
                    /\ phase' = [phase EXCEPT ![a] = "starting"]
                    /\ drv' = [drv EXCEPT ![a] = StartLine(a, c)]
                    /\ procs' = [procs EXCEPT ![a] = 1]
                    /\ waiting' = [waiting EXCEPT ![a] = TRUE]
               [] p0 = "ending" /\ Bug = "two" ->
                    /\ phase' = [phase EXCEPT ![a] = "starting"]
                    /\ drv' = [drv EXCEPT ![a] = StartLine(a, c)]
                    /\ procs' = [procs EXCEPT ![a] = @ + 1]
                    /\ waiting' = [waiting EXCEPT ![a] = TRUE]
               [] OTHER ->
                    /\ phase' = [phase EXCEPT ![a] = "ending"]
                    /\ waiting' = [waiting EXCEPT ![a] = TRUE]
                    /\ UNCHANGED <<drv, procs>>
    /\ UNCHANGED <<choice, kept, reports, hold>>
    /\ ended' = "none"

\* The driver's hello: the prompt that waits is written as the turn.
Hello(a) ==
    /\ phase[a] = "starting"
    /\ phase' = [phase EXCEPT ![a] = IF waiting[a] THEN "working" ELSE "idle"]
    /\ waiting' = [waiting EXCEPT ![a] = FALSE]
    /\ UNCHANGED <<choice, conf, drv, procs, kept, reports, hold>>
    /\ ended' = "none"

\* The open turn ends; a moved driver at a quiet point is then ended.
Done(a) ==
    /\ phase[a] = "working"
    /\ phase' = [phase EXCEPT ![a] = SettleOf(a, "idle", drv[a], conf[a], kept[a], waiting[a])]
    /\ UNCHANGED <<choice, conf, drv, procs, kept, waiting, reports, hold>>
    /\ ended' = a

\* The driver reports child agents or harness work, or their end (the host kept between turns, or no longer).
SetKept(a) ==
    /\ phase[a] \in {"idle", "working"}
    /\ kept' = [kept EXCEPT ![a] = ~@]
    /\ phase' = [phase EXCEPT ![a] = SettleOf(a, phase[a], drv[a], conf[a], ~kept[a], waiting[a])]
    /\ UNCHANGED <<choice, conf, drv, procs, waiting, reports, hold>>
    /\ ended' = "none"

\* The driver exits, idle or ending: a prompt that waits starts the line read for it.
Exit(a) ==
    /\ phase[a] \in {"idle", "ending"}
    /\ kept' = [kept EXCEPT ![a] = FALSE]
    /\ IF waiting[a]
       THEN /\ phase' = [phase EXCEPT ![a] = "starting"]
            /\ drv' = [drv EXCEPT ![a] = StartLine(a, conf[a])]
            /\ procs' = [procs EXCEPT ![a] = @ - 1 + 1]
       ELSE /\ phase' = [phase EXCEPT ![a] = "none"]
            /\ drv' = [drv EXCEPT ![a] = "none"]
            /\ procs' = [procs EXCEPT ![a] = @ - 1]
    /\ conf' = [conf EXCEPT ![a] = IF waiting[a] THEN @ ELSE Default]
    /\ UNCHANGED <<choice, waiting, reports, hold>>
    /\ ended' = "none"

\* The drivers file changes one AI's choice. Nothing runs, ends or starts here.
Flip(a, c) ==
    /\ c # choice[a]
    /\ choice' = IF Bug = "shared" THEN [x \in AIs |-> c] ELSE [choice EXCEPT ![a] = c]
    /\ IF Bug = "flip_ends" /\ phase[a] \in {"idle", "working"}
       THEN phase' = [phase EXCEPT ![a] = "ending"]
       ELSE UNCHANGED phase
    /\ UNCHANGED <<conf, drv, procs, kept, waiting, reports, hold>>
    /\ ended' = "none"

\* A swap to a newer build: never while a driver starts or ends (Drivers::swappable holds it back while one starts;
\* the walk swaps at neither). Every driver alive is adopted with its line unknown, the choice is read afresh, and the
\* quiet ones are retired at once (Drivers::adopt).
Swap ==
    /\ \A a \in AIs : phase[a] \in {"none", "idle", "working"}
    /\ drv' = [a \in AIs |-> IF phase[a] = "none" THEN "none" ELSE "old"]
    /\ conf' = [a \in AIs |-> IF phase[a] = "none" THEN Default ELSE choice[a]]
    /\ phase' = [a \in AIs |-> SettleOf(a, phase[a], drv'[a], choice[a], kept[a], waiting[a])]
    /\ UNCHANGED <<choice, procs, kept, waiting, reports, hold>>
    /\ ended' = "none"

Next ==
    \/ \E a \in AIs : Prompt(a) \/ Hello(a) \/ Done(a) \/ SetKept(a) \/ Exit(a)
    \/ \E a \in AIs, c \in Lines : Flip(a, c)
    \/ Swap

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Properties

TypeOK ==
    /\ choice \in [AIs -> Lines]
    /\ conf \in [AIs -> Lines]
    /\ drv \in [AIs -> Drv]
    /\ phase \in [AIs -> Phases]
    /\ procs \in [AIs -> 0 .. 2]
    /\ kept \in [AIs -> BOOLEAN]
    /\ waiting \in [AIs -> BOOLEAN]
    /\ reports \in [AIs -> BOOLEAN]
    /\ hold \in [AIs -> BOOLEAN]
    /\ ended \in AIs \cup {"none"}

\* An AI runs at most one driver, and has a line exactly while it does.
OneDriver ==
    \A a \in AIs :
        /\ procs[a] <= 1
        /\ (procs[a] = 1) = (phase[a] # "none")
        /\ (drv[a] = "none") = (phase[a] = "none")
        /\ (phase[a] \in {"none", "idle"}) => ~waiting[a]

\* A driver on a line the AI no longer has chosen never sits idle and quiet: it is retired there, so the AI's next
\* prompt starts the line chosen.
NoIdleOnOldChoice == \A a \in AIs : ~(Moved(a) /\ Quiet(a))

\* A change of the choice ends, starts and writes nothing: a turn open runs on, a kept host stays.
FlipCutsNothing ==
    [][\A a \in AIs : choice'[a] # choice[a] => UNCHANGED <<conf, drv, phase, procs, kept, waiting>>]_vars

\* A driver is ended for its line only at a quiet point: no turn open (one that was open ended by its own done at the
\* step), nothing waiting, nothing kept, a harness that reports its work, an AI not held.
RetireCutsNoWork ==
    [][\A a \in AIs :
          (phase[a] \in {"idle", "working"} /\ phase'[a] = "ending") =>
              /\ phase[a] = "idle" \/ ended' = a
              /\ ~kept'[a] /\ ~waiting[a] /\ reports[a] /\ ~hold[a]]_vars

\* One AI's choice moves nothing of another's: its choice, what the server read for it, its driver.
OtherUntouched ==
    [][\A a, b \in AIs :
          (a # b /\ choice'[a] # choice[a]) =>
              /\ choice'[b] = choice[b] /\ conf'[b] = conf[b] /\ drv'[b] = drv[b] /\ phase'[b] = phase[b]]_vars

\* A driver starts on the line the server read for the AI, and the server reads only the file's choice.
StartsOnRead ==
    [][\A a \in AIs :
          /\ (phase'[a] = "starting" /\ (phase[a] # "starting" \/ procs'[a] # procs[a])) => drv'[a] = conf'[a]
          /\ (conf'[a] # conf[a] /\ phase'[a] # "none") => conf'[a] = choice[a]]_vars

=============================================================================
