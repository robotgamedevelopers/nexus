---------------------------- MODULE CoreBootTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real launcher and     *)
(* `core install` (core/boot) is a behaviour of CoreBoot.tla (Mode         *)
(* "boot"). core/tests/boot_walk.cpp sets up a root with a first core      *)
(* started good, then in a seeded walk installs builds (copies of itself)  *)
(* and runs the launcher, whose cores are the walk program run as a core:  *)
(* it writes its mark and exits, crashes, or hangs until the deadline (a   *)
(* clock passed in, which moves only while a hang is waited on). Either    *)
(* may be stopped right after any step it reports, as a process that died *)
(* there. It writes CoreBootTraceData.tla: Trace[1] the start, then one    *)
(* record per step the code reported (boot::Observer), with the build it  *)
(* names, the launcher's next step after a start, and what is on disk     *)
(* then: both links and every build's marks. A core's own mark is not a    *)
(* step the launcher reports; the walk records it ("marked") the first     *)
(* time the launcher's next step shows it, before that step.              *)
(* The walk cannot fail the power, and a placed build's directory is      *)
(* flushed before the walk can look, so the trace takes no FlushPlace or   *)
(* PowerLoss step and no KillsHost; the model checks those.               *)
(***************************************************************************)
EXTENDS CoreBoot, CoreBootTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "start"      -> Start /\ target' = r.c /\ lpc' = r.next
      [] r.op = "judgebusy"  -> JudgeBusy /\ target' = r.c /\ lpc' = r.next
      [] r.op = "prepromote" -> PrePromote /\ fallback' = r.c
      [] r.op = "spawnfirst" -> SpawnFirst /\ core' = r.c
      [] r.op = "spawn"      -> Spawn /\ core' = r.c
      [] r.op = "marked"     -> CoreMarkGood /\ core = r.c
      [] r.op = "seen"       -> SeeGood /\ target = r.c
      [] r.op = "exit"       -> CoreExit /\ core = r.c
      [] r.op = "deadline"   -> Deadline /\ target = r.c
      [] r.op = "judge"      -> Judge /\ lpc' = r.next
      [] r.op = "promote"    -> Promote /\ fallback' = r.c
      [] r.op = "die"        -> LauncherDie
      [] r.op = "termstop"   -> TermStop
      [] r.op = "place"      -> Place(r.c)
      [] r.op = "link"       -> Link /\ current' = r.c
      [] r.op = "idie"       -> InstallDie
      [] OTHER               -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* What is on disk after each step, as the walk read it.
Matches == LET r == Trace[cursor] IN
    /\ current = r.current
    /\ fallback = r.fallback
    /\ good = r.good
    /\ tried = r.tried
    /\ refused = r.refused
    /\ \A c \in DOMAIN r.starts : starts[c] = r.starts[c]
=============================================================================
