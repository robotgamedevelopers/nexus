--------------------------- MODULE EngineAppKeeper ---------------------------
(***************************************************************************)
(* The program with the window and the children it keeps: AppKeeper        *)
(* (app/engine/app_keeper.h). One server and one window; while the window  *)
(* is restarted, the "next" one that waits for what the window holds, and  *)
(* the "old" one that gave it and is ending.                               *)
(*                                                                         *)
(*   server, window, next, old   "none", "starting", "up" or "leaving"     *)
(*   goal     "run", "no_window" (the person quit the window) or "quit"    *)
(*   asked    the window was asked for what it holds, for the next one     *)
(*   linked   the server speaks with the window there is                   *)
(*   did      what the last step had carried out, in order                 *)
(*                                                                         *)
(* A child may come up, hang or end at any moment; the person may ask for  *)
(* anything at any moment. Deadlines and waits are steps that may be taken *)
(* whenever what they wait for has not happened: how long they are is not  *)
(* in the model. Bug names one change of the rules, "none" for none.       *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC

CONSTANT Bug

Lives == {"none", "starting", "up", "leaving"}
VARIABLES server, window, next, old, goal, asked, linked, did

vars == <<server, window, next, old, goal, asked, linked, did>>

TypeOK ==
    /\ server \in Lives /\ window \in Lives
    /\ next \in {"none", "starting"} /\ old \in {"none", "leaving"}
    /\ goal \in {"run", "no_window", "quit"}
    /\ asked \in BOOLEAN /\ linked \in BOOLEAN

Init ==
    /\ server = "starting" /\ window = "starting" /\ next = "none" /\ old = "none"
    /\ goal = "run" /\ asked = FALSE /\ linked = TRUE
    /\ did = <<"start server", "start window">>

Kills == IF next # "none" THEN <<"kill next">> ELSE <<>>
Unlinks == IF linked /\ server # "none" THEN <<"end_link server">> ELSE <<>>

\* ---- The children ----

Hello ==
    /\ next = "starting" /\ ~asked
    /\ asked' = TRUE /\ did' = <<"ask_handover window">>
    /\ UNCHANGED <<server, window, next, old, goal, linked>>

ReadyServer == server = "starting" /\ server' = "up" /\ did' = <<>> /\ UNCHANGED <<window, next, old, goal, asked, linked>>
ReadyWindow == window = "starting" /\ window' = "up" /\ did' = <<>> /\ UNCHANGED <<server, next, old, goal, asked, linked>>

HandedOver ==
    /\ window = "up" /\ asked
    /\ asked' = FALSE
    /\ IF next = "none"
       THEN /\ window' = "leaving" /\ linked' = FALSE /\ did' = Unlinks
            /\ UNCHANGED <<next, old>>
       ELSE /\ old' = "leaving" /\ next' = "none" /\ window' = "starting"
            /\ linked' = TRUE /\ did' = Unlinks \o <<"give_handover window">>
    /\ UNCHANGED <<server, goal>>

\* It could not save, and did not end.
HandoverRefused ==
    /\ (window = "up" /\ asked) \/ window = "leaving"
    /\ IF window = "up" THEN next' = "none" /\ asked' = FALSE /\ did' = Kills \o <<"refused next">>
       ELSE did' = <<"let_go window">> /\ UNCHANGED <<next, asked>>
    /\ UNCHANGED <<server, window, old, goal, linked>>

\* The rest of a loss: `first` is what was done to the child before.
ServerGone(first) ==
    /\ server' = "none" /\ linked' = FALSE
    /\ IF goal = "quit" THEN did' = first /\ UNCHANGED <<window, next, asked>>
       ELSE /\ next' = "none" /\ asked' = FALSE
            /\ window' = (IF window \in {"starting", "up"} THEN "leaving" ELSE window)
            /\ did' = first \o Kills \o (IF window \in {"starting", "up"} THEN <<"let_go window">> ELSE <<>>)
                            \o (IF goal = "run" THEN <<"failed server">> ELSE <<>>)
    /\ UNCHANGED <<old, goal>>

WindowGone(first) ==
    /\ window' = "none"
    /\ linked' = (IF Bug = "link_kept" THEN linked ELSE FALSE)
    /\ IF window = "leaving" \/ goal # "run" THEN did' = first \o Unlinks /\ UNCHANGED <<next, asked>>
       ELSE next' = "none" /\ asked' = FALSE /\ did' = first \o Unlinks \o Kills \o <<"failed window">>
    /\ UNCHANGED <<server, old, goal>>

NextGone(first) ==
    /\ next' = "none"
    /\ did' = first \o (IF asked THEN <<>> ELSE <<"refused next">>)
    /\ window' = (IF Bug = "refusal_ends_window" /\ ~asked THEN "leaving" ELSE window)
    /\ UNCHANGED <<server, old, goal, asked, linked>>

LostServer == server # "none" /\ ServerGone(<<>>)
LostWindow == window # "none" /\ WindowGone(<<>>)
LostNext == next # "none" /\ NextGone(<<>>)
LostOld == old # "none" /\ old' = "none" /\ did' = <<>> /\ UNCHANGED <<server, window, next, goal, asked, linked>>

\* ---- The clock ----

ServerLate == server \in {"starting", "leaving"} /\ ServerGone(<<"kill server">>)
WindowLate == (window \in {"starting", "leaving"} \/ asked) /\ WindowGone(<<"kill window">>)
NextLate == next = "starting" /\ ~asked /\ NextGone(<<"kill next">>)
OldLate == old = "leaving" /\ old' = "none" /\ did' = <<"kill old">> /\ UNCHANGED <<server, window, next, goal, asked, linked>>

ServerStarts ==
    /\ goal # "quit" /\ server = "none"
    /\ server' = "starting" /\ did' = <<"recover server">>
    /\ UNCHANGED <<window, next, old, goal, asked, linked>>

WindowStarts ==
    /\ goal = "run" /\ window = "none" /\ old = "none" /\ server # "none"
    /\ window' = "starting" /\ linked' = TRUE /\ did' = <<"start window">>
    /\ UNCHANGED <<server, next, old, goal, asked>>

ServerLetGo ==
    /\ goal = "quit" /\ window = "none" /\ next = "none" /\ old = "none" /\ server \in {"starting", "up"}
    /\ server' = "leaving" /\ did' = <<"let_go server">>
    /\ UNCHANGED <<window, next, old, goal, asked, linked>>

\* ---- The person ----

Restart ==
    /\ goal = "run" /\ window = "up" /\ next = "none" /\ old = "none" /\ ~asked
    /\ next' = "starting" /\ did' = <<"start next">>
    /\ UNCHANGED <<server, window, old, goal, asked, linked>>

\* The window saves what it holds and ends; one already asked for it is not asked again.
Leaves ==
    /\ next' = "none" /\ asked' = FALSE
    /\ window' = (IF window \in {"starting", "up"} THEN "leaving" ELSE window)
    /\ did' = Kills \o (CASE window = "up" /\ ~asked -> <<"ask_handover window">>
                          [] window = "starting" -> <<"let_go window">>
                          [] OTHER -> <<>>)
    /\ UNCHANGED <<old, linked>>

QuitWindow == goal = "run" /\ goal' = "no_window" /\ Leaves /\ UNCHANGED server
OpenWindow == goal = "no_window" /\ goal' = "run" /\ did' = <<>> /\ UNCHANGED <<server, window, next, old, asked, linked>>

Quit ==
    /\ goal # "quit" /\ goal' = "quit"
    /\ IF goal = "run" THEN Leaves ELSE did' = <<>> /\ UNCHANGED <<window, next, old, asked, linked>>
    /\ IF Bug = "server_first" /\ server \in {"starting", "up"} THEN server' = "leaving" ELSE UNCHANGED server

Next ==
    \/ Hello \/ ReadyServer \/ ReadyWindow \/ HandedOver \/ HandoverRefused
    \/ LostServer \/ LostWindow \/ LostNext \/ LostOld
    \/ ServerLate \/ WindowLate \/ NextLate \/ OldLate \/ ServerStarts \/ WindowStarts \/ ServerLetGo
    \/ Restart \/ QuitWindow \/ OpenWindow \/ Quit

\* Only the clock is fair: no child is trusted to do anything.
Clock == /\ WF_vars(ServerLate) /\ WF_vars(WindowLate) /\ WF_vars(NextLate) /\ WF_vars(OldLate)
         /\ WF_vars(ServerStarts) /\ SF_vars(WindowStarts) /\ WF_vars(ServerLetGo)
Spec == Init /\ [][Next]_vars /\ Clock

-----------------------------------------------------------------------------
Did(what) == \E i \in 1..Len(did) : did[i] = what

\* The server is let go only by nexus quitting, and only once no window is left that could still have something to say.
ServerGoesLast == server = "leaving" => goal = "quit" /\ window = "none" /\ next = "none" /\ old = "none"
\* One window at a time speaks with the server, and the server knows when it is another.
OneLink == linked => window \in {"starting", "up", "leaving"}
UpIsLinked == window = "up" => linked \/ server = "none"
\* A next window is there only beside a window that is up, which is thus never given up for one that has not come.
NextBesideWindow == next # "none" => window = "up" /\ goal = "run"
\* A restart that does not come off leaves the window as it was.
RefusalKeepsWindow == [][(\E i \in 1..Len(did') : did'[i] = "refused next") => window = "up" /\ window' = "up"]_vars
\* The window's restart, its end and its loss cost the server nothing.
ServerKept == [][server = "up" /\ server' # "up" => server' = "none" \/ goal' = "quit"]_vars
\* Quitting comes to its end, whatever the children do.
QuitEnds == (goal = "quit") ~> (server = "none" /\ window = "none" /\ next = "none" /\ old = "none")
\* A window that is wanted and gone is started again, though the server may be lost again and again before.
WindowComesBack == (goal = "run" /\ window = "none") ~> (window = "starting" \/ goal # "run")
=============================================================================
