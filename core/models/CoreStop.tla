------------------------------ MODULE CoreStop ------------------------------
(***************************************************************************)
(* A stop, from the launcher down: boot/ordered_stop.h.                    *)
(*                                                                         *)
(*   t         the time since the launcher was told to stop                *)
(*   core      "waits" for its two sides, or "gone"                        *)
(*   server    the engine: "ending" (asked), "gone" by itself, or "killed" *)
(*   window    the same                                                    *)
(*   drivers   the harnesses the engine started: "run", or "gone"          *)
(*   how       "stop", an ordinary one; or "fails": the window failed, or  *)
(*             the build is rolled back, and core stops a server that may  *)
(*             be well. There "core" is this stop, and "next" the server   *)
(*             that is started after it.                                   *)
(*   step      a step of the engine's that must be whole: "none"; "spent", *)
(*             begun and not to be undone; or "whole", when it is on the   *)
(*             disk. A committed renewal has told core it needs the long  *)
(*             wait. A connecting one can still be cancelled ("none").     *)
(*             "run": a sign-in's program runs. It is told to end, and may *)
(*             have finished its login at that very moment.                *)
(*   quiet     it hung before it was asked: it has the shorter wait         *)
(*   told      the engine told core, as it was asked, of a login to save   *)
(*   hung      the engine does not end by itself                           *)
(*   next      another core was started in this one's place                *)
(*                                                                         *)
(* Times are in units of 2 s. The engine's own end, its drivers and the    *)
(* rest, takes at most EngineEnds unless a login is being saved. That save *)
(* overlaps the drivers and finishes before SaveWait.                      *)
(* Bug names one change, "none" for none.                                  *)
(***************************************************************************)
EXTENDS Integers, TLC

CONSTANTS Bug, EngineEnds, WindowWait, ServerWait, SaveWait, CoreWait
VARIABLES t, core, server, window, drivers, step, hung, next, how, told, quiet
vars == <<t, core, server, window, drivers, step, hung, next, how, told, quiet>>
kept == <<how, told, quiet>>

\* A server whose pair failed is killed at once when it says that it saves nothing. One that hangs says nothing at all: it has
\* 5 s, or 1 s when it was quiet already, which is seen at the next unit.
Server == IF Bug = "kill_at_once" \/ (Bug = "window_cuts" /\ how = "fails") THEN 0
          ELSE IF told THEN SaveWait ELSE IF how = "stop" THEN ServerWait
          ELSE IF ~hung THEN 0 ELSE IF quiet THEN 1 ELSE 3
Tells(s) == s = "spent" \/ (s = "run" /\ Bug # "counted_late")
FinishBy == IF step = "none" THEN EngineEnds ELSE SaveWait - 1
Launcher == IF Bug = "short_launcher" THEN 1 ELSE CoreWait

TypeOK ==
    /\ t \in 0..(CoreWait + 1)
    /\ core \in {"waits", "gone"} /\ next \in BOOLEAN /\ hung \in BOOLEAN
    /\ server \in {"ending", "gone", "killed"} /\ window \in {"ending", "gone", "killed"}
    /\ drivers \in {"run", "gone"} /\ step \in {"none", "run", "spent", "whole"}
    /\ how \in {"stop", "fails"} /\ told \in BOOLEAN /\ quiet \in BOOLEAN

Init ==
    /\ t = 0 /\ core = "waits" /\ server = "ending" /\ drivers = "run"
    /\ how \in {"stop", "fails"} /\ window = (IF how = "stop" THEN "ending" ELSE "gone")
    /\ step \in {"none", "run", "spent"} /\ told = Tells(step) /\ hung \in BOOLEAN /\ next = FALSE
    /\ quiet \in {FALSE, hung}

\* ---- The engine ----
DriversEnd == server = "ending" /\ ~hung /\ drivers = "run" /\ drivers' = "gone"
              /\ UNCHANGED <<t, core, server, window, step, hung, next>>
Finishes == server = "ending" /\ ~hung /\ step = "spent" /\ step' = "whole"
            /\ UNCHANGED <<t, core, server, window, drivers, hung, next>>
\* The sign-in's program ends: with a login, which is then to be saved, or with none.
ProgramEnds(s) == server = "ending" /\ ~hung /\ step = "run" /\ s \in {"spent", "none"} /\ step' = s
                  /\ UNCHANGED <<t, core, server, window, drivers, hung, next>>
EngineEnds_ == server = "ending" /\ ~hung /\ drivers = "gone" /\ step \notin {"spent", "run"} /\ server' = "gone"
               /\ UNCHANGED <<t, core, window, drivers, step, hung, next>>
WindowEnds == window = "ending" /\ window' = "gone" /\ UNCHANGED <<t, core, server, drivers, step, hung, next>>

\* ---- Core: OrderedStop, and its own end ----
KillServer == core = "waits" /\ server = "ending" /\ t >= Server /\ server' = "killed"
              /\ UNCHANGED <<t, core, window, drivers, step, hung, next>>
KillWindow == core = "waits" /\ window = "ending" /\ t >= WindowWait /\ window' = "killed"
              /\ UNCHANGED <<t, core, server, drivers, step, hung, next>>
CoreEnds == core = "waits" /\ server # "ending" /\ window # "ending" /\ core' = "gone"
            /\ UNCHANGED <<t, server, window, drivers, step, hung, next>>

\* ---- The launcher ----
KillCore == core = "waits" /\ t >= Launcher /\ core' = "gone" /\ UNCHANGED <<t, server, window, drivers, step, hung, next>>
StartNext == core = "gone" /\ ~next /\ next' = TRUE /\ UNCHANGED <<t, core, server, window, drivers, step, hung>>

\* ---- The clock ----
\* A second does not pass while something due in it has not been done: an engine that does not hang ends in its time.
Due == \/ (server = "ending" /\ ~hung /\ t >= FinishBy)
       \/ (drivers = "run" /\ server = "ending" /\ ~hung /\ t >= EngineEnds)
       \/ (step = "run" /\ server = "ending" /\ ~hung /\ t >= 2)
       \/ (core = "waits" /\ server = "ending" /\ t >= Server)
       \/ (core = "waits" /\ window = "ending" /\ t >= WindowWait)
       \/ (core = "waits" /\ server # "ending" /\ window # "ending")
       \/ (core = "waits" /\ t >= Launcher)
Tick == ~Due /\ t <= CoreWait /\ t' = t + 1 /\ UNCHANGED <<core, server, window, drivers, step, hung, next>>

Next == /\ \/ DriversEnd \/ Finishes \/ ProgramEnds("spent") \/ ProgramEnds("none") \/ EngineEnds_ \/ WindowEnds
           \/ KillServer \/ KillWindow \/ CoreEnds \/ KillCore \/ StartNext \/ Tick
        /\ UNCHANGED kept
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

-----------------------------------------------------------------------------
\* Such a step is never cut, unless the engine hangs.
StepIsWhole == server = "killed" /\ ~hung => how = "fails" /\ step \notin {"spent", "run"}
\* Of that, the login alone: one that is there is on the disk before its server is killed.
LoginIsSaved == server = "killed" /\ ~hung => step # "spent"
\* The next core finds nothing of this one's: no engine, and no driver of an engine that ended by itself.
\* After a failure the server may have been killed: the next one ends what drivers that left, as after any crash.
NextFindsNothing == next /\ ~hung => /\ step \notin {"spent", "run"}
                                    /\ IF how = "stop" THEN server = "gone" /\ drivers = "gone" ELSE server # "ending"
\* Even with a hung engine core ends by itself, and the launcher never has to kill it.
CoreEndsItself == core = "gone" => server # "ending" /\ window # "ending"
Ends == <>next
=============================================================================
