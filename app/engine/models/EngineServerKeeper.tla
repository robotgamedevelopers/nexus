------------------------- MODULE EngineServerKeeper -------------------------
(***************************************************************************)
(* The process that keeps the application's server while the program with  *)
(* the window comes and goes: ServerKeeper (app/engine/server_keeper.h).   *)
(*                                                                         *)
(*   server    "none", "starting", "greeted" (it takes what it is sent),   *)
(*             "up" or "leaving"                                           *)
(*   app       the program with the window: "none", "waiting", "greeted"   *)
(*             or "ready" (it was told that the server is up)              *)
(*   linked    a window of this app's has spoken with the server           *)
(*   mine      ends of links this app told the server, not answered yet    *)
(*   gone      the same, of apps that are gone                             *)
(*   stopping  nexus was asked to end                                      *)
(*   did       what the last step had carried out, in order                *)
(*   stale     (of the model alone) how many ends of links the server has  *)
(*             still to read before what it says is for this app's window  *)
(*                                                                         *)
(* The app may crash and the server may be lost at any moment, with nobody *)
(* there or not. Deadlines and waits are steps that may be taken whenever  *)
(* what they wait for has not happened. Bug names one change of the rules, *)
(* "none" for none.                                                        *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC

CONSTANTS Bug, MostOwed

VARIABLES server, app, linked, mine, gone, stopping, did, stale

seen == <<server, app, linked, mine, gone, stopping, did>>
vars == <<seen, stale>>

TypeOK ==
    /\ server \in {"none", "starting", "greeted", "up", "leaving"}
    /\ app \in {"none", "waiting", "greeted", "ready"}
    /\ linked \in BOOLEAN /\ stopping \in BOOLEAN
    /\ mine \in Nat /\ gone \in Nat /\ stale \in Nat

Init ==
    /\ server = "starting" /\ app = "none" /\ linked = FALSE /\ mine = 0 /\ gone = 0
    /\ stopping = FALSE /\ did = <<"start">> /\ stale = 0

Takes == server \in {"greeted", "up"}
Talks == app \in {"greeted", "ready"}

\* ---- The app ----

AppComes ==
    /\ IF app # "none" \/ stopping
       THEN did' = <<"refuse">> /\ UNCHANGED app
       ELSE /\ app' = (CASE server = "up" -> "ready" [] server = "greeted" -> "greeted" [] OTHER -> "waiting")
            /\ did' = (CASE server = "up" -> <<"greet", "say_ready">> [] server = "greeted" -> <<"greet">> [] OTHER -> <<>>)
    /\ UNCHANGED <<server, linked, mine, gone, stopping, stale>>

\* By any end: a crash, a kill, a quit of the program alone.
AppGone ==
    /\ app # "none" /\ app' = "none" /\ linked' = FALSE /\ mine' = 0
    /\ LET ends == linked /\ Takes
           owed == mine + (IF ends THEN 1 ELSE 0) IN
       /\ did' = (IF ends THEN <<"end_link">> ELSE <<>>) \o (IF Bug = "app_ends_server" /\ Takes THEN <<"let_go">> ELSE <<>>)
       /\ gone' = (IF Bug = "forgets_owed" THEN gone ELSE gone + owed)
       /\ stale' = stale + owed
       /\ server' = (IF Bug = "app_ends_server" /\ Takes THEN "leaving" ELSE server)
    /\ UNCHANGED stopping

WindowSpeaks == Talks /\ Takes /\ linked' = TRUE /\ did' = <<"to_server">> /\ UNCHANGED <<server, app, mine, gone, stopping, stale>>
LinkEnds ==
    /\ Talks /\ Takes /\ mine < MostOwed
    /\ linked' = FALSE /\ mine' = mine + 1 /\ did' = <<"to_server">>
    /\ UNCHANGED <<server, app, gone, stopping, stale>>

\* ---- The server ----

Hello ==
    /\ server = "starting" /\ server' = "greeted"
    /\ IF app = "waiting" THEN app' = "greeted" /\ did' = <<"greet">> ELSE did' = <<>> /\ UNCHANGED app
    /\ UNCHANGED <<linked, mine, gone, stopping, stale>>
Ready ==
    /\ server = "greeted" /\ server' = "up"
    /\ IF app = "greeted" THEN app' = "ready" /\ did' = <<"say_ready">> ELSE did' = <<>> /\ UNCHANGED app
    /\ UNCHANGED <<linked, mine, gone, stopping, stale>>

\* It has read the oldest end of a link: from here on it speaks to the next window.
Answers ==
    /\ Takes /\ stale + mine > 0
    /\ stale' = (IF stale > 0 THEN stale - 1 ELSE 0)
    /\ IF gone > 0 THEN gone' = gone - 1 /\ did' = <<>> /\ UNCHANGED mine
       ELSE /\ mine' = (IF mine > 0 THEN mine - 1 ELSE 0) /\ UNCHANGED gone
            /\ did' = (IF Talks THEN <<"to_app">> ELSE <<>>)
    /\ UNCHANGED <<server, app, linked, stopping>>
ServerSpeaks ==
    /\ Takes
    /\ did' = (IF Talks /\ gone = 0 THEN <<"to_app">> ELSE <<>>)
    /\ UNCHANGED <<server, app, linked, mine, gone, stopping, stale>>

Without(first) ==
    /\ server' = "none" /\ app' = "none" /\ linked' = FALSE /\ mine' = 0 /\ gone' = 0 /\ stale' = 0
    /\ did' = first \o (IF app # "none" THEN <<"drop_app">> ELSE <<>>)
    /\ UNCHANGED stopping
Lost == server # "none" /\ Without(<<>>)

\* ---- The clock ----

Late == server # "none" /\ Without(<<"kill">>)      \* it did not come up, end or answer in time
Starts ==
    /\ server = "none" /\ ~stopping /\ server' = "starting" /\ did' = <<"recover">>
    /\ UNCHANGED <<app, linked, mine, gone, stopping, stale>>

\* ---- The person ----

Stop ==
    /\ ~stopping /\ stopping' = TRUE
    /\ IF server = "none" THEN did' = <<>> /\ UNCHANGED server ELSE server' = "leaving" /\ did' = <<"let_go">>
    /\ UNCHANGED <<app, linked, mine, gone, stale>>

Next == \/ AppComes \/ AppGone \/ WindowSpeaks \/ LinkEnds
        \/ Hello \/ Ready \/ Answers \/ ServerSpeaks \/ Lost \/ Late \/ Starts \/ Stop

\* Only the clock is fair, and for one that hangs in its start or its end alone.
Clock == WF_vars(Starts) /\ WF_vars(server \in {"starting", "greeted", "leaving"} /\ Late)
Spec == Init /\ [][Next]_vars /\ Clock
Few == gone <= MostOwed

-----------------------------------------------------------------------------
Did(what) == \E i \in 1..Len(did) : did[i] = what

\* No end of the app's ends the server: only the word to stop does.
OnlyTheWordEnds == server = "leaving" => stopping
AppCostsNothing == [][app # "none" /\ app' = "none" /\ ~Did("drop_app")' => server' = server]_vars
\* What the server said to a window that is gone never reaches the next one.
NothingStale == Did("to_app") => stale = 0
\* An app is told that the server is up when it is.
ReadyIsUp == app = "ready" => server \in {"up", "leaving"}
TalksToOne == Talks => server \in {"greeted", "up", "leaving"}
\* A server lost with nobody there comes back; one that was told to stop does not.
ComesBack == (server = "none" /\ ~stopping) ~> (server # "none" \/ stopping)
StopEnds == stopping ~> server = "none"
StaysEnded == [][stopping /\ server = "none" => server' = "none"]_vars
=============================================================================
