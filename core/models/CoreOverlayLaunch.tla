-------------------------- MODULE CoreOverlayLaunch --------------------------
(***************************************************************************)
(* How the overlay comes by its hotkey (window/overlay_launch.h): the real *)
(* OverlaySettingsWait, on the side that asks the application, with the    *)
(* real OverlayHotkeyHolder, on the side that registers.                   *)
(*                                                                         *)
(*   asked    the application was asked for its settings                   *)
(*   wait     the time since then is up                                    *)
(*   from     whose the first settings were: "none" yet, the "window"'s,   *)
(*            or the "shipped" ones, for want of any                       *)
(*   wanted   the hotkey the settings name (a refused change leaves it)    *)
(*   held     the hotkey the system gave, or "none"                        *)
(*   taken    the hotkeys other programs have now                          *)
(*   did      history: what the last settings came to                      *)
(*                                                                         *)
(* The environment: the application answers or not, its settings change,   *)
(* it goes away, and other programs take and let go of hotkeys.            *)
(***************************************************************************)
EXTENDS TLC

Keys == {"A", "B"}      \* A is the shipped one
VARIABLES asked, wait, from, wanted, held, taken, did

vars == <<asked, wait, from, wanted, held, taken, did>>

TypeOK ==
    /\ asked \in BOOLEAN /\ wait \in BOOLEAN
    /\ from \in {"none", "window", "shipped"}
    /\ wanted \in Keys \cup {"none"} /\ held \in Keys \cup {"none"}
    /\ taken \in SUBSET Keys
    /\ did \in {"nothing", "launched", "refused_first", "changed", "kept", "same"}

Init ==
    /\ asked = FALSE /\ wait = FALSE /\ from = "none"
    /\ wanted = "none" /\ held = "none" /\ taken \in SUBSET Keys /\ did = "nothing"

Ask == ~asked /\ asked' = TRUE /\ did' = "nothing" /\ UNCHANGED <<wait, from, wanted, held, taken>>
TimeUp == asked /\ ~wait /\ from = "none" /\ wait' = TRUE /\ did' = "nothing"
          /\ UNCHANGED <<asked, from, wanted, held, taken>>

\* OverlayHotkeyHolder::take.
Take(k) ==
    CASE from = "none" /\ k \notin taken -> held' = k /\ wanted' = k /\ did' = "launched"
      [] from = "none" /\ k \in taken    -> held' = "none" /\ wanted' = k /\ did' = "refused_first"
      [] from # "none" /\ k = wanted     -> UNCHANGED <<held, wanted>> /\ did' = "same"
      [] from # "none" /\ k # wanted /\ k \notin taken -> held' = k /\ wanted' = k /\ did' = "changed"
      [] OTHER -> held' = (IF wanted \in taken THEN "none" ELSE wanted) /\ UNCHANGED wanted /\ did' = "kept"

\* The window's settings, the first or later ones.
Settings(k) ==
    /\ asked
    /\ Take(k)
    /\ from' = (IF from = "none" THEN "window" ELSE from)
    /\ UNCHANGED <<asked, wait, taken>>

\* The shipped settings: the time is up, or the application is gone (asked or not).
FallBackWhen(due) ==
    /\ from = "none" /\ due
    /\ Take("A")
    /\ from' = "shipped"
    /\ UNCHANGED <<asked, wait, taken>>
FallBack == FallBackWhen(wait)
Gone == FallBackWhen(TRUE)

\* The hotkey is exclusive: another program takes only one nexus does not have.
Others ==
    /\ \E k \in Keys : IF k \in taken THEN taken' = taken \ {k} ELSE k # held /\ taken' = taken \cup {k}
    /\ did' = "nothing" /\ UNCHANGED <<asked, wait, from, wanted, held>>

NextWith(S(_), F) == Ask \/ TimeUp \/ (\E k \in Keys : S(k)) \/ F \/ Gone \/ Others
Next == NextWith(Settings, FallBack)
Spec == Init /\ [][Next]_vars /\ WF_vars(Ask) /\ WF_vars(TimeUp) /\ WF_vars(FallBack)

-----------------------------------------------------------------------------
\* No hotkey is registered before there are settings: a shipped one that the person changed is never taken in passing.
NothingBeforeSettings == from = "none" => held = "none" /\ wanted = "none"
Exclusive == held \notin taken
HeldIsWanted == held # "none" => held = wanted
\* The launch happens once: it plays its sound, or shows the overlay, once.
LaunchedOnce == [][did' \in {"launched", "refused_first"} => from = "none"]_vars
FirstIsALaunch == [][from = "none" /\ from' # "none" => did' \in {"launched", "refused_first"}]_vars
\* A change that is refused costs nothing: the one before is registered again.
RefusalKeepsTheOld == [][did' = "kept" /\ held # "none" => held' = held]_vars
\* The overlay always comes by settings, whatever the application does.
AlwaysConfigured == <>(from # "none")
=============================================================================
