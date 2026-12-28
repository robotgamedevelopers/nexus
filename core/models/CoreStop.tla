------------------------------ MODULE CoreStop ------------------------------
(***************************************************************************)
(* An ordinary stop, from the launcher down: boot/ordered_stop.h.          *)
(*                                                                         *)
(*   t         the time since the launcher was told to stop                *)
(*   core      "waits" for its two sides, or "gone"                        *)
(*   server    the engine: "ending" (asked), "gone" by itself, or "killed" *)
(*   window    the same                                                    *)
(*   drivers   the harnesses the engine started: "run", or "gone"          *)
(*   step      a step of the engine's that must be whole: "none"; "spent", *)
(*             begun and not to be undone; or "whole", when it is on the   *)
(*             disk. A committed renewal has told core it needs the long  *)
(*             wait. A connecting one can still be cancelled ("none").     *)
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
VARIABLES t, core, server, window, drivers, step, hung, next
vars == <<t, core, server, window, drivers, step, hung, next>>

Server == IF Bug = "kill_at_once" THEN 0 ELSE IF step = "none" THEN ServerWait ELSE SaveWait
FinishBy == IF step = "none" THEN EngineEnds ELSE SaveWait - 1
Launcher == IF Bug = "short_launcher" THEN 1 ELSE CoreWait

TypeOK ==
    /\ t \in 0..(CoreWait + 1)
    /\ core \in {"waits", "gone"} /\ next \in BOOLEAN /\ hung \in BOOLEAN
    /\ server \in {"ending", "gone", "killed"} /\ window \in {"ending", "gone", "killed"}
    /\ drivers \in {"run", "gone"} /\ step \in {"none", "spent", "whole"}

Init ==
    /\ t = 0 /\ core = "waits" /\ server = "ending" /\ window = "ending" /\ drivers = "run"
    /\ step \in {"none", "spent"} /\ hung \in BOOLEAN /\ next = FALSE

\* ---- The engine ----
DriversEnd == server = "ending" /\ ~hung /\ drivers = "run" /\ drivers' = "gone"
              /\ UNCHANGED <<t, core, server, window, step, hung, next>>
Finishes == server = "ending" /\ ~hung /\ step = "spent" /\ step' = "whole"
            /\ UNCHANGED <<t, core, server, window, drivers, hung, next>>
EngineEnds_ == server = "ending" /\ ~hung /\ drivers = "gone" /\ step # "spent" /\ server' = "gone"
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
       \/ (core = "waits" /\ server = "ending" /\ t >= Server)
       \/ (core = "waits" /\ window = "ending" /\ t >= WindowWait)
       \/ (core = "waits" /\ server # "ending" /\ window # "ending")
       \/ (core = "waits" /\ t >= Launcher)
Tick == ~Due /\ t <= CoreWait /\ t' = t + 1 /\ UNCHANGED <<core, server, window, drivers, step, hung, next>>

Next == \/ DriversEnd \/ Finishes \/ EngineEnds_ \/ WindowEnds \/ KillServer \/ KillWindow \/ CoreEnds
        \/ KillCore \/ StartNext \/ Tick
Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

-----------------------------------------------------------------------------
\* Such a step is never cut, unless the engine hangs.
StepIsWhole == server = "killed" /\ ~hung => FALSE
\* The next core finds nothing of this one's: no engine, and no driver of an engine that ended by itself.
NextFindsNothing == next /\ ~hung => server = "gone" /\ drivers = "gone" /\ step # "spent"
\* Even with a hung engine core ends by itself, and the launcher never has to kill it.
CoreEndsItself == core = "gone" => server # "ending" /\ window # "ending"
Ends == <>next
=============================================================================
